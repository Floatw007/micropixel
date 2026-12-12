#ifndef MICROPIXEL_HOST_VOICE_VOICE_GATEWAY_TRANSPORT_HPP
#define MICROPIXEL_HOST_VOICE_VOICE_GATEWAY_TRANSPORT_HPP

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "esp_websocket_client.h"
#include "host/voice/voice_profile_store.hpp"
#include "host/voice/voice_session_state.hpp"

namespace micropixel::host::voice {

class VoiceGatewayEventListener {
   public:
    virtual ~VoiceGatewayEventListener() = default;

    [[nodiscard]] virtual VoiceSessionIdentity CurrentSessionIdentity() const = 0;
    virtual void OnGatewayReady() = 0;
    virtual void OnGatewaySessionStarted() = 0;
    virtual void OnGatewayTranscript(const char* text, size_t length, bool final) = 0;
    virtual void OnGatewayResponseTextDelta(const char* text, size_t length) = 0;
    virtual void OnGatewayResponseTextFinal() = 0;
    virtual void OnGatewayResponseAudioStart() = 0;
    virtual void OnGatewayResponseAudioStop() = 0;
    virtual void OnGatewayResponseAudioFrame(uint32_t sequence, const uint8_t* opus_payload, size_t payload_length) = 0;
    virtual void OnGatewaySessionEnded() = 0;
    virtual void OnGatewayError() = 0;
};

class VoiceGatewayTransport final {
   public:
    static constexpr uint8_t kProtocolVersion = 2U;
    static constexpr uint8_t kInputAudioKind = 1U;
    static constexpr uint8_t kOutputAudioKind = 2U;
    static constexpr size_t kAudioHeaderSize = 28U;
    static constexpr uint32_t kConnectTimeoutMs = 15000U;
    static constexpr uint32_t kSendTimeoutMs = 5000U;

    VoiceGatewayTransport() = default;
    VoiceGatewayTransport(const VoiceGatewayTransport&) = delete;
    VoiceGatewayTransport& operator=(const VoiceGatewayTransport&) = delete;
    ~VoiceGatewayTransport();

    [[nodiscard]] bool Start(const VoiceProfileData& profile, VoiceGatewayEventListener& listener);
    void StopAndDestroy();

    [[nodiscard]] bool IsConnected() const { return connected_.load(std::memory_order_acquire); }
    [[nodiscard]] bool IsReady() const { return ready_.load(std::memory_order_acquire); }
    [[nodiscard]] bool IsSessionStarted() const { return session_started_.load(std::memory_order_acquire); }
    void ResetSessionStarted() { session_started_.store(false, std::memory_order_release); }

    [[nodiscard]] bool SendText(const char* text, uint32_t timeout_ms = kSendTimeoutMs);
    [[nodiscard]] bool SendCancel(uint32_t session_id, uint32_t generation);
    [[nodiscard]] bool SendAudioFrame(uint32_t session_id, uint32_t generation, uint32_t sequence,
                                      uint64_t timestamp_us, const uint8_t* packet, size_t length);

   private:
    static void WebsocketEvent(void* args, const char* base, int32_t event_id, void* event_data);
    void OnWebsocketEvent(int32_t event_id, void* raw_event);
    void HandleText(const char* bytes, size_t length);
    void HandleAudio(const uint8_t* bytes, size_t length);

    mutable std::mutex send_mutex_;
    esp_websocket_client_handle_t websocket_{};
    VoiceGatewayEventListener* listener_{};
    std::atomic<bool> closing_{};
    std::atomic<bool> connected_{};
    std::atomic<bool> ready_{};
    std::atomic<bool> session_started_{};

    std::array<char, 8193U> text_message_{};
    std::array<char, 1100U> header_workspace_{};
    std::array<uint8_t, kAudioHeaderSize + 512U> audio_wire_workspace_{};
};

}  // namespace micropixel::host::voice

#endif
