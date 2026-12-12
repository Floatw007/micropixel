#include "host/voice/voice_engine.hpp"

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdio>

#include "esp_log.h"
#include "esp_timer.h"
#include "host/voice/host_voice_commands.hpp"
#include "platform/lvgl/lvgl_wakeup.hpp"
#include "work/task_policy.hpp"

namespace micropixel::host::voice {
namespace {

constexpr char kTag[] = "micropixel_voice";
constexpr uint32_t kSilenceCommitFrames = 35U;
constexpr uint32_t kNoSpeechCaptureFrames = 300U;
constexpr uint32_t kMaximumCaptureFrames = 750U;
// Buffered capture and queued encoding can both stay runnable on the system
// core. A real blocked interval (not taskYIELD) lets display and idle run.
constexpr TickType_t kVoiceWorkPauseTicks = pdMS_TO_TICKS(2) + 1U;
constexpr int8_t kLocalVolumeStepPercent = 15;

void WakeDisplayForVoiceActivity() {
    lv_display_t* display = lv_display_get_default();
    if (display != nullptr) {
        (void)platform::lvgl::ReportDisplayActivity(display, platform::lvgl::DisplayActivityIntent::kForeground);
    }
}

}  // namespace

VoiceEngine::VoiceEngine(device::Audio& audio, device::AudioInput& input, network::Network& network)
    : audio_(audio), input_(input), network_(network), audio_pipeline_(audio), speech_frontend_(input, this) {
    if (!audio_pipeline_.valid()) {
        ESP_LOGE(kTag, "unable to create voice audio queue");
        return;
    }
    (void)profile_store_.LoadProfile();
    profile_store_.LoadPreferences();
    speech_frontend_.SetFollowUpCallbacks(OnSpeechFollowUpSpeech, OnSpeechFollowUpExpired);
    if (!speech_frontend_.Initialize(profile_store_.LocalCommandsEnabledRef(), OnSpeechWakeWord, OnSpeechLocalCommand,
                                     IsSpeechSessionActive, this)) {
        ESP_LOGW(kTag, "ESP-SR wake listener is unavailable");
    }
}

VoiceEngine::~VoiceEngine() {
    (void)CancelSessionInternal(true);
    for (uint32_t index = 0U; session_state_.IsSessionActive() && index < 100U; ++index) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    DestroyTransport();
    speech_frontend_.Shutdown();
}

int32_t VoiceEngine::Configure(std::span<const uint8_t> bytes) {
    if (bytes.size() < sizeof(VoiceProfileWireHeader)) return MICROPIXEL_STATUS_WOULD_BLOCK;
    if (!session_state_.TryReserveConfigure()) return MICROPIXEL_STATUS_WOULD_BLOCK;
    transport_.StopAndDestroy();
    transport_profile_revision_ = 0U;
    transport_host_owned_ = false;
    const int32_t status = profile_store_.Configure(bytes);
    session_state_.ReleaseConfigure();
    return status;
}

int32_t VoiceEngine::ClearProfile() {
    if (!session_state_.TryReserveConfigure()) return MICROPIXEL_STATUS_WOULD_BLOCK;
    transport_.StopAndDestroy();
    transport_profile_revision_ = 0U;
    transport_host_owned_ = false;
    const int32_t status = profile_store_.ClearProfile();
    session_state_.ReleaseConfigure();
    return status;
}

VoiceProfileStatus VoiceEngine::ProfileStatus() const { return profile_store_.ProfileStatus(); }

bool VoiceEngine::RouteOnline() const {
    network::NetworkSnapshot snapshot{};
    network_.CopySnapshot(snapshot);
    return snapshot.connected;
}

int32_t VoiceEngine::GetInfo(micropixel_voice_info_t& info) const {
    const bool configured = profile_store_.IsConfigured();
    const uint32_t revision = profile_store_.ProfileRevision();
    const bool route_online = RouteOnline();
    info = {};
    info.size = sizeof(info);
    info.configured = configured ? 1U : 0U;
    info.route_online = route_online ? 1U : 0U;
    info.sample_rate = kSampleRate;
    info.channels = 1U;
    info.frame_duration_ms = 20U;
    info.max_transcript_bytes = kTranscriptCapacity;
    info.max_response_bytes = kResponseCapacity;
    info.profile_revision = revision;
    info.capabilities =
        MICROPIXEL_VOICE_CAP_STREAMING_TEXT | MICROPIXEL_VOICE_CAP_STREAMING_AUDIO | MICROPIXEL_VOICE_CAP_TOUCH_CANCEL;
    if (speech_frontend_.HasWakeWord()) info.capabilities |= MICROPIXEL_VOICE_CAP_WAKE_WORD;
    if (speech_frontend_.HasLocalCommands()) info.capabilities |= MICROPIXEL_VOICE_CAP_LOCAL_COMMANDS;
    return MICROPIXEL_STATUS_OK;
}

int32_t VoiceEngine::StartSession() { return StartSessionInternal(IsHostVoiceCallActive()); }

int32_t VoiceEngine::StartSessionInternal(bool host_owned) {
    if (!session_state_.TryReserveSession()) {
        return MICROPIXEL_STATUS_WOULD_BLOCK;
    }
    (void)speech_frontend_.DisarmFollowUpWindow();
    const bool online = profile_store_.IsConfigured() && RouteOnline();
    if (!online && !speech_frontend_.HasLocalCommands()) {
        transport_.StopAndDestroy();
        transport_profile_revision_ = 0U;
        transport_host_owned_ = false;
        session_state_.CancelReservedOffline();
        return MICROPIXEL_STATUS_WOULD_BLOCK;
    }
    session_online_ = online;
    local_command_pending_.store(0U, std::memory_order_release);
    speech_frontend_.ResetLocalCommands();
    speech_frontend_.ArmHandshakeCapture();
    audio_pipeline_.ResetForNewSession();
    (void)session_state_.ActivateReservedSession(host_owned);
    if (xTaskCreatePinnedToCore(TaskEntry, "micropixel_voice", 8192, this, task_policy::kAudioPriority,
                                &session_task_handle_, task_policy::kSystemCore) != pdPASS) {
        session_task_handle_ = nullptr;
        speech_frontend_.CancelHandshakeCapture();
        transport_.StopAndDestroy();
        transport_profile_revision_ = 0U;
        transport_host_owned_ = false;
        session_state_.AbortSessionStart();
        return MICROPIXEL_STATUS_RESOURCE_EXHAUSTED;
    }
    return MICROPIXEL_STATUS_OK;
}

int32_t VoiceEngine::CancelSession() { return CancelSessionInternal(IsHostVoiceCallActive()); }

int32_t VoiceEngine::CancelSessionInternal(bool from_host) {
    if (!from_host && session_state_.IsHostOwnedSession()) {
        return MICROPIXEL_STATUS_OK;
    }
    const VoiceSessionIdentity identity = session_state_.MarkCancelledAndEmitIdle();
    (void)speech_frontend_.DisarmFollowUpWindow();
    (void)transport_.SendCancel(identity.session_id, identity.generation);
    audio_pipeline_.CancelPlayback();
    if (!session_state_.IsSessionActive() && session_state_.TryReserveConfigure()) {
        if (!session_state_.IsSessionActive()) {
            transport_.StopAndDestroy();
            transport_profile_revision_ = 0U;
            transport_host_owned_ = false;
        }
        session_state_.ReleaseConfigure();
    }
    return MICROPIXEL_STATUS_OK;
}

int32_t VoiceEngine::GetState(micropixel_voice_state_response_t& state) const { return session_state_.GetState(state); }

int32_t VoiceEngine::ReadText(uint8_t kind, uint32_t revision, uint32_t offset, std::span<uint8_t> destination,
                              device::VoiceTextResult& result) const {
    return session_state_.ReadText(kind, revision, offset, destination, result);
}

int32_t VoiceEngine::GetPreferences(micropixel_voice_preferences_t& preferences) const {
    preferences = profile_store_.GetPreferences();
    return MICROPIXEL_STATUS_OK;
}

int32_t VoiceEngine::SetPreferences(const micropixel_voice_set_preferences_request_t& request) {
    micropixel_voice_preferences_t updated{};
    bool changed = false;
    const int32_t status = profile_store_.UpdatePreferences(request, updated, changed);
    if (status != MICROPIXEL_STATUS_OK || !changed) return status;
    if ((request.mask & MICROPIXEL_VOICE_PREFERENCE_RESPONSE_GAIN) != 0U) {
        audio_pipeline_.UpdatePlaybackVolume(updated.response_gain_per_mille);
    }
    return MICROPIXEL_STATUS_OK;
}

int32_t VoiceEngine::GetDiagnostics(micropixel_voice_diagnostics_t& diagnostics) const {
    micropixel_audio_info_t audio_info{};
    micropixel_audio_input_info_t input_info{};
    const bool speaker_ready = audio_.GetInfo(audio_info) == MICROPIXEL_STATUS_OK;
    const bool microphone_ready = input_.GetInfo(input_info) == MICROPIXEL_STATUS_OK;
    const bool configured = profile_store_.IsConfigured();
    const bool route_online = RouteOnline();
    diagnostics = {};
    diagnostics.size = sizeof(diagnostics);
    if (configured) diagnostics.flags |= MICROPIXEL_VOICE_DIAGNOSTIC_CONFIGURED;
    if (route_online) diagnostics.flags |= MICROPIXEL_VOICE_DIAGNOSTIC_ROUTE_ONLINE;
    if (microphone_ready && speech_frontend_.HasWakeWord()) {
        diagnostics.flags |= MICROPIXEL_VOICE_DIAGNOSTIC_MICROPHONE_READY;
    }
    if (speaker_ready) diagnostics.flags |= MICROPIXEL_VOICE_DIAGNOSTIC_SPEAKER_READY;
    session_state_.FillDiagnostics(diagnostics);
    diagnostics.queue_depth = audio_pipeline_.QueueDepth();
    diagnostics.queue_high_water = audio_pipeline_.QueueHighWater();
    diagnostics.frames_sent = audio_pipeline_.FramesSent();
    diagnostics.frames_dropped = audio_pipeline_.FramesDropped();
    return MICROPIXEL_STATUS_OK;
}

int32_t VoiceEngine::RunDiagnostic(uint8_t kind) {
    if (session_state_.IsSessionActive()) return MICROPIXEL_STATUS_WOULD_BLOCK;
    if (kind == MICROPIXEL_VOICE_DIAGNOSTIC_MICROPHONE) {
        return speech_frontend_.HasWakeWord() ? MICROPIXEL_STATUS_OK : MICROPIXEL_STATUS_UNSUPPORTED;
    }
    if (kind != MICROPIXEL_VOICE_DIAGNOSTIC_SPEAKER) return MICROPIXEL_STATUS_INVALID_ARGUMENT;
    micropixel_audio_tone_t tone{};
    tone.size = sizeof(tone);
    tone.waveform = MICROPIXEL_AUDIO_WAVE_SINE;
    tone.volume_per_mille = 150U;
    tone.frequency_millihz = 523250U;
    tone.duration_ms = 180U;
    tone.attack_ms = 12U;
    tone.release_ms = 30U;
    return audio_.PlayTone(tone);
}

int32_t VoiceEngine::ClearContext() {
    if (session_state_.IsSessionActive() || !session_state_.TryReserveConfigure()) {
        return MICROPIXEL_STATUS_WOULD_BLOCK;
    }
    if (transport_.IsConnected()) {
        if (!transport_.SendText("{\"type\":\"context.clear\"}")) {
            transport_.StopAndDestroy();
            transport_profile_revision_ = 0U;
            transport_host_owned_ = false;
        }
        context_clear_pending_.store(false, std::memory_order_release);
    } else {
        context_clear_pending_.store(true, std::memory_order_release);
    }
    session_state_.ReleaseConfigure();
    return MICROPIXEL_STATUS_OK;
}

void VoiceEngine::BindUpdateSink(device::VoiceUpdateSink sink, void* context) {
    session_state_.BindUpdateSink(sink, context);
}

void VoiceEngine::UnbindUpdateSink(void* context) { session_state_.UnbindUpdateSink(context); }

void VoiceEngine::TaskEntry(void* context) {
    auto* self = static_cast<VoiceEngine*>(context);
    const bool arm_follow_up = self->RunSession();
    self->session_task_handle_ = nullptr;
    if (arm_follow_up && HostContinuousListeningEnabled()) {
        self->speech_frontend_.ArmFollowUpWindow(6000U, 350U);
        if (!self->session_state_.FinishToFollowUpOrEndReservation(true, true)) {
            (void)self->speech_frontend_.DisarmFollowUpWindow();
            if (self->session_state_.TryReserveConfigure()) {
                self->transport_.StopAndDestroy();
                self->transport_profile_revision_ = 0U;
                self->transport_host_owned_ = false;
                self->session_state_.ReleaseConfigure();
            }
        }
    } else {
        if (arm_follow_up) {
            self->transport_.StopAndDestroy();
            self->transport_profile_revision_ = 0U;
            self->transport_host_owned_ = false;
        }
        self->session_state_.EndSessionReservation();
    }
    vTaskDelete(nullptr);
}

void VoiceEngine::OnSpeechWakeWord(void* context) {
    if (context == nullptr) return;
    WakeDisplayForVoiceActivity();
    (void)static_cast<VoiceEngine*>(context)->StartSessionInternal(true);
}

void VoiceEngine::OnSpeechLocalCommand(void* context, uint8_t command_id) {
    if (context == nullptr || command_id == 0U) return;
    auto* self = static_cast<VoiceEngine*>(context);
    if (self->session_state_.IsSessionActive()) {
        uint8_t expected = 0U;
        (void)self->local_command_pending_.compare_exchange_strong(expected, command_id, std::memory_order_acq_rel);
        return;
    }
    (void)self->speech_frontend_.DisarmFollowUpWindow();
    if (self->session_state_.TryReserveIdleCleanup()) {
        self->transport_.StopAndDestroy();
        self->transport_profile_revision_ = 0U;
        self->transport_host_owned_ = false;
        self->session_state_.ReleaseConfigure();
    } else {
        self->session_state_.ClearFollowUpListeningIfInactive();
    }
    self->CompleteLocalCommand(command_id);
}

void VoiceEngine::OnSpeechFollowUpSpeech(void* context) {
    if (context == nullptr) return;
    auto* self = static_cast<VoiceEngine*>(context);
    if (!HostContinuousListeningEnabled()) {
        if (self->session_state_.TryReserveIdleCleanup()) {
            self->transport_.StopAndDestroy();
            self->transport_profile_revision_ = 0U;
            self->transport_host_owned_ = false;
            self->session_state_.ReleaseConfigure();
        } else {
            self->session_state_.ClearFollowUpListeningIfInactive();
        }
        return;
    }
    WakeDisplayForVoiceActivity();
    (void)self->StartSessionInternal(true);
}

void VoiceEngine::OnSpeechFollowUpExpired(void* context) {
    if (context == nullptr) return;
    auto* self = static_cast<VoiceEngine*>(context);
    if (self->session_state_.TryReserveIdleCleanup()) {
        self->transport_.StopAndDestroy();
        self->transport_profile_revision_ = 0U;
        self->transport_host_owned_ = false;
        self->session_state_.ReleaseConfigure();
    } else {
        self->session_state_.ClearFollowUpListeningIfInactive();
    }
}

bool VoiceEngine::IsSpeechSessionActive(void* context) {
    return context != nullptr && static_cast<VoiceEngine*>(context)->session_state_.IsSessionActive();
}

bool VoiceEngine::SendAudioPacket(void* context, const uint8_t* packet, size_t length, uint32_t sequence,
                                  uint64_t timestamp_us) {
    if (context == nullptr) return false;
    auto* self = static_cast<VoiceEngine*>(context);
    const VoiceSessionIdentity identity = self->session_state_.SnapshotIdentity();
    return self->transport_.SendAudioFrame(identity.session_id, identity.generation, sequence, timestamp_us, packet,
                                           length);
}

VoiceSessionIdentity VoiceEngine::CurrentSessionIdentity() const { return session_state_.SnapshotIdentity(); }

void VoiceEngine::OnGatewayReady() {}

void VoiceEngine::OnGatewaySessionStarted() {}

void VoiceEngine::OnGatewayTranscript(const char* text, size_t length, bool final) {
    session_state_.RecordFirstTranscript();
    session_state_.ReplaceTranscript(text, length, final);
}

void VoiceEngine::OnGatewayResponseTextDelta(const char* text, size_t length) {
    session_state_.RecordFirstResponseText();
    session_state_.AppendText(MICROPIXEL_VOICE_TEXT_RESPONSE, text, length, false);
}

void VoiceEngine::OnGatewayResponseTextFinal() {
    session_state_.AppendText(MICROPIXEL_VOICE_TEXT_RESPONSE, nullptr, 0U, true);
}

void VoiceEngine::OnGatewayResponseAudioStart() { session_state_.SetState(MICROPIXEL_VOICE_STATE_SPEAKING); }

void VoiceEngine::OnGatewayResponseAudioStop() {
    const uint32_t session_id = session_state_.SnapshotIdentity().session_id;
    const uint16_t gain = profile_store_.GetPreferences().response_gain_per_mille;
    bool playback_error = false;
    audio_pipeline_.MarkServerAudioFinished(session_id, gain, session_state_.CancelFlag(), playback_error);
    if (playback_error) session_state_.SetState(MICROPIXEL_VOICE_STATE_ERROR, MICROPIXEL_STATUS_WOULD_BLOCK);
}

void VoiceEngine::OnGatewayResponseAudioFrame(uint32_t sequence, const uint8_t* opus_payload, size_t payload_length) {
    session_state_.RecordFirstAudio();
    const uint32_t session_id = session_state_.SnapshotIdentity().session_id;
    const uint16_t gain = profile_store_.GetPreferences().response_gain_per_mille;
    bool playback_error = false;
    audio_pipeline_.DecodeAndBufferDownlink(opus_payload, payload_length, sequence, session_id, gain,
                                            session_state_.CancelFlag(), playback_error);
    if (playback_error) session_state_.SetState(MICROPIXEL_VOICE_STATE_ERROR, MICROPIXEL_STATUS_WOULD_BLOCK);
}

void VoiceEngine::OnGatewaySessionEnded() {
    bool unused_error = false;
    audio_pipeline_.MarkServerAudioFinished(session_state_.SnapshotIdentity().session_id,
                                            profile_store_.GetPreferences().response_gain_per_mille,
                                            session_state_.CancelFlag(), unused_error);
}

void VoiceEngine::OnGatewayError() {
    session_state_.SetState(MICROPIXEL_VOICE_STATE_ERROR, MICROPIXEL_STATUS_INTERNAL);
    audio_pipeline_.CancelPlayback();
}

bool VoiceEngine::WaitForTransportReady(uint32_t timeout_ms, bool wait_ready, bool wait_session_started) {
    for (uint32_t waited = 0U; !session_state_.IsCancelled() &&
                               local_command_pending_.load(std::memory_order_acquire) == 0U && waited < timeout_ms;
         waited += 10U) {
        const bool done = wait_session_started ? transport_.IsSessionStarted()
                          : wait_ready         ? transport_.IsReady()
                                               : transport_.IsConnected();
        if (done) return true;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return wait_session_started ? transport_.IsSessionStarted()
           : wait_ready         ? transport_.IsReady()
                                : transport_.IsConnected();
}

bool VoiceEngine::RunSession() {
    const int32_t output_pause_status = audio_.PauseOutputForCapture(this);
    if (output_pause_status != MICROPIXEL_STATUS_OK) {
        session_state_.FinishSession(output_pause_status);
        DestroyTransport();
        return false;
    }
    output_paused_for_capture_ = true;
    if (FinishPendingLocalCommand()) return false;
    if (session_online_) {
        const bool host_owned = session_state_.IsHostOwnedSession();
        const VoiceProfileData& active_profile = profile_store_.ActiveProfileForSession();
        network_realtime_ = network_.WifiControl().SetRealtimeMode(true).has_value();
        // Configure()/ClearProfile() cannot run while session_active_ is true,
        // so the stored profile stays immutable for the whole connection.
        const bool can_reuse = transport_.IsConnected() && transport_.IsReady() &&
                               transport_profile_revision_ == active_profile.revision &&
                               transport_host_owned_ == host_owned &&
                               !context_clear_pending_.load(std::memory_order_acquire);
        if (can_reuse) {
            transport_.ResetSessionStarted();
        } else {
            transport_.StopAndDestroy();
            transport_profile_revision_ = 0U;
            transport_host_owned_ = false;
            context_clear_pending_.store(false, std::memory_order_release);
            if (!transport_.Start(active_profile, *this)) {
                if (FinishPendingLocalCommand()) return false;
                session_state_.FinishSession(MICROPIXEL_STATUS_INTERNAL);
                DestroyTransport();
                return false;
            }
            (void)WaitForTransportReady(VoiceGatewayTransport::kConnectTimeoutMs, false, false);
            if (FinishPendingLocalCommand()) return false;
            if (!transport_.IsConnected() || session_state_.IsCancelled()) {
                session_state_.FinishSession(session_state_.IsCancelled() ? MICROPIXEL_STATUS_CANCELLED
                                                                          : MICROPIXEL_STATUS_TIMEOUT);
                DestroyTransport();
                return false;
            }
            if (!transport_.SendText(
                    "{\"type\":\"hello\",\"protocol\":2,\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1,\"frame_"
                    "duration_ms\":20}")) {
                if (FinishPendingLocalCommand()) return false;
                session_state_.FinishSession(MICROPIXEL_STATUS_INTERNAL);
                DestroyTransport();
                return false;
            }
            (void)WaitForTransportReady(5000U, true, false);
            if (FinishPendingLocalCommand()) return false;
            if (transport_.IsReady()) {
                transport_profile_revision_ = active_profile.revision;
                transport_host_owned_ = host_owned;
            }
        }
        const VoiceSessionIdentity identity = session_state_.SnapshotIdentity();
        const int start_length =
            std::snprintf(session_start_message_.data(), session_start_message_.size(),
                          "{\"type\":\"session.start\",\"session_id\":%" PRIu32 ",\"generation\":%" PRIu32 "}",
                          identity.session_id, identity.generation);
        if (!transport_.IsReady() || start_length <= 0 ||
            static_cast<size_t>(start_length) >= session_start_message_.size() ||
            !transport_.SendText(session_start_message_.data())) {
            session_state_.FinishSession(MICROPIXEL_STATUS_TIMEOUT);
            DestroyTransport();
            return false;
        }
        (void)WaitForTransportReady(10000U, false, true);
        if (FinishPendingLocalCommand()) return false;
        if (!transport_.IsSessionStarted() || session_state_.IsCancelled()) {
            session_state_.FinishSession(session_state_.IsCancelled() ? MICROPIXEL_STATUS_CANCELLED
                                                                      : MICROPIXEL_STATUS_TIMEOUT);
            DestroyTransport();
            return false;
        }
        const int32_t codec_status = audio_pipeline_.OpenCodecs();
        if (codec_status != MICROPIXEL_STATUS_OK) {
            session_state_.FinishSession(codec_status);
            DestroyTransport();
            return false;
        }
        if (!audio_pipeline_.StartSender(SendAudioPacket, this)) {
            session_state_.FinishSession(MICROPIXEL_STATUS_RESOURCE_EXHAUSTED);
            DestroyTransport();
            return false;
        }
        if (FinishPendingLocalCommand()) return false;
    }
    bool vadnet_available = false;
    if (!speech_frontend_.TakeoverForSession(1000U, vadnet_available)) {
        session_state_.FinishSession(MICROPIXEL_STATUS_TIMEOUT);
        DestroyTransport();
        return false;
    }
    const int32_t capture_status = input_.BeginCapture(this);
    if (capture_status != MICROPIXEL_STATUS_OK) {
        session_state_.FinishSession(capture_status);
        DestroyTransport();
        return false;
    }
    capture_owned_ = true;
    session_state_.SetState(MICROPIXEL_VOICE_STATE_LISTENING);
    const auto buffered = speech_frontend_.FinishHandshakeCapture();
    uint32_t sequence = 0U;
    uint32_t silent_frames = 0U;
    bool speech_seen = false;
    bool vadnet_speech = false;
    uint32_t captured_frames = 0U;
    uint32_t speech_frames = 0U;
    uint32_t vadnet_speech_frames = 0U;
    uint32_t energy_speech_frames = 0U;
    uint32_t minimum_level = 1000U;
    uint32_t maximum_level = 0U;
    uint32_t noise_level = 0U;
    uint32_t fallback_threshold = 0U;
    uint32_t capture_read_offset = 0U;
    uint32_t capture_read_size = 0U;
    uint8_t local_command = local_command_pending_.exchange(0U, std::memory_order_acq_rel);
    auto capture_complete = [&]() {
        return session_state_.IsCancelled() || local_command != 0U || captured_frames >= kMaximumCaptureFrames ||
               (!speech_seen && captured_frames >= kNoSpeechCaptureFrames) ||
               (speech_seen && silent_frames >= kSilenceCommitFrames);
    };
    uint64_t analysis_total_us = 0U;
    uint64_t analysis_max_us = 0U;
    auto submit_frame = [&](const int16_t* samples, bool analyze) {
        if (!analyze) {
            return !session_online_ || audio_pipeline_.QueueFrame(samples, sequence++, esp_timer_get_time());
        }
        const int64_t analysis_started = esp_timer_get_time();
        uint64_t energy = 0U;
        for (uint32_t index = 0U; index < kFrameSamples; ++index) {
            energy += static_cast<uint32_t>(std::abs(static_cast<int32_t>(samples[index])));
        }
        const uint32_t level = std::min<uint32_t>(1000U, energy / kFrameSamples * 1000U / 12000U);
        minimum_level = std::min(minimum_level, level);
        maximum_level = std::max(maximum_level, level);
        session_state_.SetInputLevel(static_cast<uint16_t>(level), (captured_frames % 5U) == 0U);
        ++captured_frames;
        if (!speech_seen) noise_level = noise_level == 0U ? level : (noise_level * 31U + level) / 32U;
        fallback_threshold = std::clamp<uint32_t>(std::max(noise_level + 24U, noise_level * 2U + 12U), 24U, 240U);
        const bool energy_speech = level >= fallback_threshold;
        if (energy_speech) ++energy_speech_frames;
        if (vadnet_available) speech_frontend_.RunSessionVadStep(samples, kFrameSamples, vadnet_speech, local_command);
        if (vadnet_speech) ++vadnet_speech_frames;
        const bool vad_speech = vadnet_speech || energy_speech;
        if (vad_speech) {
            speech_seen = true;
            silent_frames = 0U;
            ++speech_frames;
        } else if (speech_seen) {
            ++silent_frames;
        }
        const uint64_t analysis_us = static_cast<uint64_t>(esp_timer_get_time() - analysis_started);
        analysis_total_us += analysis_us;
        analysis_max_us = std::max(analysis_max_us, analysis_us);
        const bool queued = !session_online_ || audio_pipeline_.QueueFrame(samples, sequence++, esp_timer_get_time());
        vTaskDelay(kVoiceWorkPauseTicks);
        return queued;
    };

    uint32_t buffered_offset = 0U;
    const uint32_t buffered_full_samples = buffered.size - (buffered.size % kFrameSamples);
    while (buffered_offset < buffered_full_samples && !capture_complete()) {
        speech_frontend_.CopyHandshakeSlice(buffered.oldest, buffered_offset, capture_workspace_.data(), kFrameSamples);
        const bool analyze = buffered_offset >= buffered.preroll;
        if (!submit_frame(capture_workspace_.data(), analyze)) {
            session_state_.FinishSession(MICROPIXEL_STATUS_INTERNAL);
            DestroyTransport();
            return false;
        }
        buffered_offset += kFrameSamples;
    }

    uint32_t carried_frames = 0U;
    if (buffered_offset == buffered_full_samples && buffered_full_samples < buffered.size) {
        carried_frames = buffered.size - buffered_full_samples;
        speech_frontend_.CopyHandshakeSlice(buffered.oldest, buffered_full_samples, capture_workspace_.data(),
                                            carried_frames);
    }
    while (!capture_complete()) {
        int32_t read_status = MICROPIXEL_STATUS_OK;
        uint32_t frame_offset = carried_frames;
        carried_frames = 0U;
        while (frame_offset < kFrameSamples) {
            if (capture_read_offset == capture_read_size) {
                capture_read_size = 0U;
                read_status =
                    input_.ReadCapture(this, capture_read_workspace_.data(), kCaptureReadFrames, capture_read_size);
                capture_read_offset = 0U;
                if (read_status != MICROPIXEL_STATUS_OK || capture_read_size != kCaptureReadFrames) break;
            }
            const uint32_t copied = std::min(kFrameSamples - frame_offset, capture_read_size - capture_read_offset);
            std::copy_n(capture_read_workspace_.data() + capture_read_offset, copied,
                        capture_workspace_.data() + frame_offset);
            capture_read_offset += copied;
            frame_offset += copied;
        }
        if (frame_offset != kFrameSamples) {
            session_state_.FinishSession(
                read_status == MICROPIXEL_STATUS_OK ? static_cast<int32_t>(MICROPIXEL_STATUS_INTERNAL) : read_status);
            DestroyTransport();
            return false;
        }
        if (!submit_frame(capture_workspace_.data(), true)) {
            session_state_.FinishSession(MICROPIXEL_STATUS_INTERNAL);
            DestroyTransport();
            return false;
        }
    }
    const char* capture_reason = session_state_.IsCancelled()                                ? "cancelled"
                                 : local_command != 0U                                       ? "local_command"
                                 : !speech_seen && captured_frames >= kNoSpeechCaptureFrames ? "no_speech_timeout"
                                 : speech_seen && silent_frames >= kSilenceCommitFrames      ? "vad_silence"
                                                                                             : "maximum";
    ESP_LOGI(kTag,
             "voice capture complete: reason=%s elapsed_ms=%" PRIu32 " vad=%s speech_frames=%" PRIu32
             " (vadnet=%" PRIu32 " energy=%" PRIu32 ") silence_frames=%" PRIu32
             " level_min/max/noise/threshold=%" PRIu32 "/%" PRIu32 "/%" PRIu32 "/%" PRIu32,
             capture_reason, captured_frames * 20U, vadnet_available ? "hybrid" : "energy", speech_frames,
             vadnet_speech_frames, energy_speech_frames, silent_frames, minimum_level, maximum_level, noise_level,
             fallback_threshold);
    ESP_LOGI(kTag, "voice analysis timing: frames=%" PRIu32 " mean_us=%" PRIu64 " max_us=%" PRIu64, captured_frames,
             captured_frames == 0U ? 0U : analysis_total_us / captured_frames, analysis_max_us);
    ESP_LOGI(kTag, "voice handshake capture: buffered_ms=%" PRIu32 " preroll_ms=%" PRIu32 " overflow=%s",
             buffered.size * 1000U / kSampleRate, buffered.preroll * 1000U / kSampleRate,
             buffered.overflow ? "yes" : "no");
    if (session_state_.IsCancelled()) {
        input_.EndCapture(this);
        capture_owned_ = false;
        session_state_.FinishSession(MICROPIXEL_STATUS_CANCELLED);
        DestroyTransport();
        return false;
    }
    input_.EndCapture(this);
    capture_owned_ = false;
    audio_.ResumeOutputAfterCapture(this);
    output_paused_for_capture_ = false;
    if (local_command != 0U) {
        local_command_pending_.store(local_command, std::memory_order_release);
        (void)FinishPendingLocalCommand();
        return false;
    }
    if (!session_online_) {
        session_state_.SetState(MICROPIXEL_VOICE_STATE_OFFLINE, MICROPIXEL_STATUS_WOULD_BLOCK);
        micropixel_voice_event_payload_t payload{};
        session_state_.Emit(MICROPIXEL_VOICE_EVENT_SESSION_ENDED, MICROPIXEL_STATUS_WOULD_BLOCK, payload);
        DestroyTransport();
        return false;
    }
    if (!audio_pipeline_.FlushSender()) {
        session_state_.FinishSession(MICROPIXEL_STATUS_INTERNAL);
        DestroyTransport();
        return false;
    }
    ESP_LOGI(kTag, "voice upload drained: frames=%" PRIu32 " queue_high_water=%" PRIu32, audio_pipeline_.FramesSent(),
             static_cast<uint32_t>(audio_pipeline_.QueueHighWater()));
    session_state_.SetState(MICROPIXEL_VOICE_STATE_THINKING);
    const VoiceSessionIdentity identity = session_state_.SnapshotIdentity();
    const int commit_length =
        std::snprintf(commit_message_.data(), commit_message_.size(),
                      "{\"type\":\"input.commit\",\"session_id\":%" PRIu32 ",\"generation\":%" PRIu32 "}",
                      identity.session_id, identity.generation);
    if (commit_length <= 0 || static_cast<size_t>(commit_length) >= commit_message_.size() ||
        !transport_.SendText(commit_message_.data())) {
        session_state_.FinishSession(MICROPIXEL_STATUS_INTERNAL);
        DestroyTransport();
        return false;
    }
    for (uint32_t waited = 0U;
         !session_state_.IsCancelled() && !audio_pipeline_.IsPlaybackFinished() && waited < 60000U; waited += 20U) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    audio_pipeline_.LogPlaybackSummary();
    const bool arm_follow_up = session_state_.IsHostOwnedSession() && !session_state_.HasTurnError() &&
                               !session_state_.IsCancelled() && audio_pipeline_.IsPlaybackFinished() &&
                               session_online_ && speech_frontend_.HasWakeWord() && HostContinuousListeningEnabled();
    session_state_.FinishSession(session_state_.IsCancelled()           ? MICROPIXEL_STATUS_CANCELLED
                                 : audio_pipeline_.IsPlaybackFinished() ? MICROPIXEL_STATUS_OK
                                                                        : MICROPIXEL_STATUS_TIMEOUT);
    if (arm_follow_up) {
        ReleaseTurnResources();
    } else {
        DestroyTransport();
    }
    return arm_follow_up;
}

void VoiceEngine::CompleteLocalCommand(uint8_t command_id) {
    int32_t status = MICROPIXEL_STATUS_OK;
    uint8_t volume_percent = 0U;
    if (command_id == MICROPIXEL_VOICE_LOCAL_COMMAND_WAKE || command_id == kHostLocalCommandBrightnessUp ||
        command_id == kHostLocalCommandBrightnessDown || command_id == kHostLocalCommandGoHome ||
        command_id == kHostLocalCommandExitApp) {
        WakeDisplayForVoiceActivity();
    } else if (command_id == MICROPIXEL_VOICE_LOCAL_COMMAND_VOLUME_UP) {
        status = audio_.AdjustMasterVolumePercent(kLocalVolumeStepPercent, volume_percent);
    } else if (command_id == MICROPIXEL_VOICE_LOCAL_COMMAND_VOLUME_DOWN) {
        status = audio_.AdjustMasterVolumePercent(-kLocalVolumeStepPercent, volume_percent);
    }
    if (command_id == MICROPIXEL_VOICE_LOCAL_COMMAND_VOLUME_UP ||
        command_id == MICROPIXEL_VOICE_LOCAL_COMMAND_VOLUME_DOWN) {
        ESP_LOGI(kTag, "local volume command: id=%u volume=%u%% status=%" PRId32, static_cast<unsigned>(command_id),
                 static_cast<unsigned>(volume_percent), status);
    }
    session_state_.EmitLocalCommand(command_id, status);
}

bool VoiceEngine::FinishPendingLocalCommand() {
    const uint8_t command_id = local_command_pending_.exchange(0U, std::memory_order_acq_rel);
    if (command_id == 0U) return false;
    const VoiceSessionIdentity abandoned = session_state_.AdvanceGenerationForLocalCommand();
    if (session_online_) (void)transport_.SendCancel(abandoned.session_id, abandoned.generation);
    DestroyTransport();
    session_state_.FinishSession(MICROPIXEL_STATUS_OK);
    CompleteLocalCommand(command_id);
    return true;
}

void VoiceEngine::ReleaseTurnResources() {
    speech_frontend_.CancelHandshakeCapture();
    if (capture_owned_) {
        input_.EndCapture(this);
        capture_owned_ = false;
    }
    if (output_paused_for_capture_) {
        audio_.ResumeOutputAfterCapture(this);
        output_paused_for_capture_ = false;
    }
    audio_pipeline_.CancelPlayback();
    audio_pipeline_.StopSender();
    audio_pipeline_.CloseCodecs();
    if (network_realtime_) {
        (void)network_.WifiControl().SetRealtimeMode(false);
        network_realtime_ = false;
    }
    speech_frontend_.ReleaseFromSession();
}

void VoiceEngine::DestroyTransport() {
    ReleaseTurnResources();
    transport_.StopAndDestroy();
    transport_profile_revision_ = 0U;
    transport_host_owned_ = false;
}

}  // namespace micropixel::host::voice
