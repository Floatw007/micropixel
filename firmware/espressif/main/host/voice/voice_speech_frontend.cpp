#include "host/voice/voice_speech_frontend.hpp"

#include <algorithm>
#include <cinttypes>

#include "esp_afe_config.h"
#include "esp_afe_sr_models.h"
#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
#include "esp_heap_caps.h"
#include "freertos/idf_additions.h"
#endif
#include "esp_log.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "esp_timer.h"
#include "host/voice/host_voice_commands.hpp"
#include "work/task_policy.hpp"

namespace micropixel::host::voice {
namespace {

constexpr char kTag[] = "micropixel_voice";
constexpr uint64_t kSpeechFeedSummaryIntervalUs = 8'000'000U;
constexpr uint32_t kSpeechFeedWarmupChunks = 8U;
constexpr float kLocalCommandThreshold = 0.90F;
constexpr int kLocalCommandWindowMs = 6000;
constexpr uint32_t kShutdownWaitTimeoutMs = 1000U;
// ESP-SR 1-mic AFE processes 512-sample (32 ms at 16 kHz) VAD frames.
// afe_create_from_config quantizes vad_min_speech_ms and vad_min_noise_ms
// to 32 ms multiples but leaves vad_delay_ms unquantized, while
// afe_fetch_with_delay accumulates vad_cache_size in 1024-byte (32 ms) steps
// without clamping to the allocated vad_cache size. Keep all VAD durations
// exact multiples of 32 ms to prevent a 512-byte PSRAM overrun past
// result->vad_cache on VAD speech transitions.
constexpr int kVadFrameMs = 32;
constexpr int kVadMinSpeechMs = 128;
constexpr int kVadMinNoiseMs = 576;
constexpr int kVadDelayMs = 416;
static_assert(kVadMinSpeechMs % kVadFrameMs == 0);
static_assert(kVadMinNoiseMs % kVadFrameMs == 0);
static_assert(kVadDelayMs % kVadFrameMs == 0);

}  // namespace

VoiceSpeechFrontend::VoiceSpeechFrontend(device::AudioInput& input, void* capture_owner)
    : input_(input), capture_owner_(capture_owner) {}

VoiceSpeechFrontend::~VoiceSpeechFrontend() { Shutdown(); }

bool VoiceSpeechFrontend::Initialize(const std::atomic<bool>& local_commands_enabled, WakeCallback on_wake,
                                     LocalCommandCallback on_local_command, SessionActiveCallback is_session_active,
                                     void* callback_context) {
    local_commands_enabled_ = &local_commands_enabled;
    on_wake_ = on_wake;
    on_local_command_ = on_local_command;
    is_session_active_ = is_session_active;
    callback_context_ = callback_context;

    speech_models_ = esp_srmodel_init("model");
    if (speech_models_ == nullptr || speech_models_->num == 0) {
        Shutdown();
        return false;
    }
    afe_config_t* config = afe_config_init("M", speech_models_, AFE_TYPE_SR, AFE_MODE_LOW_COST);
    if (config == nullptr) {
        Shutdown();
        return false;
    }
    config->aec_init = false;
    config->se_init = false;
    config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    // CPU1 is reserved for the foreground Guest. Keep the continuous AFE
    // pipeline on the Host core so wake-word inference cannot starve animation.
    config->afe_perferred_core = 0;
    config->afe_perferred_priority = task_policy::kHostPriority;
    config->vad_min_speech_ms = kVadMinSpeechMs;
    config->vad_min_noise_ms = kVadMinNoiseMs;
    config->vad_delay_ms = kVadDelayMs;
    afe_handle_ = esp_afe_handle_from_config(config);
    afe_data_ = afe_handle_ == nullptr ? nullptr : afe_handle_->create_from_config(config);
    afe_config_free(config);
    if (afe_data_ == nullptr) {
        Shutdown();
        return false;
    }
    const int feed_frames = afe_handle_->get_feed_chunksize(afe_data_);
    if (feed_frames <= 0 || static_cast<uint32_t>(feed_frames) > speech_feed_workspace_.size()) {
        Shutdown();
        return false;
    }
    speech_feed_frames_ = static_cast<uint32_t>(feed_frames);
    if (!InitializeLocalCommands()) ESP_LOGW(kTag, "MultiNet local commands are unavailable");
    if (afe_handle_->set_vadnet_threshold != nullptr) (void)afe_handle_->set_vadnet_threshold(afe_data_, 0.5F);
    if (afe_handle_->set_vad_energy_threshold != nullptr) {
        (void)afe_handle_->set_vad_energy_threshold(afe_data_, -60.0F);
    }
    ESP_LOGI(kTag, "session reuses AFE VADNet: frames=%" PRIu32 " silence=700ms", speech_feed_frames_);
#if CONFIG_PM_ENABLE
    // Continuous ESP-SR (vadnet1_medium + wn10_hiesp + mn7_cn) runs real-time inference even while the MIPI-DPI
    // display is detached. On dual-core ESP32-P4 with 200 MHz HEX PSRAM (CONFIG_SPIRAM_SPEED=200), releasing dsi_dpi
    // during display idle otherwise triggers esp_pm do_switch(PM_MODE_APB_MAX) (90 MHz < 200 MHz) ->
    // mspi_timing_change_speed_mode_cache_safe -> esp_ipc_isr_stall_other_cpu(), which deadlocks against Core 1's
    // esp_pm_impl_isr_hook -> leave_idle -> do_switch (Interrupt wdt timeout on CPU0).
    if (cpu_freq_lock_ == nullptr) {
        if (esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "micropixel_voice_sr", &cpu_freq_lock_) == ESP_OK &&
            cpu_freq_lock_ != nullptr) {
            if (esp_pm_lock_acquire(cpu_freq_lock_) == ESP_OK) {
                ESP_LOGI(kTag, "ESP-SR CPU_FREQ_MAX lock acquired");
            } else {
                ESP_LOGW(kTag, "ESP-SR CPU_FREQ_MAX lock acquire failed");
                (void)esp_pm_lock_delete(cpu_freq_lock_);
                cpu_freq_lock_ = nullptr;
            }
        } else {
            ESP_LOGW(kTag, "ESP-SR CPU_FREQ_MAX lock creation failed");
            cpu_freq_lock_ = nullptr;
        }
    }
#endif
    speech_feed_generation_.store(0U, std::memory_order_release);
    speech_feed_healthy_.store(false, std::memory_order_release);
    speech_running_.store(true, std::memory_order_release);
    feed_task_exited_.store(false, std::memory_order_release);
#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    const BaseType_t feed_created = xTaskCreatePinnedToCoreWithCaps(
        SpeechFeedTaskEntry, "voice_sr_feed", 6144, this, task_policy::kAudioPriority, &feed_task_handle_,
        task_policy::kSystemCore, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t feed_created =
        xTaskCreatePinnedToCore(SpeechFeedTaskEntry, "voice_sr_feed", 6144, this, task_policy::kAudioPriority,
                                &feed_task_handle_, task_policy::kSystemCore);
#endif
    if (feed_created != pdPASS) {
        feed_task_handle_ = nullptr;
        feed_task_exited_.store(true, std::memory_order_release);
        Shutdown();
        return false;
    }
    detect_task_exited_.store(false, std::memory_order_release);
#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    const BaseType_t detect_created = xTaskCreatePinnedToCoreWithCaps(
        SpeechDetectTaskEntry, "voice_sr_detect", 6144, this, task_policy::kDisplayPriority, &detect_task_handle_,
        task_policy::kSystemCore, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t detect_created =
        xTaskCreatePinnedToCore(SpeechDetectTaskEntry, "voice_sr_detect", 6144, this, task_policy::kDisplayPriority,
                                &detect_task_handle_, task_policy::kSystemCore);
#endif
    if (detect_created != pdPASS) {
        detect_task_handle_ = nullptr;
        detect_task_exited_.store(true, std::memory_order_release);
        Shutdown();
        return false;
    }
    ESP_LOGI(kTag, "ESP-SR ready: models=%d feed=%" PRIu32 " wake=Hi ESP local_commands=%s preroll=400ms",
             speech_models_->num, speech_feed_frames_, multinet_data_ == nullptr ? "no" : "yes");
    return true;
}

