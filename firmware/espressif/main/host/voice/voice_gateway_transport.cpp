#include "host/voice/voice_gateway_transport.hpp"

#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "cJSON.h"
#include "freertos/FreeRTOS.h"

namespace micropixel::host::voice {
namespace {

constexpr uint8_t kWebsocketTextOpcode = 0x1U;
constexpr uint8_t kWebsocketBinaryOpcode = 0x2U;
constexpr uint32_t kCancelTimeoutMs = 100U;

void Store32(uint8_t* out, uint32_t value) {
    for (uint32_t index = 0U; index < 4U; ++index) out[index] = static_cast<uint8_t>(value >> (index * 8U));
}

void Store64(uint8_t* out, uint64_t value) {
    for (uint32_t index = 0U; index < 8U; ++index) out[index] = static_cast<uint8_t>(value >> (index * 8U));
}

uint32_t Load32(const uint8_t* in) {
    return static_cast<uint32_t>(in[0]) | (static_cast<uint32_t>(in[1]) << 8U) |
           (static_cast<uint32_t>(in[2]) << 16U) | (static_cast<uint32_t>(in[3]) << 24U);
}

}  // namespace

VoiceGatewayTransport::~VoiceGatewayTransport() { StopAndDestroy(); }

bool VoiceGatewayTransport::Start(const VoiceProfileData& profile, VoiceGatewayEventListener& listener) {
    StopAndDestroy();
    connected_.store(false, std::memory_order_release);
    ready_.store(false, std::memory_order_release);
    session_started_.store(false, std::memory_order_release);

    std::snprintf(header_workspace_.data(), header_workspace_.size(), "Authorization: Bearer %s\r\n",
                  profile.token.data());
    esp_websocket_client_config_t config{};
    config.uri = profile.url.data();
    config.headers = header_workspace_.data();
    config.cert_pem = profile.ca_length == 0U ? nullptr : profile.ca_pem.data();
    config.disable_auto_reconnect = true;
    config.network_timeout_ms = kConnectTimeoutMs;

    esp_websocket_client_handle_t websocket = esp_websocket_client_init(&config);
    if (websocket == nullptr) return false;
    {
        std::lock_guard lock(send_mutex_);
        listener_ = &listener;
        closing_.store(false, std::memory_order_release);
        websocket_ = websocket;
    }
    if (esp_websocket_register_events(websocket, WEBSOCKET_EVENT_ANY, WebsocketEvent, this) != ESP_OK ||
        esp_websocket_client_start(websocket) != ESP_OK) {
        StopAndDestroy();
        return false;
    }
    return true;
}

void VoiceGatewayTransport::StopAndDestroy() {
    closing_.store(true, std::memory_order_release);
    esp_websocket_client_handle_t websocket = nullptr;
    {
        std::lock_guard lock(send_mutex_);
        websocket = websocket_;
        websocket_ = nullptr;
    }
    if (websocket != nullptr) {
        // stop() joins the WebSocket task, so OnWebsocketEvent cannot observe
        // listener_ once it returns.
        (void)esp_websocket_client_stop(websocket);
        (void)esp_websocket_client_destroy(websocket);
    }
    {
        std::lock_guard lock(send_mutex_);
        listener_ = nullptr;
    }
    connected_.store(false, std::memory_order_release);
    ready_.store(false, std::memory_order_release);
    session_started_.store(false, std::memory_order_release);
}

bool VoiceGatewayTransport::SendText(const char* text, uint32_t timeout_ms) {
    if (text == nullptr || closing_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(send_mutex_);
    if (closing_.load(std::memory_order_acquire) || websocket_ == nullptr ||
        !connected_.load(std::memory_order_acquire)) {
        return false;
    }
    return esp_websocket_client_send_text(websocket_, text, std::strlen(text), pdMS_TO_TICKS(timeout_ms)) > 0;
}

bool VoiceGatewayTransport::SendCancel(uint32_t session_id, uint32_t generation) {
    std::array<char, 128U> message{};
    const int length = std::snprintf(message.data(), message.size(),
                                     "{\"type\":\"session.cancel\",\"session_id\":%" PRIu32 ",\"generation\":%" PRIu32
                                     "}",
                                     session_id, generation);
    if (length <= 0 || static_cast<size_t>(length) >= message.size()) return false;
    return SendText(message.data(), kCancelTimeoutMs);
}

bool VoiceGatewayTransport::SendAudioFrame(uint32_t session_id, uint32_t generation, uint32_t sequence,
                                           uint64_t timestamp_us, const uint8_t* packet, size_t length) {
    if (packet == nullptr || length == 0U || length > audio_wire_workspace_.size() - kAudioHeaderSize ||
        closing_.load(std::memory_order_acquire)) {
        return false;
    }
    std::lock_guard lock(send_mutex_);
    if (closing_.load(std::memory_order_acquire) || websocket_ == nullptr ||
        !connected_.load(std::memory_order_acquire)) {
        return false;
    }
    audio_wire_workspace_[0] = kProtocolVersion;
    audio_wire_workspace_[1] = kInputAudioKind;
    audio_wire_workspace_[2] = 0U;
    audio_wire_workspace_[3] = 0U;
    Store32(audio_wire_workspace_.data() + 4U, session_id);
    Store32(audio_wire_workspace_.data() + 8U, generation);
    Store32(audio_wire_workspace_.data() + 12U, sequence);
    Store64(audio_wire_workspace_.data() + 16U, timestamp_us);
    Store32(audio_wire_workspace_.data() + 24U, static_cast<uint32_t>(length));
    std::memcpy(audio_wire_workspace_.data() + kAudioHeaderSize, packet, length);
    return esp_websocket_client_send_bin(websocket_, reinterpret_cast<const char*>(audio_wire_workspace_.data()),
                                         kAudioHeaderSize + length, pdMS_TO_TICKS(kSendTimeoutMs)) > 0;
}

void VoiceGatewayTransport::WebsocketEvent(void* args, const char*, int32_t event_id, void* event_data) {
    if (args != nullptr) static_cast<VoiceGatewayTransport*>(args)->OnWebsocketEvent(event_id, event_data);
}

void VoiceGatewayTransport::OnWebsocketEvent(int32_t event_id, void* raw_event) {
    if (closing_.load(std::memory_order_acquire)) return;
    if (event_id == WEBSOCKET_EVENT_CONNECTED) {
        connected_.store(true, std::memory_order_release);
        return;
    }
    if (event_id == WEBSOCKET_EVENT_DISCONNECTED || event_id == WEBSOCKET_EVENT_CLOSED ||
        event_id == WEBSOCKET_EVENT_FINISH || event_id == WEBSOCKET_EVENT_ERROR) {
        connected_.store(false, std::memory_order_release);
        return;
    }
    if (event_id != WEBSOCKET_EVENT_DATA || raw_event == nullptr) return;
    auto* event = static_cast<esp_websocket_event_data_t*>(raw_event);
    if (event->data_ptr == nullptr || event->data_len <= 0) return;
    if (event->op_code == kWebsocketBinaryOpcode && event->fin) {
        HandleAudio(reinterpret_cast<const uint8_t*>(event->data_ptr), static_cast<size_t>(event->data_len));
    } else if (event->op_code == kWebsocketTextOpcode && event->fin) {
        HandleText(event->data_ptr, static_cast<size_t>(event->data_len));
    }
}

void VoiceGatewayTransport::HandleText(const char* bytes, size_t length) {
    if (listener_ == nullptr || length == 0U || length >= text_message_.size()) return;
    const VoiceSessionIdentity current = listener_->CurrentSessionIdentity();
    std::memcpy(text_message_.data(), bytes, length);
    text_message_[length] = '\0';
    cJSON* root = cJSON_ParseWithLength(text_message_.data(), length);
    if (root == nullptr) return;
    const cJSON* type = cJSON_GetObjectItemCaseSensitive(root, "type");
    const char* type_text = cJSON_IsString(type) ? type->valuestring : nullptr;
    if (type_text == nullptr) {
        cJSON_Delete(root);
        return;
    }
    const bool connection_event = std::strcmp(type_text, "ready") == 0 || std::strcmp(type_text, "pong") == 0;
    const cJSON* session_id = cJSON_GetObjectItemCaseSensitive(root, "session_id");
    const cJSON* generation = cJSON_GetObjectItemCaseSensitive(root, "generation");
    const bool has_identity = cJSON_IsNumber(session_id) && cJSON_IsNumber(generation) &&
                              session_id->valuedouble >= 1.0 && session_id->valuedouble <= 4294967295.0 &&
                              generation->valuedouble >= 1.0 && generation->valuedouble <= 4294967295.0 &&
                              std::floor(session_id->valuedouble) == session_id->valuedouble &&
                              std::floor(generation->valuedouble) == generation->valuedouble;
    const bool identity_matches = has_identity &&
                                  static_cast<uint32_t>(session_id->valuedouble) == current.session_id &&
                                  static_cast<uint32_t>(generation->valuedouble) == current.generation;
    if (!connection_event && std::strcmp(type_text, "error") != 0 && !identity_matches) {
        cJSON_Delete(root);
        return;
    }
    if (std::strcmp(type_text, "error") == 0 && has_identity && !identity_matches) {
        cJSON_Delete(root);
        return;
    }
    if (std::strcmp(type_text, "ready") == 0) {
        ready_.store(true, std::memory_order_release);
        listener_->OnGatewayReady();
    } else if (std::strcmp(type_text, "session.started") == 0) {
        session_started_.store(true, std::memory_order_release);
        listener_->OnGatewaySessionStarted();
    } else if (std::strcmp(type_text, "transcript.snapshot") == 0 || std::strcmp(type_text, "transcript.final") == 0) {
        const cJSON* text = cJSON_GetObjectItemCaseSensitive(root, "text");
        if (cJSON_IsString(text)) {
            listener_->OnGatewayTranscript(text->valuestring, std::strlen(text->valuestring),
                                           std::strcmp(type_text, "transcript.final") == 0);
        }
    } else if (std::strcmp(type_text, "response.text.delta") == 0) {
        const cJSON* text = cJSON_GetObjectItemCaseSensitive(root, "text");
        if (cJSON_IsString(text)) {
            listener_->OnGatewayResponseTextDelta(text->valuestring, std::strlen(text->valuestring));
        }
    } else if (std::strcmp(type_text, "response.text.final") == 0) {
        listener_->OnGatewayResponseTextFinal();
    } else if (std::strcmp(type_text, "response.audio.start") == 0) {
        listener_->OnGatewayResponseAudioStart();
    } else if (std::strcmp(type_text, "response.audio.stop") == 0) {
        listener_->OnGatewayResponseAudioStop();
    } else if (std::strcmp(type_text, "session.ended") == 0) {
        listener_->OnGatewaySessionEnded();
    } else if (std::strcmp(type_text, "error") == 0) {
        listener_->OnGatewayError();
    }
    cJSON_Delete(root);
}

void VoiceGatewayTransport::HandleAudio(const uint8_t* bytes, size_t length) {
    if (listener_ == nullptr || length <= kAudioHeaderSize) return;
    const VoiceSessionIdentity current = listener_->CurrentSessionIdentity();
    if (bytes[0] != kProtocolVersion || bytes[1] != kOutputAudioKind || bytes[2] != 0U || bytes[3] != 0U ||
        Load32(bytes + 4U) != current.session_id || Load32(bytes + 8U) != current.generation ||
        Load32(bytes + 24U) != length - kAudioHeaderSize) {
        return;
    }
    listener_->OnGatewayResponseAudioFrame(Load32(bytes + 12U), bytes + kAudioHeaderSize, length - kAudioHeaderSize);
}

}  // namespace micropixel::host::voice
