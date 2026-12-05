#ifndef MICROPIXEL_HOST_VOICE_VOICE_AUDIO_PIPELINE_HPP
#define MICROPIXEL_HOST_VOICE_VOICE_AUDIO_PIPELINE_HPP

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "device/contracts/audio.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "opus.h"

namespace micropixel::host::voice {

class VoiceAudioPipeline final {
   public:
    static constexpr uint32_t kSampleRate = 16000U;
    static constexpr uint32_t kFrameSamples = 320U;
    static constexpr uint32_t kPlaybackCapacity = 16000U;
    static constexpr uint32_t kPlaybackStartFrames = 3200U;
    static constexpr uint32_t kAudioQueueCapacity = 256U;

    using AudioPacketSendCallback = bool (*)(void* context, const uint8_t* packet, size_t length, uint32_t sequence,
                                             uint64_t timestamp_us);

    struct QueuedAudioFrame final {
        uint64_t timestamp_us{};
        uint32_t sequence{};
        uint16_t sample_count{};
        uint16_t reserved{};
        std::array<int16_t, kFrameSamples> samples{};
    };

    explicit VoiceAudioPipeline(device::Audio& audio);
    VoiceAudioPipeline(const VoiceAudioPipeline&) = delete;
    VoiceAudioPipeline& operator=(const VoiceAudioPipeline&) = delete;
    ~VoiceAudioPipeline();

    [[nodiscard]] bool valid() const { return audio_queue_ != nullptr; }  // NOLINT(readability-identifier-naming)

    void ResetForNewSession();
    [[nodiscard]] int32_t OpenCodecs();
    void CloseCodecs();

    [[nodiscard]] bool StartSender(AudioPacketSendCallback callback, void* context);
    [[nodiscard]] bool QueueFrame(const int16_t* samples, uint32_t sequence, uint64_t timestamp_us);
    [[nodiscard]] bool FlushSender();
    void StopSender();

    void DecodeAndBufferDownlink(const uint8_t* opus_payload, size_t payload_length, uint32_t sequence,
                                 uint32_t session_id, uint16_t gain, const std::atomic<bool>& cancel,
                                 bool& playback_start_error_out);
    void MarkServerAudioFinished(uint32_t session_id, uint16_t gain, const std::atomic<bool>& cancel,
                                 bool& playback_start_error_out);
    void CancelPlayback();
    void UpdatePlaybackVolume(uint16_t gain);

    [[nodiscard]] bool IsPlaybackFinished() const { return playback_finished_.load(std::memory_order_acquire); }
    [[nodiscard]] uint16_t QueueDepth() const;
    [[nodiscard]] uint16_t QueueHighWater() const;
    [[nodiscard]] uint32_t FramesSent() const {
        return audio_sender_frames_sent_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint32_t FramesDropped() const { return audio_queue_dropped_.load(std::memory_order_relaxed); }
    void LogPlaybackSummary() const;

   private:
    static void AudioSenderTaskEntry(void* context);
    void RunAudioSender();
    static device::PcmReadResult ReadPlayback(void* context, int16_t* samples, uint32_t capacity);
    device::PcmReadResult DrainPlayback(int16_t* samples, uint32_t capacity);
    void StartBufferedPlayback(uint32_t session_id, uint16_t gain, const std::atomic<bool>& cancel,
                               bool& playback_start_error_out);

    device::Audio& audio_;
    mutable std::mutex playback_mutex_;
    StaticQueue_t audio_queue_state_{};
    std::array<uint8_t, sizeof(QueuedAudioFrame) * kAudioQueueCapacity> audio_queue_storage_{};
    QueueHandle_t audio_queue_{};
    TaskHandle_t sender_task_handle_{};
    AudioPacketSendCallback packet_send_callback_{};
    void* packet_send_context_{};

    OpusEncoder* encoder_{};
    OpusDecoder* decoder_{};
    device::PcmStreamHandle playback_handle_{};
    std::array<int16_t, kPlaybackCapacity> playback_{};
    uint32_t playback_read_{};
    uint32_t playback_write_{};
    uint32_t playback_size_{};
    uint32_t playback_low_water_count_{};
    uint32_t playback_overflow_count_{};
    uint32_t playback_high_water_{};
    uint32_t playback_packets_{};
    uint32_t expected_output_sequence_{};
    bool output_sequence_valid_{};
    bool playback_started_{};

    QueuedAudioFrame enqueue_frame_workspace_{};
    QueuedAudioFrame sender_frame_workspace_{};
    QueuedAudioFrame stop_frame_workspace_{};
    std::array<int16_t, kFrameSamples> decode_workspace_{};
    std::array<uint8_t, 512U> packet_workspace_{};

    std::atomic<bool> audio_sender_running_{};
    std::atomic<bool> audio_sender_failed_{};
    std::atomic<bool> audio_sender_stop_{};
    std::atomic<bool> server_audio_finished_{};
    std::atomic<bool> playback_finished_{};
    std::atomic<bool> playback_cancelled_{};
    std::atomic<uint32_t> audio_sender_frames_sent_{};
    std::atomic<uint32_t> audio_queue_high_water_{};
    std::atomic<uint32_t> audio_queue_dropped_{};
};

}  // namespace micropixel::host::voice

#endif