bool VoiceSpeechFrontend::InitializeLocalCommands() {
    char* model_name = esp_srmodel_filter(speech_models_, ESP_MN_PREFIX, ESP_MN_CHINESE);
    if (model_name == nullptr) return false;
    multinet_handle_ = esp_mn_handle_from_name(model_name);
    if (multinet_handle_ == nullptr) return false;
    multinet_data_ = multinet_handle_->create(model_name, kLocalCommandWindowMs);
    if (multinet_data_ == nullptr) {
        multinet_handle_ = nullptr;
        return false;
    }
    const int chunk_frames = multinet_handle_->get_samp_chunksize(multinet_data_);
    if (multinet_handle_->get_samp_rate(multinet_data_) != static_cast<int>(kSampleRate) || chunk_frames <= 0 ||
        static_cast<uint32_t>(chunk_frames) > multinet_workspace_.size() ||
        multinet_handle_->set_det_threshold(multinet_data_, kLocalCommandThreshold) != 0 ||
        esp_mn_commands_alloc(multinet_handle_, multinet_data_) != ESP_OK ||
        // Chinese MultiNet7 consumes space-separated, tone-free pinyin rather
        // than UTF-8 Han characters. Keep the user-visible phrases in the ABI
        // contract while registering their acoustic forms here.
        esp_mn_commands_add(MICROPIXEL_VOICE_LOCAL_COMMAND_SLEEP, "shui jiao ba") != ESP_OK ||
        esp_mn_commands_add(MICROPIXEL_VOICE_LOCAL_COMMAND_WAKE, "xing xing") != ESP_OK ||
        esp_mn_commands_add(MICROPIXEL_VOICE_LOCAL_COMMAND_VOLUME_UP, "da sheng yi dian") != ESP_OK ||
        esp_mn_commands_add(MICROPIXEL_VOICE_LOCAL_COMMAND_VOLUME_DOWN, "xiao sheng yi dian") != ESP_OK ||
        esp_mn_commands_add(kHostLocalCommandBrightnessUp, "liang yi dian") != ESP_OK ||
        esp_mn_commands_add(kHostLocalCommandBrightnessDown, "an yi dian") != ESP_OK ||
        esp_mn_commands_add(kHostLocalCommandGoHome, "hui zhu ye") != ESP_OK ||
        esp_mn_commands_add(kHostLocalCommandExitApp, "tui chu ying yong") != ESP_OK ||
        esp_mn_commands_update() != nullptr) {
        (void)esp_mn_commands_free();
        multinet_handle_->destroy(multinet_data_);
        multinet_data_ = nullptr;
        multinet_handle_ = nullptr;
        return false;
    }
    multinet_chunk_frames_ = static_cast<uint32_t>(chunk_frames);
    ESP_LOGI(kTag, "MultiNet ready: model=%s chunk=%" PRIu32 " threshold=%.2f commands=8", model_name,
             multinet_chunk_frames_, static_cast<double>(kLocalCommandThreshold));
    return true;
}

