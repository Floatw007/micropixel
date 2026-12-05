#include "host/voice/voice_profile_store.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "nvs.h"
#include "psa/crypto.h"

namespace micropixel::host::voice {
namespace {

constexpr char kNvsPartition[] = "nvs";
constexpr char kNvsNamespace[] = "voice";
constexpr char kNvsKey[] = "profile";
constexpr char kPreferencesKey[] = "settings";
constexpr uint32_t kPreferencesMagic = 0x31505642U;  // BVP1
constexpr uint16_t kPreferencesVersion = 1U;

struct StoredPreferences final {
    uint32_t magic{};
    uint16_t version{};
    uint16_t size{};
    micropixel_voice_preferences_t value{};
};

bool StartsWith(const char* text, const char* prefix) { return std::strncmp(text, prefix, std::strlen(prefix)) == 0; }

void WipeProfileData(VoiceProfileData& data) {
    auto* bytes = reinterpret_cast<volatile uint8_t*>(&data);
    for (size_t index = 0U; index < sizeof(data); ++index) bytes[index] = 0U;
}

bool ValidProfileUrls(const VoiceProfileData& data) {
    const bool secure = StartsWith(data.url.data(), "wss://");
    const bool insecure = StartsWith(data.url.data(), "ws://") && (data.flags & kVoiceProfileAllowInsecure) != 0U;
    return (secure || insecure) && (!secure || data.ca_length != 0U);
}

}  // namespace

VoiceProfileStore::VoiceProfileStore() {
    preferences_.size = sizeof(preferences_);
    preferences_.response_gain_per_mille = 300U;
    preferences_.local_commands_enabled = 1U;
}

VoiceProfileStore::~VoiceProfileStore() {
    WipeProfileData(profile_staging_);
    WipeProfileData(profile_);
}

bool VoiceProfileStore::LoadProfile() {
    nvs_handle_t handle{};
    if (nvs_open_from_partition(kNvsPartition, kNvsNamespace, NVS_READONLY, &handle) != ESP_OK) return false;
    size_t size = sizeof(profile_);
    const esp_err_t status = nvs_get_blob(handle, kNvsKey, &profile_, &size);
    nvs_close(handle);
    if (status != ESP_OK || size != sizeof(profile_) || profile_.magic != kVoiceProfileMagic ||
        profile_.url_length == 0U || profile_.url_length >= profile_.url.size() ||
        profile_.ca_length >= profile_.ca_pem.size() || profile_.token_length == 0U ||
        profile_.token_length >= profile_.token.size() || profile_.url[profile_.url_length] != '\0' ||
        profile_.ca_pem[profile_.ca_length] != '\0' || profile_.token[profile_.token_length] != '\0' ||
        !ValidProfileUrls(profile_)) {
        WipeProfileData(profile_);
        return false;
    }
    return true;
}

void VoiceProfileStore::LoadPreferences() {
    StoredPreferences stored{};
    nvs_handle_t handle{};
    if (nvs_open_from_partition(kNvsPartition, kNvsNamespace, NVS_READONLY, &handle) != ESP_OK) return;
    size_t size = sizeof(stored);
    const esp_err_t status = nvs_get_blob(handle, kPreferencesKey, &stored, &size);
    nvs_close(handle);
    if (status != ESP_OK || size != sizeof(stored) || stored.magic != kPreferencesMagic ||
        stored.version != kPreferencesVersion || stored.size != sizeof(stored) ||
        stored.value.size != sizeof(stored.value) || stored.value.response_gain_per_mille > 1000U ||
        stored.value.local_commands_enabled > 1U || stored.value.reserved0 != 0U || stored.value.reserved1 != 0U) {
        return;
    }
    {
        std::lock_guard lock(mutex_);
        preferences_ = stored.value;
    }
    local_commands_enabled_.store(stored.value.local_commands_enabled != 0U, std::memory_order_release);
}

int32_t VoiceProfileStore::SavePreferences(const micropixel_voice_preferences_t& preferences) {
    const StoredPreferences stored{.magic = kPreferencesMagic,
                                   .version = kPreferencesVersion,
                                   .size = sizeof(StoredPreferences),
                                   .value = preferences};
    nvs_handle_t handle{};
    esp_err_t status = nvs_open_from_partition(kNvsPartition, kNvsNamespace, NVS_READWRITE, &handle);
    if (status == ESP_OK) status = nvs_set_blob(handle, kPreferencesKey, &stored, sizeof(stored));
    if (status == ESP_OK) status = nvs_commit(handle);
    if (handle != 0U) nvs_close(handle);
    return status == ESP_OK ? MICROPIXEL_STATUS_OK : MICROPIXEL_STATUS_INTERNAL;
}

int32_t VoiceProfileStore::Configure(std::span<const uint8_t> bytes) {
    if (bytes.size() < sizeof(VoiceProfileWireHeader)) return MICROPIXEL_STATUS_INVALID_ARGUMENT;
    VoiceProfileWireHeader header{};
    std::memcpy(&header, bytes.data(), sizeof(header));
    const size_t expected = sizeof(header) + header.url_length + header.ca_length + header.token_length;
    if (header.magic != kVoiceProfileMagic || header.version != kVoiceProfileVersion || header.size != sizeof(header) ||
        header.reserved0 != 0U || (header.flags & ~kVoiceProfileAllowInsecure) != 0U || expected != bytes.size() ||
        header.url_length == 0U || header.url_length > 256U || header.ca_length > 4096U || header.token_length == 0U ||
        header.token_length > 1024U) {
        return MICROPIXEL_STATUS_INVALID_ARGUMENT;
    }
    VoiceProfileData& candidate = profile_staging_;
    WipeProfileData(candidate);
    candidate.magic = kVoiceProfileMagic;
    {
        std::lock_guard lock(mutex_);
        candidate.revision = header.revision == 0U ? profile_.revision + 1U : header.revision;
    }
    candidate.flags = header.flags;
    candidate.url_length = header.url_length;
    candidate.ca_length = header.ca_length;
    candidate.token_length = header.token_length;
    const uint8_t* cursor = bytes.data() + sizeof(header);
    std::memcpy(candidate.url.data(), cursor, header.url_length);
    cursor += header.url_length;
    std::memcpy(candidate.ca_pem.data(), cursor, header.ca_length);
    cursor += header.ca_length;
    std::memcpy(candidate.token.data(), cursor, header.token_length);
    if (!ValidProfileUrls(candidate)) {
        WipeProfileData(candidate);
        return MICROPIXEL_STATUS_INVALID_ARGUMENT;
    }
    nvs_handle_t handle{};
    esp_err_t status = nvs_open_from_partition(kNvsPartition, kNvsNamespace, NVS_READWRITE, &handle);
    if (status == ESP_OK) status = nvs_set_blob(handle, kNvsKey, &candidate, sizeof(candidate));
    if (status == ESP_OK) status = nvs_commit(handle);
    if (handle != 0U) nvs_close(handle);
    if (status != ESP_OK) {
        WipeProfileData(candidate);
        return MICROPIXEL_STATUS_INTERNAL;
    }
    {
        std::lock_guard lock(mutex_);
        std::memcpy(&profile_, &candidate, sizeof(profile_));
    }
    WipeProfileData(candidate);
    return MICROPIXEL_STATUS_OK;
}

int32_t VoiceProfileStore::ClearProfile() {
    nvs_handle_t handle{};
    esp_err_t status = nvs_open_from_partition(kNvsPartition, kNvsNamespace, NVS_READWRITE, &handle);
    if (status == ESP_OK) status = nvs_erase_key(handle, kNvsKey);
    if (status == ESP_ERR_NVS_NOT_FOUND) status = ESP_OK;
    if (status == ESP_OK) status = nvs_commit(handle);
    if (handle != 0U) nvs_close(handle);
    if (status != ESP_OK) return MICROPIXEL_STATUS_INTERNAL;
    std::lock_guard lock(mutex_);
    WipeProfileData(profile_);
    return MICROPIXEL_STATUS_OK;
}

VoiceProfileStatus VoiceProfileStore::ProfileStatus() const {
    std::lock_guard lock(mutex_);
    VoiceProfileStatus status{};
    status.configured = profile_.magic == kVoiceProfileMagic;
    status.allow_insecure = (profile_.flags & kVoiceProfileAllowInsecure) != 0U;
    status.revision = profile_.revision;
    status.url = profile_.url;
    if (status.configured && profile_.ca_length != 0U) {
        std::array<uint8_t, 32U> digest{};
        size_t digest_length = 0U;
        if (psa_crypto_init() == PSA_SUCCESS &&
            psa_hash_compute(PSA_ALG_SHA_256, reinterpret_cast<const uint8_t*>(profile_.ca_pem.data()),
                             profile_.ca_length, digest.data(), digest.size(), &digest_length) == PSA_SUCCESS &&
            digest_length == digest.size()) {
            for (size_t index = 0U; index < digest.size(); ++index) {
                std::snprintf(status.certificate_fingerprint.data() + index * 2U, 3U, "%02x", digest[index]);
            }
        }
    }
    if (status.configured) {
        const size_t suffix = std::min<size_t>(8U, profile_.token_length);
        std::memcpy(status.token_suffix.data(), profile_.token.data() + profile_.token_length - suffix, suffix);
    }
    return status;
}

bool VoiceProfileStore::IsConfigured() const {
    std::lock_guard lock(mutex_);
    return profile_.magic == kVoiceProfileMagic;
}

uint32_t VoiceProfileStore::ProfileRevision() const {
    std::lock_guard lock(mutex_);
    return profile_.revision;
}

micropixel_voice_preferences_t VoiceProfileStore::GetPreferences() const {
    std::lock_guard lock(mutex_);
    return preferences_;
}

int32_t VoiceProfileStore::UpdatePreferences(const micropixel_voice_set_preferences_request_t& request,
                                               micropixel_voice_preferences_t& updated_out, bool& changed_out) {
    constexpr uint16_t kKnownMask =
        MICROPIXEL_VOICE_PREFERENCE_RESPONSE_GAIN | MICROPIXEL_VOICE_PREFERENCE_LOCAL_COMMANDS;
    changed_out = false;
    if (request.size != sizeof(request) || request.mask == 0U || (request.mask & ~kKnownMask) != 0U ||
        request.response_gain_per_mille > 1000U || request.local_commands_enabled > 1U || request.reserved0 != 0U) {
        return MICROPIXEL_STATUS_INVALID_ARGUMENT;
    }
    micropixel_voice_preferences_t candidate{};
    {
        std::lock_guard lock(mutex_);
        candidate = preferences_;
        if ((request.mask & MICROPIXEL_VOICE_PREFERENCE_RESPONSE_GAIN) != 0U) {
            candidate.response_gain_per_mille = request.response_gain_per_mille;
        }
        if ((request.mask & MICROPIXEL_VOICE_PREFERENCE_LOCAL_COMMANDS) != 0U) {
            candidate.local_commands_enabled = request.local_commands_enabled;
        }
        if (candidate.response_gain_per_mille == preferences_.response_gain_per_mille &&
            candidate.local_commands_enabled == preferences_.local_commands_enabled) {
            updated_out = preferences_;
            return MICROPIXEL_STATUS_OK;
        }
        ++candidate.revision;
        if (candidate.revision == 0U) ++candidate.revision;
    }
    const int32_t status = SavePreferences(candidate);
    if (status != MICROPIXEL_STATUS_OK) return status;
    {
        std::lock_guard lock(mutex_);
        preferences_ = candidate;
    }
    local_commands_enabled_.store(candidate.local_commands_enabled != 0U, std::memory_order_release);
    updated_out = candidate;
    changed_out = true;
    return MICROPIXEL_STATUS_OK;
}

}  // namespace micropixel::host::voice
