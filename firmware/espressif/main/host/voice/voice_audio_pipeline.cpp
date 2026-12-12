#include "host/voice/voice_audio_pipeline.hpp"

#include <algorithm>
#include <cinttypes>
#include <climits>

#include "esp_log.h"
#include "esp_timer.h"
#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
#include "esp_heap_caps.h"
#include "freertos/idf_additions.h"
#endif
#include "work/task_policy.hpp"

namespace micropixel::host::voice {
namespace {

constexpr char kTag[] = "micropixel_voice";
constexpr uint32_t kAudioQueueWaitMs = 40U;
constexpr uint32_t kAudioFlushTimeoutMs = 30000U;
constexpr uint32_t kAudioSenderStackBytes = 6144U;
constexpr int kEncoderComplexity = 3;
// Buffered capture and queued encoding can both stay runnable on the system
// core. A real blocked interval (not taskYIELD) lets display and idle run.
constexpr TickType_t kVoiceWorkPauseTicks = pdMS_TO_TICKS(2) + 1U;

}  // namespace

VoiceAudioPipeline::VoiceAudioPipeline(device::Audio& audio) : audio_(audio) {
    audio_queue_ = xQueueCreateStatic(kAudioQueueCapacity, sizeof(QueuedAudioFrame), audio_queue_storage_.data(),
                                      &audio_queue_state_);
    if (audio_queue_ == nullptr) {
        ESP_LOGE(kTag, "unable to create voice audio queue");
    }
}

VoiceAudioPipeline::~VoiceAudioPipeline() {
    StopSender();
    CloseCodecs();
    if (audio_queue_ != nullptr) vQueueDelete(audio_queue_);
}

void VoiceAudioPipeline::ResetForNewSession() {
    {
        std::lock_guard lock(playback_mutex_);
        playback_handle_ = 0U;
        playback_read_ = 0U;
        playback_write_ = 0U;
        playback_size_ = 0U;
        playback_low_water_count_ = 0U;
        playback_overflow_count_ = 0U;
        playback_high_water_ = 0U;
        playback_packets_ = 0U;
        expected_output_sequence_ = 0U;
        output_sequence_valid_ = false;
        playback_started_ = false;
    }
    server_audio_finished_.store(false, std::memory_order_release);
    playback_finished_.store(false, std::memory_order_release);
    playback_cancelled_.store(false, std::memory_order_release);
    audio_queue_dropped_.store(0U, std::memory_order_release);
    audio_sender_frames_sent_.store(0U, std::memory_order_release);
    audio_queue_high_water_.store(0U, std::memory_order_release);
}

int32_t VoiceAudioPipeline::OpenCodecs() {
    int opus_error = OPUS_OK;
    OpusEncoder* encoder = opus_encoder_create(kSampleRate, 1, OPUS_APPLICATION_VOIP, &opus_error);
    OpusDecoder* decoder = opus_decoder_create(kSampleRate, 1, &opus_error);
    {
        std::lock_guard lock(playback_mutex_);
        encoder_ = encoder;
        decoder_ = decoder;
    }
    if (encoder == nullptr || decoder == nullptr || opus_error != OPUS_OK) {
        return MICROPIXEL_STATUS_RESOURCE_EXHAUSTED;
    }
    if (opus_encoder_ctl(encoder, OPUS_SET_BITRATE(24000)) != OPUS_OK ||
        opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(kEncoderComplexity)) != OPUS_OK) {
        return MICROPIXEL_STATUS_INTERNAL;
    }
    return MICROPIXEL_STATUS_OK;
}

void VoiceAudioPipeline::CloseCodecs() {
    OpusEncoder* encoder = nullptr;
    OpusDecoder* decoder = nullptr;
    {
        std::lock_guard lock(playback_mutex_);
        encoder = encoder_;
        encoder_ = nullptr;
        decoder = decoder_;
        decoder_ = nullptr;
    }
    if (encoder != nullptr) opus_encoder_destroy(encoder);
    if (decoder != nullptr) opus_decoder_destroy(decoder);
}