void VoiceSpeechFrontend::Shutdown() {
    speech_running_.store(false, std::memory_order_release);
    if (capture_owner_ != nullptr) input_.EndCapture(capture_owner_);
    for (uint32_t waited = 0U;
         (!feed_task_exited_.load(std::memory_order_acquire) || !detect_task_exited_.load(std::memory_order_acquire)) &&
         waited < kShutdownWaitTimeoutMs;
         waited += 10U) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (!feed_task_exited_.load(std::memory_order_acquire) || !detect_task_exited_.load(std::memory_order_acquire)) {
        ESP_LOGE(kTag, "ESP-SR tasks did not exit before shutdown; keeping handles to avoid UAF");
        return;
    }
#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    if (feed_task_handle_ != nullptr) {
        vTaskDeleteWithCaps(feed_task_handle_);
    }
    if (detect_task_handle_ != nullptr) {
        vTaskDeleteWithCaps(detect_task_handle_);
    }
#endif
    feed_task_handle_ = nullptr;
    detect_task_handle_ = nullptr;
    if (multinet_data_ != nullptr) {
        (void)esp_mn_commands_free();
        multinet_handle_->destroy(multinet_data_);
    }
    multinet_data_ = nullptr;
    multinet_handle_ = nullptr;
    multinet_chunk_frames_ = 0U;
    if (afe_handle_ != nullptr && afe_data_ != nullptr) afe_handle_->destroy(afe_data_);
    afe_data_ = nullptr;
    afe_handle_ = nullptr;
    if (speech_models_ != nullptr) esp_srmodel_deinit(speech_models_);
    speech_models_ = nullptr;
