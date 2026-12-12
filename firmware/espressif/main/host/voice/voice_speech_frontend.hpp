#ifndef MICROPIXEL_HOST_VOICE_VOICE_SPEECH_FRONTEND_HPP
#define MICROPIXEL_HOST_VOICE_VOICE_SPEECH_FRONTEND_HPP

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

#include "device/contracts/audio_input.hpp"
#include "esp_afe_sr_iface.h"
#include "esp_mn_iface.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "model_path.h"
#include "sdkconfig.h"

#if CONFIG_PM_ENABLE
#include "esp_pm.h"
#endif

namespace micropixel::host::voice {

class VoiceSpeechFrontend final {
   public:
    static constexpr uint32_t kSampleRate = 16000U;
    static constexpr uint32_t kFrameSamples = 320U;
    static constexpr uint32_t kPrerollFrames = 6400U;
    static constexpr uint32_t kHandshakeCaptureFrames = kSampleRate * 21U;
    static constexpr uint32_t kSpeechFeedCapacity = 1024U;
    static constexpr uint32_t kMultiNetChunkCapacity = 1024U;

    using WakeCallback = void (*)(void* context);
    using LocalCommandCallback = void (*)(void* context, uint8_t command_id);
    using SessionActiveCallback = bool (*)(void* context);
    using FollowUpSpeechCallback = void (*)(void* context);
    using FollowUpExpiredCallback = void (*)(void* context);

    struct HandshakeBufferSnapshot final {
        uint32_t oldest{};
        uint32_t size{};
        uint32_t preroll{};
        bool overflow{};
    };

    VoiceSpeechFrontend(device::AudioInput& input, void* capture_owner);
    VoiceSpeechFrontend(const VoiceSpeechFrontend&) = delete;
    VoiceSpeechFrontend& operator=(const VoiceSpeechFrontend&) = delete;
    ~VoiceSpeechFrontend();

    [[nodiscard]] bool Initialize(const std::atomic<bool>& local_commands_enabled, WakeCallback on_wake,
                                  LocalCommandCallback on_local_command, SessionActiveCallback is_session_active,
                                  void* callback_context);
    void SetFollowUpCallbacks(FollowUpSpeechCallback on_follow_up_speech, FollowUpExpiredCallback on_follow_up_expired);
    void Shutdown();

    [[nodiscard]] bool HasWakeWord() const { return afe_data_ != nullptr; }
    [[nodiscard]] bool HasLocalCommands() const { return multinet_data_ != nullptr; }
    [[nodiscard]] uint32_t SpeechFeedFrames() const { return speech_feed_frames_; }

    void ResetLocalCommands();
    [[nodiscard]] uint8_t FeedLocalCommands(const int16_t* samples, uint32_t frames);
    void ArmFollowUpWindow(uint32_t duration_ms = 6000U, uint32_t guard_ms = 350U);
    bool DisarmFollowUpWindow();
    [[nodiscard]] bool IsFollowUpActive() const { return follow_up_deadline_us_.load(std::memory_order_acquire) != 0; }

    void ArmHandshakeCapture();
    void CancelHandshakeCapture();
    [[nodiscard]] HandshakeBufferSnapshot FinishHandshakeCapture();
    void CopyHandshakeSlice(uint32_t oldest, uint32_t start_offset, int16_t* destination, uint32_t count) const;

    [[nodiscard]] bool TakeoverForSession(uint32_t timeout_ms, bool& vadnet_available_out);
    void ReleaseFromSession();
    void RunSessionVadStep(const int16_t* samples, uint32_t frames, bool& vadnet_speech_inout,
                           uint8_t& local_command_inout);

   private:
    static void SpeechFeedTaskEntry(void* context);
    static void SpeechDetectTaskEntry(void* context);
    void RunSpeechFeed();
    void RunSpeechDetect();
    [[nodiscard]] bool InitializeLocalCommands();
    void FeedPrerollAndHandshake(const int16_t* samples, uint32_t frames);

    device::AudioInput& input_;
    void* capture_owner_{};
    mutable std::mutex buffer_mutex_;

    const std::atomic<bool>* local_commands_enabled_{};
    WakeCallback on_wake_{};
    LocalCommandCallback on_local_command_{};
    SessionActiveCallback is_session_active_{};
    FollowUpSpeechCallback on_follow_up_speech_{};
    FollowUpExpiredCallback on_follow_up_expired_{};
    void* callback_context_{};
    std::atomic<int64_t> follow_up_deadline_us_{};
    std::atomic<int64_t> follow_up_guard_until_us_{};

    TaskHandle_t feed_task_handle_{};
    TaskHandle_t detect_task_handle_{};
    std::atomic<bool> speech_running_{};
    std::atomic<bool> feed_task_exited_{true};
    std::atomic<bool> detect_task_exited_{true};
    std::atomic<uint32_t> speech_feed_generation_{};
    std::atomic<bool> speech_feed_healthy_{};
    std::atomic<bool> capture_takeover_requested_{};
    std::atomic<bool> speech_feed_paused_{};
    std::atomic<bool> speech_detect_paused_{};

    const esp_afe_sr_iface_t* afe_handle_{};
    esp_afe_sr_data_t* afe_data_{};
    srmodel_list_t* speech_models_{};
    const esp_mn_iface_t* multinet_handle_{};
    model_iface_data_t* multinet_data_{};
    uint32_t multinet_chunk_frames_{};
    uint32_t multinet_workspace_size_{};
    uint32_t speech_feed_frames_{};
    uint32_t session_vad_workspace_size_{};

    std::array<int16_t, kMultiNetChunkCapacity> multinet_workspace_{};
    std::array<int16_t, kSpeechFeedCapacity> speech_feed_workspace_{};
    std::array<int16_t, kSpeechFeedCapacity> session_vad_workspace_{};
    std::array<int16_t, kPrerollFrames> preroll_{};
    std::array<int16_t, kHandshakeCaptureFrames> handshake_capture_{};
    uint32_t preroll_write_{};
    uint32_t preroll_size_{};
    uint32_t handshake_capture_write_{};
    uint32_t handshake_capture_size_{};
    uint32_t handshake_preroll_size_{};
    bool handshake_capture_active_{};
    bool handshake_capture_overflow_{};
#if CONFIG_PM_ENABLE
    esp_pm_lock_handle_t cpu_freq_lock_{};
#endif
};

}  // namespace micropixel::host::voice

#endif