void VoiceAudioPipeline::AudioSenderTaskEntry(void* context) {
    auto* self = static_cast<VoiceAudioPipeline*>(context);
    self->RunAudioSender();
#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    // Suspend until StopSender() reclaims the PSRAM-backed stack via
    // vTaskDeleteWithCaps(handle) so we never allocate a self-delete helper task.
    vTaskSuspend(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

bool VoiceAudioPipeline::StartSender(AudioPacketSendCallback callback, void* context) {
    if (audio_queue_ == nullptr || callback == nullptr || audio_sender_running_.load(std::memory_order_acquire)) {
        return false;
    }
    StopSender();
    (void)xQueueReset(audio_queue_);
    packet_send_callback_ = callback;
    packet_send_context_ = context;
    audio_sender_failed_.store(false, std::memory_order_release);
    audio_sender_stop_.store(false, std::memory_order_release);
    audio_sender_frames_sent_.store(0U, std::memory_order_release);
    audio_queue_high_water_.store(0U, std::memory_order_release);
    audio_sender_running_.store(true, std::memory_order_release);
#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        AudioSenderTaskEntry, "voice_ws_send", kAudioSenderStackBytes, this, task_policy::kHostPriority,
        &sender_task_handle_, task_policy::kSystemCore, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created = xTaskCreatePinnedToCore(AudioSenderTaskEntry, "voice_ws_send", kAudioSenderStackBytes,
                                                       this, task_policy::kHostPriority, &sender_task_handle_,
                                                       task_policy::kSystemCore);
#endif
    if (created != pdPASS) {
        sender_task_handle_ = nullptr;
        audio_sender_running_.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

bool VoiceAudioPipeline::QueueFrame(const int16_t* samples, uint32_t sequence, uint64_t timestamp_us) {
    if (samples == nullptr || audio_queue_ == nullptr || !audio_sender_running_.load(std::memory_order_acquire) ||
        audio_sender_failed_.load(std::memory_order_acquire) || audio_sender_stop_.load(std::memory_order_acquire)) {
        return false;
    }
    enqueue_frame_workspace_.timestamp_us = timestamp_us;
    enqueue_frame_workspace_.sequence = sequence;
    enqueue_frame_workspace_.sample_count = kFrameSamples;
    enqueue_frame_workspace_.reserved = 0U;
    std::copy_n(samples, kFrameSamples, enqueue_frame_workspace_.samples.data());
    if (xQueueSend(audio_queue_, &enqueue_frame_workspace_, pdMS_TO_TICKS(kAudioQueueWaitMs)) != pdTRUE) {
        audio_queue_dropped_.fetch_add(1U, std::memory_order_relaxed);
        return false;
    }
    const uint32_t depth = static_cast<uint32_t>(uxQueueMessagesWaiting(audio_queue_));
    uint32_t high_water = audio_queue_high_water_.load(std::memory_order_relaxed);
    while (depth > high_water && !audio_queue_high_water_.compare_exchange_weak(
                                     high_water, depth, std::memory_order_relaxed, std::memory_order_relaxed)) {
    }
    return true;
}

void VoiceAudioPipeline::RunAudioSender() {
    uint64_t encode_total_us = 0U;
    uint64_t encode_max_us = 0U;
    uint32_t encoded_frames = 0U;
    while (!audio_sender_stop_.load(std::memory_order_acquire)) {
        if (xQueueReceive(audio_queue_, &sender_frame_workspace_, portMAX_DELAY) != pdTRUE) continue;
        if (sender_frame_workspace_.sample_count == 0U) break;
        const int64_t encode_started = esp_timer_get_time();
        const int encoded =
            opus_encode(encoder_, sender_frame_workspace_.samples.data(), sender_frame_workspace_.sample_count,
                        packet_workspace_.data(), packet_workspace_.size());
        const uint64_t encode_us = static_cast<uint64_t>(esp_timer_get_time() - encode_started);
        encode_total_us += encode_us;
        encode_max_us = std::max(encode_max_us, encode_us);
        ++encoded_frames;
        if (encoded <= 0 || packet_send_callback_ == nullptr ||
            !packet_send_callback_(packet_send_context_, packet_workspace_.data(), static_cast<size_t>(encoded),
                                   sender_frame_workspace_.sequence, sender_frame_workspace_.timestamp_us)) {
            audio_sender_failed_.store(true, std::memory_order_release);
            break;
        }
        audio_sender_frames_sent_.fetch_add(1U, std::memory_order_relaxed);
        vTaskDelay(kVoiceWorkPauseTicks);
    }
    ESP_LOGI(kTag, "voice encode timing: frames=%" PRIu32 " mean_us=%" PRIu64 " max_us=%" PRIu64, encoded_frames,
             encoded_frames == 0U ? 0U : encode_total_us / encoded_frames, encode_max_us);
    audio_sender_running_.store(false, std::memory_order_release);
}

bool VoiceAudioPipeline::FlushSender() {
    if (audio_queue_ == nullptr) return false;
    stop_frame_workspace_.sample_count = 0U;
    bool queued = false;
    for (uint32_t waited = 0U; waited < kAudioFlushTimeoutMs; waited += 10U) {
        if (!audio_sender_running_.load(std::memory_order_acquire)) {
            return !audio_sender_failed_.load(std::memory_order_acquire);
        }
        if (xQueueSend(audio_queue_, &stop_frame_workspace_, 0U) == pdTRUE) {
            queued = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10U));
    }
    if (!queued) return false;
    for (uint32_t waited = 0U; audio_sender_running_.load(std::memory_order_acquire) && waited < kAudioFlushTimeoutMs;
         waited += 10U) {
        vTaskDelay(pdMS_TO_TICKS(10U));
    }
    return !audio_sender_running_.load(std::memory_order_acquire) &&
           !audio_sender_failed_.load(std::memory_order_acquire);
}

void VoiceAudioPipeline::StopSender() {
    if (audio_queue_ != nullptr && audio_sender_running_.load(std::memory_order_acquire)) {
        audio_sender_stop_.store(true, std::memory_order_release);
        (void)xQueueReset(audio_queue_);
        stop_frame_workspace_.sample_count = 0U;
        (void)xQueueSend(audio_queue_, &stop_frame_workspace_, portMAX_DELAY);
        while (audio_sender_running_.load(std::memory_order_acquire)) vTaskDelay(pdMS_TO_TICKS(10U));
    }
#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    if (sender_task_handle_ != nullptr) {
        vTaskDeleteWithCaps(sender_task_handle_);
    }
#endif
    sender_task_handle_ = nullptr;
}

void VoiceAudioPipeline::DecodeAndBufferDownlink(const uint8_t* opus_payload, size_t payload_length, uint32_t sequence,
                                                 uint32_t session_id, uint16_t gain, const std::atomic<bool>& cancel,
                                                 bool& playback_start_error_out) {
    playback_start_error_out = false;
    if (cancel.load(std::memory_order_acquire) || playback_cancelled_.load(std::memory_order_acquire) ||
        opus_payload == nullptr || payload_length == 0U) {
        return;
    }
    OpusDecoder* decoder = nullptr;
    bool sequence_valid = false;
    uint32_t expected_sequence = 0U;
    {
        std::lock_guard lock(playback_mutex_);
        decoder = decoder_;
        sequence_valid = output_sequence_valid_;
        expected_sequence = expected_output_sequence_;
    }
    if (decoder == nullptr) return;
    int decoded_frames = 0;
    if (sequence_valid && sequence != expected_sequence) {
        decoded_frames = opus_decode(decoder, nullptr, 0, decode_workspace_.data(), kFrameSamples, 0);
    }
    if (decoded_frames <= 0) {
        decoded_frames = opus_decode(decoder, opus_payload, static_cast<int>(payload_length), decode_workspace_.data(),
                                     kFrameSamples, 0);
    }
    if (decoded_frames <= 0 || static_cast<uint32_t>(decoded_frames) > decode_workspace_.size()) return;
    bool should_start = false;
    {
        std::lock_guard lock(playback_mutex_);
        if (cancel.load(std::memory_order_acquire) || playback_cancelled_.load(std::memory_order_acquire)) return;
        expected_output_sequence_ = sequence + 1U;
        output_sequence_valid_ = true;
        const uint32_t frames = static_cast<uint32_t>(decoded_frames);
        if (playback_size_ + frames > kPlaybackCapacity) {
            playback_read_ = (playback_read_ + frames) % kPlaybackCapacity;
            playback_size_ -= frames;
            ++playback_overflow_count_;
        }
        for (uint32_t index = 0U; index < frames; ++index) {
            playback_[playback_write_] = decode_workspace_[index];
            playback_write_ = (playback_write_ + 1U) % kPlaybackCapacity;
        }
        playback_size_ += frames;
        ++playback_packets_;
        playback_high_water_ = std::max(playback_high_water_, playback_size_);
        should_start = !playback_started_ && playback_size_ >= kPlaybackStartFrames;
    }
    if (should_start) StartBufferedPlayback(session_id, gain, cancel, playback_start_error_out);
}

void VoiceAudioPipeline::MarkServerAudioFinished(uint32_t session_id, uint16_t gain, const std::atomic<bool>& cancel,
                                                 bool& playback_start_error_out) {
    playback_start_error_out = false;
    server_audio_finished_.store(true, std::memory_order_release);
    bool empty = false;
    {
        std::lock_guard lock(playback_mutex_);
        empty = playback_size_ == 0U;
    }
    if (empty) {
        playback_finished_.store(true, std::memory_order_release);
    } else {
        StartBufferedPlayback(session_id, gain, cancel, playback_start_error_out);
    }
}

void VoiceAudioPipeline::StartBufferedPlayback(uint32_t session_id, uint16_t gain, const std::atomic<bool>& cancel,
                                               bool& playback_start_error_out) {
    playback_start_error_out = false;
    {
        std::lock_guard lock(playback_mutex_);
        if (cancel.load(std::memory_order_acquire) || playback_cancelled_.load(std::memory_order_acquire) ||
            playback_size_ == 0U || playback_handle_ != 0U) {
            return;
        }
        playback_started_ = true;
    }
    device::PcmStreamHandle handle = 0U;
    if (audio_.StartPcm({.read = ReadPlayback, .context = this}, session_id, gain, handle) == MICROPIXEL_STATUS_OK) {
        bool stop_orphaned_handle = false;
        {
            std::lock_guard lock(playback_mutex_);
            if (cancel.load(std::memory_order_acquire) || playback_cancelled_.load(std::memory_order_acquire) ||
                playback_finished_.load(std::memory_order_acquire)) {
                stop_orphaned_handle = handle != 0U;
            } else {
                playback_handle_ = handle;
            }
        }
        if (stop_orphaned_handle) (void)audio_.StopPcm(handle);
        return;
    }
    server_audio_finished_.store(true, std::memory_order_release);
    playback_finished_.store(true, std::memory_order_release);
    if (!cancel.load(std::memory_order_acquire) && !playback_cancelled_.load(std::memory_order_acquire)) {
        playback_start_error_out = true;
    }
}

void VoiceAudioPipeline::CancelPlayback() {
    playback_cancelled_.store(true, std::memory_order_release);
    server_audio_finished_.store(true, std::memory_order_release);
    playback_finished_.store(true, std::memory_order_release);
    device::PcmStreamHandle handle = 0U;
    {
        std::lock_guard lock(playback_mutex_);
        handle = playback_handle_;
        playback_handle_ = 0U;
    }
    if (handle != 0U) (void)audio_.StopPcm(handle);
}

void VoiceAudioPipeline::UpdatePlaybackVolume(uint16_t gain) {
    device::PcmStreamHandle handle = 0U;
    {
        std::lock_guard lock(playback_mutex_);
        handle = playback_handle_;
    }
    if (handle != 0U) (void)audio_.SetPcmVolume(handle, gain);
}

device::PcmReadResult VoiceAudioPipeline::ReadPlayback(void* context, int16_t* samples, uint32_t capacity) {
    return static_cast<VoiceAudioPipeline*>(context)->DrainPlayback(samples, capacity);
}

device::PcmReadResult VoiceAudioPipeline::DrainPlayback(int16_t* samples, uint32_t capacity) {
    std::lock_guard lock(playback_mutex_);
    const uint32_t count = std::min(capacity, playback_size_);
    for (uint32_t index = 0U; index < count; ++index) {
        samples[index] = playback_[playback_read_];
        playback_read_ = (playback_read_ + 1U) % kPlaybackCapacity;
    }
    playback_size_ -= count;
    if (count < capacity && !server_audio_finished_.load(std::memory_order_acquire)) {
        ++playback_low_water_count_;
    }
    const bool finished = server_audio_finished_.load(std::memory_order_acquire) && playback_size_ == 0U;
    if (finished) {
        playback_handle_ = 0U;
        playback_finished_.store(true, std::memory_order_release);
    }
    return {.frames = count, .finished = finished};
}

uint16_t VoiceAudioPipeline::QueueDepth() const {
    return audio_queue_ == nullptr ? 0U : static_cast<uint16_t>(uxQueueMessagesWaiting(audio_queue_));
}

uint16_t VoiceAudioPipeline::QueueHighWater() const {
    return static_cast<uint16_t>(
        std::min<uint32_t>(UINT16_MAX, audio_queue_high_water_.load(std::memory_order_relaxed)));
}

void VoiceAudioPipeline::LogPlaybackSummary() const {
    std::lock_guard lock(playback_mutex_);
    if (playback_packets_ == 0U) return;
    ESP_LOGI(kTag,
             "voice playback: packets=%" PRIu32 " low_water=%" PRIu32 " overflow=%" PRIu32 " high_water_ms=%" PRIu32,
             playback_packets_, playback_low_water_count_, playback_overflow_count_,
             playback_high_water_ * 1000U / kSampleRate);
}

}  // namespace micropixel::host::voice