#if CONFIG_PM_ENABLE
    if (cpu_freq_lock_ != nullptr) {
        (void)esp_pm_lock_release(cpu_freq_lock_);
        (void)esp_pm_lock_delete(cpu_freq_lock_);
        cpu_freq_lock_ = nullptr;
    }
#endif
}

void VoiceSpeechFrontend::SetFollowUpCallbacks(FollowUpSpeechCallback on_follow_up_speech,
                                               FollowUpExpiredCallback on_follow_up_expired) {
    on_follow_up_speech_ = on_follow_up_speech;
    on_follow_up_expired_ = on_follow_up_expired;
}

void VoiceSpeechFrontend::ArmFollowUpWindow(uint32_t duration_ms, uint32_t guard_ms) {
    ResetLocalCommands();
    const int64_t now_us = esp_timer_get_time();
    follow_up_guard_until_us_.store(now_us + static_cast<int64_t>(guard_ms) * 1000LL, std::memory_order_release);
    follow_up_deadline_us_.store(now_us + static_cast<int64_t>(duration_ms) * 1000LL, std::memory_order_release);
}

bool VoiceSpeechFrontend::DisarmFollowUpWindow() {
    follow_up_guard_until_us_.store(0, std::memory_order_release);
    return follow_up_deadline_us_.exchange(0, std::memory_order_acq_rel) != 0;
}

void VoiceSpeechFrontend::ResetLocalCommands() {
    multinet_workspace_size_ = 0U;
    if (multinet_handle_ != nullptr && multinet_data_ != nullptr) multinet_handle_->clean(multinet_data_);
}

uint8_t VoiceSpeechFrontend::FeedLocalCommands(const int16_t* samples, uint32_t frames) {
    if (local_commands_enabled_ == nullptr || !local_commands_enabled_->load(std::memory_order_acquire) ||
        samples == nullptr || multinet_handle_ == nullptr || multinet_data_ == nullptr ||
        multinet_chunk_frames_ == 0U) {
        return 0U;
    }
    uint32_t offset = 0U;
    while (offset < frames) {
        const uint32_t copied = std::min(multinet_chunk_frames_ - multinet_workspace_size_, frames - offset);
        std::copy_n(samples + offset, copied, multinet_workspace_.data() + multinet_workspace_size_);
        offset += copied;
        multinet_workspace_size_ += copied;
        if (multinet_workspace_size_ != multinet_chunk_frames_) continue;
        multinet_workspace_size_ = 0U;
        const esp_mn_state_t state = multinet_handle_->detect(multinet_data_, multinet_workspace_.data());
        if (state == ESP_MN_STATE_TIMEOUT) {
            multinet_handle_->clean(multinet_data_);
            continue;
        }
        if (state != ESP_MN_STATE_DETECTED) continue;
        esp_mn_results_t* results = multinet_handle_->get_results(multinet_data_);
        if (results == nullptr || results->num <= 0 || results->prob[0] < kLocalCommandThreshold ||
            !IsValidHostLocalCommand(results->command_id[0])) {
            continue;
        }
        ESP_LOGI(kTag, "local command detected: id=%d phrase=%d probability=%.3f", results->command_id[0],
                 results->phrase_id[0], static_cast<double>(results->prob[0]));
        return static_cast<uint8_t>(results->command_id[0]);
    }
    return 0U;
}

