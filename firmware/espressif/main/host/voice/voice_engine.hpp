#ifndef MICROPIXEL_HOST_VOICE_VOICE_ENGINE_HPP
#define MICROPIXEL_HOST_VOICE_VOICE_ENGINE_HPP

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

#include "device/contracts/audio.hpp"
#include "device/contracts/audio_input.hpp"
#include "device/contracts/voice.hpp"
#include "host/network/network.hpp"
#include "host/voice/voice_profile_store.hpp"
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32P4
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/voice/voice_audio_pipeline.hpp"
#include "host/voice/voice_gateway_transport.hpp"
#include "host/voice/voice_session_state.hpp"
#include "host/voice/voice_speech_frontend.hpp"
#endif

namespace micropixel::host::voice {

#if CONFIG_IDF_TARGET_ESP32P4
class VoiceEngine final : public device::Voice, private VoiceGatewayEventListener {
#else
class VoiceEngine final : public device::Voice {
#endif
   public:
    VoiceEngine(device::Audio& audio, device::AudioInput& input, network::Network& network);
    VoiceEngine(const VoiceEngine&) = delete;
    VoiceEngine& operator=(const VoiceEngine&) = delete;
    ~VoiceEngine() override;

#if CONFIG_IDF_TARGET_ESP32P4
    [[nodiscard]] bool valid() const { return audio_pipeline_.valid(); }  // NOLINT(readability-identifier-naming)
#else
    [[nodiscard]] bool valid() const { return valid_; }  // NOLINT(readability-identifier-naming)
#endif
    [[nodiscard]] int32_t Configure(std::span<const uint8_t> bytes);
    [[nodiscard]] int32_t ClearProfile();
    [[nodiscard]] VoiceProfileStatus ProfileStatus() const;

    [[nodiscard]] int32_t GetInfo(micropixel_voice_info_t& info) const override;
    [[nodiscard]] int32_t StartSession() override;
    [[nodiscard]] int32_t CancelSession() override;
    [[nodiscard]] int32_t GetState(micropixel_voice_state_response_t& state) const override;
    [[nodiscard]] int32_t ReadText(uint8_t kind, uint32_t revision, uint32_t offset, std::span<uint8_t> destination,
                                   device::VoiceTextResult& result) const override;
    [[nodiscard]] int32_t GetPreferences(micropixel_voice_preferences_t& preferences) const override;
    [[nodiscard]] int32_t SetPreferences(const micropixel_voice_set_preferences_request_t& preferences) override;
    [[nodiscard]] int32_t GetDiagnostics(micropixel_voice_diagnostics_t& diagnostics) const override;
    [[nodiscard]] int32_t RunDiagnostic(uint8_t kind) override;
    [[nodiscard]] int32_t ClearContext() override;
    void BindUpdateSink(device::VoiceUpdateSink sink, void* context) override;
    void UnbindUpdateSink(void* context) override;

   private:
#if CONFIG_IDF_TARGET_ESP32P4
    static constexpr uint32_t kSampleRate = VoiceAudioPipeline::kSampleRate;
    static constexpr uint32_t kFrameSamples = VoiceAudioPipeline::kFrameSamples;
    static constexpr uint32_t kCaptureReadFrames = MICROPIXEL_AUDIO_INPUT_MAX_READ_FRAMES;
    static constexpr uint32_t kTranscriptCapacity = VoiceSessionState::kTranscriptCapacity;
    static constexpr uint32_t kResponseCapacity = VoiceSessionState::kResponseCapacity;

    static void TaskEntry(void* context);
    static void OnSpeechWakeWord(void* context);
    static void OnSpeechLocalCommand(void* context, uint8_t command_id);
    static void OnSpeechFollowUpSpeech(void* context);
    static void OnSpeechFollowUpExpired(void* context);
    static bool IsSpeechSessionActive(void* context);
    static bool SendAudioPacket(void* context, const uint8_t* packet, size_t length, uint32_t sequence,
                                uint64_t timestamp_us);

    [[nodiscard]] VoiceSessionIdentity CurrentSessionIdentity() const override;
    void OnGatewayReady() override;
    void OnGatewaySessionStarted() override;
    void OnGatewayTranscript(const char* text, size_t length, bool final) override;
    void OnGatewayResponseTextDelta(const char* text, size_t length) override;
    void OnGatewayResponseTextFinal() override;
    void OnGatewayResponseAudioStart() override;
    void OnGatewayResponseAudioStop() override;
    void OnGatewayResponseAudioFrame(uint32_t sequence, const uint8_t* opus_payload, size_t payload_length) override;
    void OnGatewaySessionEnded() override;
    void OnGatewayError() override;

    [[nodiscard]] int32_t StartSessionInternal(bool host_owned);
    [[nodiscard]] int32_t CancelSessionInternal(bool from_host);
    [[nodiscard]] bool RunSession();
    [[nodiscard]] bool WaitForTransportReady(uint32_t timeout_ms, bool wait_ready, bool wait_session_started);
    void CompleteLocalCommand(uint8_t command_id);
    [[nodiscard]] bool FinishPendingLocalCommand();
    [[nodiscard]] bool RouteOnline() const;
    void ReleaseTurnResources();
    void DestroyTransport();

    device::Audio& audio_;
    device::AudioInput& input_;
    network::Network& network_;
    VoiceProfileStore profile_store_{};
    VoiceSessionState session_state_{};
    VoiceAudioPipeline audio_pipeline_;
    VoiceGatewayTransport transport_{};
    VoiceSpeechFrontend speech_frontend_;

    TaskHandle_t session_task_handle_{};
    std::atomic<uint8_t> local_command_pending_{};
    std::atomic<bool> context_clear_pending_{};
    uint32_t transport_profile_revision_{};
    bool transport_host_owned_{};
    bool capture_owned_{};
    bool output_paused_for_capture_{};
    bool network_realtime_{};
    bool session_online_{};
    std::array<char, 128U> session_start_message_{};
    std::array<char, 128U> commit_message_{};
    std::array<int16_t, kCaptureReadFrames> capture_read_workspace_{};
    std::array<int16_t, kFrameSamples> capture_workspace_{};
#else
    static constexpr uint32_t kSampleRate = 16000U;
    static constexpr uint32_t kTranscriptCapacity = 512U;
    static constexpr uint32_t kResponseCapacity = 4096U;

    device::Audio& audio_;
    device::AudioInput& input_;
    network::Network& network_;
    device::VoiceUpdateSink sink_{};
    void* sink_context_{};
    bool valid_{false};
#endif
};

}  // namespace micropixel::host::voice

#endif
