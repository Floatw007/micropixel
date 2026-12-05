#ifndef MICROPIXEL_HOST_VOICE_VOICE_PROFILE_STORE_HPP
#define MICROPIXEL_HOST_VOICE_VOICE_PROFILE_STORE_HPP

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <span>

#include "abi/micropixel_abi.h"

namespace micropixel::host::voice {

inline constexpr uint32_t kVoiceProfileMagic = 0x3158504dU;  // MPX1
inline constexpr uint16_t kVoiceProfileVersion = 1U;
inline constexpr uint16_t kVoiceProfileAllowInsecure = 1U << 0U;

struct VoiceProfileWireHeader final {
    uint32_t magic{};
    uint16_t version{};
    uint16_t size{};
    uint32_t revision{};
    uint16_t url_length{};
    uint16_t ca_length{};
    uint16_t token_length{};
    uint16_t flags{};
    uint32_t reserved0{};
};
static_assert(sizeof(VoiceProfileWireHeader) == 24U);

struct VoiceProfileStatus final {
    bool configured{};
    bool allow_insecure{};
    uint32_t revision{};
    std::array<char, 257U> url{};
    std::array<char, 65U> certificate_fingerprint{};
    std::array<char, 9U> token_suffix{};
};

struct VoiceProfileData final {
    uint32_t magic{};
    uint32_t revision{};
    uint16_t flags{};
    uint16_t url_length{};
    uint16_t ca_length{};
    uint16_t token_length{};
    std::array<char, 257U> url{};
    std::array<char, 4097U> ca_pem{};
    std::array<char, 1025U> token{};
};

class VoiceProfileStore final {
   public:
    VoiceProfileStore();
    VoiceProfileStore(const VoiceProfileStore&) = delete;
    VoiceProfileStore& operator=(const VoiceProfileStore&) = delete;
    ~VoiceProfileStore();

    [[nodiscard]] bool LoadProfile();
    void LoadPreferences();

    [[nodiscard]] int32_t Configure(std::span<const uint8_t> bytes);
    [[nodiscard]] int32_t ClearProfile();
    [[nodiscard]] VoiceProfileStatus ProfileStatus() const;

    [[nodiscard]] bool IsConfigured() const;
    [[nodiscard]] uint32_t ProfileRevision() const;
    [[nodiscard]] const VoiceProfileData& ActiveProfileForSession() const { return profile_; }

    [[nodiscard]] micropixel_voice_preferences_t GetPreferences() const;
    [[nodiscard]] bool LocalCommandsEnabled() const {
        return local_commands_enabled_.load(std::memory_order_acquire);
    }
    [[nodiscard]] const std::atomic<bool>& LocalCommandsEnabledRef() const { return local_commands_enabled_; }
    [[nodiscard]] int32_t UpdatePreferences(const micropixel_voice_set_preferences_request_t& request,
                                            micropixel_voice_preferences_t& updated_out, bool& changed_out);

   private:
    [[nodiscard]] static int32_t SavePreferences(const micropixel_voice_preferences_t& preferences);

    mutable std::mutex mutex_;
    VoiceProfileData profile_{};
    VoiceProfileData profile_staging_{};
    micropixel_voice_preferences_t preferences_{};
    std::atomic<bool> local_commands_enabled_{true};
};

}  // namespace micropixel::host::voice

#endif