void VoiceSpeechFrontend::SpeechFeedTaskEntry(void* context) {
    auto* self = static_cast<VoiceSpeechFrontend*>(context);
    self->RunSpeechFeed();
    self->feed_task_exited_.store(true, std::memory_order_release);
#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    // Suspend until Shutdown() reclaims the PSRAM-backed stack via vTaskDeleteWithCaps(handle).
    vTaskSuspend(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

void VoiceSpeechFrontend::SpeechDetectTaskEntry(void* context) {
    auto* self = static_cast<VoiceSpeechFrontend*>(context);
    self->RunSpeechDetect();
    self->detect_task_exited_.store(true, std::memory_order_release);
#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    // Suspend until Shutdown() reclaims the PSRAM-backed stack via vTaskDeleteWithCaps(handle).
    vTaskSuspend(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

void VoiceSpeechFrontend::FeedPrerollAndHandshake(const int16_t* samples, uint32_t frames) {
    std::lock_guard lock(buffer_mutex_);
    for (uint32_t index = 0U; index < frames; ++index) {
        const int16_t sample = samples[index];
        preroll_[preroll_write_] = sample;
        preroll_write_ = (preroll_write_ + 1U) % kPrerollFrames;
        if (handshake_capture_active_) {
            if (handshake_capture_size_ == kHandshakeCaptureFrames) {
                handshake_capture_overflow_ = true;
                if (handshake_preroll_size_ != 0U) --handshake_preroll_size_;
            } else {
                ++handshake_capture_size_;
            }
            handshake_capture_[handshake_capture_write_] = sample;
            handshake_capture_write_ = (handshake_capture_write_ + 1U) % kHandshakeCaptureFrames;
        }
    }
    preroll_size_ = std::min<uint32_t>(kPrerollFrames, preroll_size_ + frames);
}

void VoiceSpeechFrontend::RunSpeechFeed() {
    uint32_t begin_attempts = 0U;
    uint32_t begin_failures = 0U;
    uint32_t read_attempts = 0U;
    uint32_t read_failures = 0U;
    uint32_t feed_attempts = 0U;
    uint32_t feed_failures = 0U;
    uint64_t requested_frames = 0U;
    uint64_t actual_frames = 0U;
    int32_t last_begin_status = MICROPIXEL_STATUS_OK;
    int32_t last_read_status = MICROPIXEL_STATUS_OK;
    int last_feed_status = 0;
    uint64_t last_summary_us = esp_timer_get_time();
    bool logged_first_begin = false;
    bool logged_first_read_request = false;
    bool logged_first_read = false;
    bool logged_first_feed = false;
    uint32_t consecutive_feed_successes = 0U;
    auto log_summary_if_due = [&]() {
        const uint64_t now_us = esp_timer_get_time();
        if (now_us - last_summary_us < kSpeechFeedSummaryIntervalUs) return;
        last_summary_us = now_us;
        ESP_LOGI(kTag,
                 "speech feed: begin=%" PRIu32 "/%" PRIu32 " last=%" PRId32 " read=%" PRIu32 "/%" PRIu32
                 " frames=%" PRIu64 "/%" PRIu64 " last=%" PRId32 " afe=%" PRIu32 "/%" PRIu32 " last=%d",
                 begin_attempts, begin_failures, last_begin_status, read_attempts, read_failures, actual_frames,
                 requested_frames, last_read_status, feed_attempts, feed_failures, last_feed_status);
    };
    while (speech_running_.load(std::memory_order_acquire)) {
        if (capture_takeover_requested_.load(std::memory_order_acquire)) {
            consecutive_feed_successes = 0U;
            speech_feed_healthy_.store(false, std::memory_order_release);
            speech_feed_paused_.store(true, std::memory_order_release);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        speech_feed_paused_.store(false, std::memory_order_release);
        ++begin_attempts;
        last_begin_status = input_.BeginCapture(capture_owner_);
        if (!logged_first_begin) {
            ESP_LOGI(kTag, "speech capture begin: status=%" PRId32 " feed_frames=%" PRIu32, last_begin_status,
                     speech_feed_frames_);
            logged_first_begin = true;
        }
        if (last_begin_status != MICROPIXEL_STATUS_OK) {
            ++begin_failures;
            consecutive_feed_successes = 0U;
            speech_feed_healthy_.store(false, std::memory_order_release);
            log_summary_if_due();
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        bool complete = true;
        for (uint32_t offset = 0U; offset < speech_feed_frames_;) {
            const uint32_t requested =
                std::min<uint32_t>(MICROPIXEL_AUDIO_INPUT_MAX_READ_FRAMES, speech_feed_frames_ - offset);
            uint32_t frames = 0U;
            ++read_attempts;
            requested_frames += requested;
            if (!logged_first_read_request) {
                ESP_LOGI(kTag, "speech capture first read: requested=%" PRIu32, requested);
                logged_first_read_request = true;
            }
            last_read_status =
                input_.ReadCapture(capture_owner_, speech_feed_workspace_.data() + offset, requested, frames);
            actual_frames += frames;
            if (last_read_status == MICROPIXEL_STATUS_OK && frames == requested && !logged_first_read) {
                ESP_LOGI(kTag, "speech capture first read completed: frames=%" PRIu32, frames);
                logged_first_read = true;
            }
            if (last_read_status != MICROPIXEL_STATUS_OK || frames != requested) {
                ++read_failures;
                consecutive_feed_successes = 0U;
                speech_feed_healthy_.store(false, std::memory_order_release);
                complete = false;
                break;
            }
            offset += frames;
        }
        if (!complete) {
            input_.EndCapture(capture_owner_);
            log_summary_if_due();
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        FeedPrerollAndHandshake(speech_feed_workspace_.data(), speech_feed_frames_);
        ++feed_attempts;
        last_feed_status = afe_handle_->feed(afe_data_, speech_feed_workspace_.data());
        if (last_feed_status < 0) {
            ++feed_failures;
            consecutive_feed_successes = 0U;
            speech_feed_healthy_.store(false, std::memory_order_release);
            vTaskDelay(pdMS_TO_TICKS(10));
        } else {
            const uint32_t generation = speech_feed_generation_.fetch_add(1U, std::memory_order_acq_rel) + 1U;
            consecutive_feed_successes = std::min(consecutive_feed_successes + 1U, kSpeechFeedWarmupChunks);
            if (consecutive_feed_successes == kSpeechFeedWarmupChunks) {
                speech_feed_healthy_.store(true, std::memory_order_release);
            }
            if (!logged_first_feed) {
                ESP_LOGI(kTag, "speech AFE first feed completed: generation=%" PRIu32, generation);
                logged_first_feed = true;
            }
        }
        log_summary_if_due();
    }
    speech_feed_paused_.store(true, std::memory_order_release);
    speech_feed_healthy_.store(false, std::memory_order_release);
    input_.EndCapture(capture_owner_);
}

void VoiceSpeechFrontend::RunSpeechDetect() {
    uint32_t required_feed_generation = kSpeechFeedWarmupChunks;
    bool takeover_observed = false;
    uint32_t follow_up_speech_chunks = 0U;
    while (speech_running_.load(std::memory_order_acquire)) {
        // Keep draining AFE while the gateway connects so its internal ring
        // cannot fill. Only the explicit microphone takeover pauses fetch.
        if (capture_takeover_requested_.load(std::memory_order_acquire)) {
            follow_up_speech_chunks = 0U;
            if (!takeover_observed) {
                required_feed_generation =
                    speech_feed_generation_.load(std::memory_order_acquire) + kSpeechFeedWarmupChunks;
                takeover_observed = true;
            }
            speech_detect_paused_.store(true, std::memory_order_release);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        takeover_observed = false;
        speech_detect_paused_.store(false, std::memory_order_release);
        if (!speech_feed_healthy_.load(std::memory_order_acquire) ||
            speech_feed_generation_.load(std::memory_order_acquire) < required_feed_generation) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        afe_fetch_result_t* result = afe_handle_->fetch_with_delay(afe_data_, pdMS_TO_TICKS(50));
        if (!speech_running_.load(std::memory_order_acquire)) break;
        if (result == nullptr || result->ret_value != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (is_session_active_ != nullptr && is_session_active_(callback_context_)) {
            follow_up_speech_chunks = 0U;
            if (local_commands_enabled_ != nullptr && local_commands_enabled_->load(std::memory_order_acquire) &&
                result->data != nullptr && result->data_size > 0 &&
                (result->data_size % static_cast<int>(sizeof(int16_t))) == 0) {
                const uint8_t command =
                    FeedLocalCommands(result->data, static_cast<uint32_t>(result->data_size) / sizeof(int16_t));
                if (command != 0U && on_local_command_ != nullptr) on_local_command_(callback_context_, command);
            }
            continue;
        }
        const int64_t deadline = follow_up_deadline_us_.load(std::memory_order_acquire);
        if (deadline != 0) {
            const int64_t now_us = esp_timer_get_time();
            if (now_us >= deadline) {
                follow_up_speech_chunks = 0U;
                if (DisarmFollowUpWindow() && on_follow_up_expired_ != nullptr) {
                    on_follow_up_expired_(callback_context_);
                }
                continue;
            }
            if (result->wakeup_state == WAKENET_DETECTED) {
                follow_up_speech_chunks = 0U;
                (void)DisarmFollowUpWindow();
                ESP_LOGI(kTag, "wake word detected: model=%d word=%d", result->wakenet_model_index,
                         result->wake_word_index);
                if (on_wake_ != nullptr) on_wake_(callback_context_);
                continue;
            }
            if (now_us >= follow_up_guard_until_us_.load(std::memory_order_acquire)) {
                if (local_commands_enabled_ != nullptr && local_commands_enabled_->load(std::memory_order_acquire) &&
                    result->data != nullptr && result->data_size > 0 &&
                    (result->data_size % static_cast<int>(sizeof(int16_t))) == 0) {
                    const uint8_t command =
                        FeedLocalCommands(result->data, static_cast<uint32_t>(result->data_size) / sizeof(int16_t));
                    if (command != 0U) {
                        follow_up_speech_chunks = 0U;
                        (void)DisarmFollowUpWindow();
                        if (on_local_command_ != nullptr) on_local_command_(callback_context_, command);
                        continue;
                    }
                }
                if (result->vad_state == VAD_SPEECH) {
                    if (++follow_up_speech_chunks >= 3U) {
                        follow_up_speech_chunks = 0U;
                        (void)DisarmFollowUpWindow();
                        ESP_LOGI(kTag, "follow-up VAD speech detected; starting next turn");
                        if (on_follow_up_speech_ != nullptr) on_follow_up_speech_(callback_context_);
                    }
                } else {
                    follow_up_speech_chunks = 0U;
                }
            }
            continue;
        }
        follow_up_speech_chunks = 0U;
        if (result->wakeup_state == WAKENET_DETECTED) {
            ESP_LOGI(kTag, "wake word detected: model=%d word=%d", result->wakenet_model_index,
                     result->wake_word_index);
            if (on_wake_ != nullptr) on_wake_(callback_context_);
        }
    }
    speech_detect_paused_.store(true, std::memory_order_release);
}

void VoiceSpeechFrontend::ArmHandshakeCapture() {
    std::lock_guard lock(buffer_mutex_);
    handshake_capture_write_ = 0U;
    handshake_capture_size_ = preroll_size_ - (preroll_size_ % kFrameSamples);
    handshake_preroll_size_ = handshake_capture_size_;
    handshake_capture_overflow_ = false;
    const uint32_t oldest = (preroll_write_ + kPrerollFrames - preroll_size_) % kPrerollFrames;
    for (uint32_t index = 0U; index < handshake_capture_size_; ++index) {
        handshake_capture_[index] = preroll_[(oldest + index) % kPrerollFrames];
    }
    handshake_capture_write_ = handshake_capture_size_ % kHandshakeCaptureFrames;
    handshake_capture_active_ = true;
}

void VoiceSpeechFrontend::CancelHandshakeCapture() {
    std::lock_guard lock(buffer_mutex_);
    handshake_capture_active_ = false;
    handshake_capture_size_ = 0U;
    handshake_preroll_size_ = 0U;
}

VoiceSpeechFrontend::HandshakeBufferSnapshot VoiceSpeechFrontend::FinishHandshakeCapture() {
    std::lock_guard lock(buffer_mutex_);
    handshake_capture_active_ = false;
    return {.oldest = (handshake_capture_write_ + kHandshakeCaptureFrames - handshake_capture_size_) %
                      kHandshakeCaptureFrames,
            .size = handshake_capture_size_,
            .preroll = handshake_preroll_size_,
            .overflow = handshake_capture_overflow_};
}

void VoiceSpeechFrontend::CopyHandshakeSlice(uint32_t oldest, uint32_t start_offset, int16_t* destination,
                                             uint32_t count) const {
    for (uint32_t index = 0U; index < count; ++index) {
        destination[index] = handshake_capture_[(oldest + start_offset + index) % kHandshakeCaptureFrames];
    }
}

bool VoiceSpeechFrontend::TakeoverForSession(uint32_t timeout_ms, bool& vadnet_available_out) {
    vadnet_available_out = false;
    capture_takeover_requested_.store(true, std::memory_order_release);
    for (uint32_t waited = 0U; speech_running_.load(std::memory_order_acquire) &&
                               (!speech_feed_paused_.load(std::memory_order_acquire) ||
                                !speech_detect_paused_.load(std::memory_order_acquire)) &&
                               waited < timeout_ms;
         waited += 10U) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (speech_running_.load(std::memory_order_acquire) && (!speech_feed_paused_.load(std::memory_order_acquire) ||
                                                            !speech_detect_paused_.load(std::memory_order_acquire))) {
        capture_takeover_requested_.store(false, std::memory_order_release);
        return false;
    }
    vadnet_available_out = afe_handle_ != nullptr && afe_data_ != nullptr &&
                           speech_feed_paused_.load(std::memory_order_acquire) &&
                           speech_detect_paused_.load(std::memory_order_acquire);
    session_vad_workspace_size_ = 0U;
    if (vadnet_available_out) {
        (void)afe_handle_->reset_buffer(afe_data_);
        (void)afe_handle_->reset_vad(afe_data_);
    }
    return true;
}

void VoiceSpeechFrontend::ReleaseFromSession() {
    if (afe_handle_ != nullptr && afe_data_ != nullptr) (void)afe_handle_->reset_buffer(afe_data_);
    capture_takeover_requested_.store(false, std::memory_order_release);
}

void VoiceSpeechFrontend::RunSessionVadStep(const int16_t* samples, uint32_t frames, bool& vadnet_speech_inout,
                                            uint8_t& local_command_inout) {
    if (afe_handle_ == nullptr || afe_data_ == nullptr || speech_feed_frames_ == 0U) return;
    uint32_t source_offset = 0U;
    while (source_offset < frames) {
        const uint32_t copied = std::min(speech_feed_frames_ - session_vad_workspace_size_, frames - source_offset);
        std::copy_n(samples + source_offset, copied, session_vad_workspace_.data() + session_vad_workspace_size_);
        source_offset += copied;
        session_vad_workspace_size_ += copied;
        if (session_vad_workspace_size_ == speech_feed_frames_) {
            const int fed = afe_handle_->feed(afe_data_, session_vad_workspace_.data());
            afe_fetch_result_t* result =
                fed < 0 ? nullptr : afe_handle_->fetch_with_delay(afe_data_, pdMS_TO_TICKS(100));
            if (result != nullptr && result->ret_value == ESP_OK) {
                vadnet_speech_inout = result->vad_state == VAD_SPEECH;
                if (local_command_inout == 0U && result->data != nullptr && result->data_size > 0 &&
                    (result->data_size % static_cast<int>(sizeof(int16_t))) == 0) {
                    local_command_inout =
                        FeedLocalCommands(result->data, static_cast<uint32_t>(result->data_size) / sizeof(int16_t));
                }
            }
            session_vad_workspace_size_ = 0U;
        }
    }
}

}  // namespace micropixel::host::voice
