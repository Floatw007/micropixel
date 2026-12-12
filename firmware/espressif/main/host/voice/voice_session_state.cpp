#include "host/voice/voice_session_state.hpp"

#include <algorithm>
#include <cstring>

#include "esp_timer.h"

namespace micropixel::host::voice {

bool VoiceSessionState::TryReserveConfigure() {
    std::lock_guard lock(mutex_);
    if (session_active_ || configuring_) return false;
    configuring_ = true;
    return true;
}

void VoiceSessionState::ReleaseConfigure() {
    std::lock_guard lock(mutex_);
    configuring_ = false;
}

bool VoiceSessionState::TryReserveSession() {
    std::lock_guard lock(mutex_);
    const bool allow_idle_state = follow_up_listening_ || (state_ != MICROPIXEL_VOICE_STATE_LISTENING &&
                                                           state_ != MICROPIXEL_VOICE_STATE_THINKING &&
                                                           state_ != MICROPIXEL_VOICE_STATE_SPEAKING);
    if (session_active_ || configuring_ || !allow_idle_state) {
        return false;
    }
    session_active_ = true;
    follow_up_listening_ = false;
    cancel_.store(false, std::memory_order_release);
    cancel_state_emitted_ = false;
    return true;
}

void VoiceSessionState::CancelReservedOffline() {
    {
        std::lock_guard lock(mutex_);
        session_active_ = false;
        follow_up_listening_ = false;
        host_owned_session_ = false;
        turn_error_ = false;
        session_active_atomic_.store(false, std::memory_order_release);
        cancel_.store(false, std::memory_order_release);
        cancel_state_emitted_ = false;
        state_ = MICROPIXEL_VOICE_STATE_OFFLINE;
    }
    SetState(MICROPIXEL_VOICE_STATE_OFFLINE, MICROPIXEL_STATUS_WOULD_BLOCK);
}

VoiceSessionIdentity VoiceSessionState::ActivateReservedSession(bool host_owned) {
    VoiceSessionIdentity identity{};
    bool already_cancelled = false;
    {
        std::lock_guard lock(mutex_);
        ++session_id_;
        if (session_id_ == 0U) ++session_id_;
        ++generation_;
        if (generation_ == 0U) ++generation_;
        ResetTextLocked();
        host_owned_session_ = host_owned;
        turn_error_ = false;
        identity = {.session_id = session_id_, .generation = generation_};
        already_cancelled = cancel_.load(std::memory_order_acquire);
        if (!already_cancelled) state_ = MICROPIXEL_VOICE_STATE_WOKEN;
        session_started_us_.store(static_cast<uint64_t>(esp_timer_get_time()), std::memory_order_release);
        first_transcript_ms_.store(0U, std::memory_order_release);
        first_response_text_ms_.store(0U, std::memory_order_release);
        first_audio_ms_.store(0U, std::memory_order_release);
        last_status_.store(already_cancelled ? MICROPIXEL_STATUS_CANCELLED : MICROPIXEL_STATUS_OK,
                           std::memory_order_release);
        session_active_atomic_.store(true, std::memory_order_release);
    }
    if (!already_cancelled) SetState(MICROPIXEL_VOICE_STATE_WOKEN);
    return identity;
}

void VoiceSessionState::AbortSessionStart() {
    {
        std::lock_guard lock(mutex_);
        session_active_ = false;
        host_owned_session_ = false;
        session_active_atomic_.store(false, std::memory_order_release);
    }
    SetState(MICROPIXEL_VOICE_STATE_ERROR, MICROPIXEL_STATUS_RESOURCE_EXHAUSTED);
}

void VoiceSessionState::EndSessionReservation() { (void)FinishToFollowUpOrEndReservation(false, false); }

bool VoiceSessionState::FinishToFollowUpOrEndReservation(bool arm_follow_up, bool host_owned) {
    bool armed = false;
    {
        std::lock_guard lock(mutex_);
        session_active_ = false;
        session_active_atomic_.store(false, std::memory_order_release);
        if (arm_follow_up && !cancel_.load(std::memory_order_acquire) && !configuring_) {
            cancel_state_emitted_ = false;
            follow_up_listening_ = true;
            host_owned_session_ = host_owned;
            state_ = MICROPIXEL_VOICE_STATE_LISTENING;
            armed = true;
        } else {
            host_owned_session_ = false;
        }
    }
    if (armed) {
        last_status_.store(MICROPIXEL_STATUS_OK, std::memory_order_release);
        micropixel_voice_event_payload_t payload{};
        payload.value = MICROPIXEL_VOICE_STATE_LISTENING;
        Emit(MICROPIXEL_VOICE_EVENT_STATE_CHANGED, MICROPIXEL_STATUS_OK, payload);
    }
    return armed;
}

bool VoiceSessionState::TryReserveIdleCleanup() {
    bool should_emit = false;
    {
        std::lock_guard lock(mutex_);
        if (session_active_ || configuring_ || !follow_up_listening_) {
            return false;
        }
        configuring_ = true;
        follow_up_listening_ = false;
        host_owned_session_ = false;
        state_ = MICROPIXEL_VOICE_STATE_IDLE;
        should_emit = true;
    }
    if (should_emit) {
        last_status_.store(MICROPIXEL_STATUS_OK, std::memory_order_release);
        micropixel_voice_event_payload_t payload{};
        payload.value = MICROPIXEL_VOICE_STATE_IDLE;
        Emit(MICROPIXEL_VOICE_EVENT_STATE_CHANGED, MICROPIXEL_STATUS_OK, payload);
    }
    return true;
}

bool VoiceSessionState::IsHostOwnedSession() const {
    std::lock_guard lock(mutex_);
    return host_owned_session_ && (session_active_ || follow_up_listening_);
}

bool VoiceSessionState::HasTurnError() const {
    std::lock_guard lock(mutex_);
    return turn_error_;
}

VoiceSessionIdentity VoiceSessionState::SnapshotIdentity() const {
    std::lock_guard lock(mutex_);
    return {.session_id = session_id_, .generation = generation_};
}

VoiceSessionIdentity VoiceSessionState::AdvanceGenerationForLocalCommand() {
    std::lock_guard lock(mutex_);
    const VoiceSessionIdentity abandoned{.session_id = session_id_, .generation = generation_};
    // Cancel carries the abandoned generation identity, then generation advances
    // so late gateway frames for the superseded turn are rejected.
    ++generation_;
    if (generation_ == 0U) ++generation_;
    return abandoned;
}

VoiceSessionIdentity VoiceSessionState::MarkCancelledAndEmitIdle() {
    cancel_.store(true, std::memory_order_release);
    VoiceSessionIdentity identity{};
    bool should_emit = false;
    {
        std::lock_guard lock(mutex_);
        identity = {.session_id = session_id_, .generation = generation_};
        state_ = MICROPIXEL_VOICE_STATE_IDLE;
        follow_up_listening_ = false;
        should_emit = !cancel_state_emitted_;
        cancel_state_emitted_ = true;
    }
    last_status_.store(MICROPIXEL_STATUS_CANCELLED, std::memory_order_release);
    if (should_emit) {
        micropixel_voice_event_payload_t payload{};
        payload.value = MICROPIXEL_VOICE_STATE_IDLE;
        Emit(MICROPIXEL_VOICE_EVENT_STATE_CHANGED, MICROPIXEL_STATUS_CANCELLED, payload);
    }
    return identity;
}

void VoiceSessionState::SetState(uint8_t state, int32_t status) {
    bool should_emit = true;
    {
        std::lock_guard lock(mutex_);
        if (cancel_.load(std::memory_order_acquire) && state != MICROPIXEL_VOICE_STATE_IDLE) {
            return;
        }
        if (state == MICROPIXEL_VOICE_STATE_IDLE && cancel_.load(std::memory_order_acquire)) {
            should_emit = !cancel_state_emitted_;
            cancel_state_emitted_ = true;
        }
        if (state == MICROPIXEL_VOICE_STATE_ERROR) {
            turn_error_ = true;
        }
        state_ = state;
        follow_up_listening_ = false;
    }
    last_status_.store(status, std::memory_order_release);
    if (should_emit) {
        micropixel_voice_event_payload_t payload{};
        payload.value = state;
        Emit(MICROPIXEL_VOICE_EVENT_STATE_CHANGED, status, payload);
    }
}

void VoiceSessionState::SetFollowUpListening(bool host_owned) {
    {
        std::lock_guard lock(mutex_);
        if (session_active_ || configuring_) {
            return;
        }
        cancel_.store(false, std::memory_order_release);
        cancel_state_emitted_ = false;
        follow_up_listening_ = true;
        host_owned_session_ = host_owned;
        state_ = MICROPIXEL_VOICE_STATE_LISTENING;
    }
    last_status_.store(MICROPIXEL_STATUS_OK, std::memory_order_release);
    micropixel_voice_event_payload_t payload{};
    payload.value = MICROPIXEL_VOICE_STATE_LISTENING;
    Emit(MICROPIXEL_VOICE_EVENT_STATE_CHANGED, MICROPIXEL_STATUS_OK, payload);
}

void VoiceSessionState::ClearFollowUpListeningIfInactive() {
    bool should_emit = false;
    {
        std::lock_guard lock(mutex_);
        if (session_active_ || configuring_ || !follow_up_listening_) {
            return;
        }
        follow_up_listening_ = false;
        host_owned_session_ = false;
        state_ = MICROPIXEL_VOICE_STATE_IDLE;
        should_emit = true;
    }
    if (should_emit) {
        last_status_.store(MICROPIXEL_STATUS_OK, std::memory_order_release);
        micropixel_voice_event_payload_t payload{};
        payload.value = MICROPIXEL_VOICE_STATE_IDLE;
        Emit(MICROPIXEL_VOICE_EVENT_STATE_CHANGED, MICROPIXEL_STATUS_OK, payload);
    }
}

void VoiceSessionState::FinishSession(int32_t status) {
    if (status == MICROPIXEL_STATUS_OK || status == MICROPIXEL_STATUS_CANCELLED) {
        SetState(MICROPIXEL_VOICE_STATE_IDLE, status);
    } else {
        SetState(MICROPIXEL_VOICE_STATE_ERROR, status);
    }
    micropixel_voice_event_payload_t payload{};
    Emit(MICROPIXEL_VOICE_EVENT_SESSION_ENDED, status, payload);
}

void VoiceSessionState::SetInputLevel(uint16_t level, bool emit_event) {
    {
        std::lock_guard lock(mutex_);
        input_level_ = level;
    }
    if (emit_event) {
        micropixel_voice_event_payload_t payload{};
        payload.value = level;
        Emit(MICROPIXEL_VOICE_EVENT_INPUT_LEVEL, MICROPIXEL_STATUS_OK, payload);
    }
}

void VoiceSessionState::RecordLatencyIfFirst(std::atomic<uint32_t>& metric) const {
    const uint64_t started = session_started_us_.load(std::memory_order_acquire);
    if (started == 0U) return;
    const uint64_t now = static_cast<uint64_t>(esp_timer_get_time());
    if (now <= started) return;
    const uint32_t elapsed = static_cast<uint32_t>(std::min<uint64_t>(UINT32_MAX, (now - started) / 1000U));
    if (elapsed != 0U) {
        uint32_t empty = 0U;
        (void)metric.compare_exchange_strong(empty, elapsed);
    }
}

void VoiceSessionState::RecordFirstTranscript() { RecordLatencyIfFirst(first_transcript_ms_); }

void VoiceSessionState::RecordFirstResponseText() { RecordLatencyIfFirst(first_response_text_ms_); }

void VoiceSessionState::RecordFirstAudio() { RecordLatencyIfFirst(first_audio_ms_); }

void VoiceSessionState::AppendText(uint8_t kind, const char* text, size_t length, bool final) {
    micropixel_voice_event_payload_t payload{};
    uint16_t event_id = 0U;
    {
        std::lock_guard lock(mutex_);
        char* destination = nullptr;
        uint32_t* used = nullptr;
        uint32_t capacity = 0U;
        uint32_t* revision = nullptr;
        uint8_t* flags = nullptr;
        if (kind == MICROPIXEL_VOICE_TEXT_TRANSCRIPT) {
            destination = transcript_.data();
            used = &transcript_length_;
            capacity = kTranscriptCapacity;
            revision = &transcript_revision_;
            flags = &transcript_flags_;
            event_id = MICROPIXEL_VOICE_EVENT_TRANSCRIPT_UPDATED;
        } else {
            destination = response_.data();
            used = &response_length_;
            capacity = kResponseCapacity;
            revision = &response_revision_;
            flags = &response_flags_;
            event_id = MICROPIXEL_VOICE_EVENT_RESPONSE_UPDATED;
        }
        const size_t copied = std::min<size_t>(length, capacity - *used);
        if (copied != 0U && text != nullptr) std::memcpy(destination + *used, text, copied);
        *used += copied;
        destination[*used] = '\0';
        if (copied != length) *flags |= MICROPIXEL_VOICE_TEXT_TRUNCATED;
        if (final) *flags |= MICROPIXEL_VOICE_TEXT_FINAL;
        ++*revision;
        payload.kind = kind;
        payload.flags = *flags;
        payload.revision = *revision;
        payload.total_length = *used;
    }
    Emit(event_id, MICROPIXEL_STATUS_OK, payload);
}

void VoiceSessionState::ReplaceTranscript(const char* text, size_t length, bool final) {
    micropixel_voice_event_payload_t payload{};
    {
        std::lock_guard lock(mutex_);
        const size_t copied = std::min<size_t>(length, kTranscriptCapacity);
        transcript_.fill('\0');
        if (copied != 0U && text != nullptr) std::memcpy(transcript_.data(), text, copied);
        transcript_length_ = copied;
        transcript_flags_ =
            copied != length ? static_cast<uint8_t>(MICROPIXEL_VOICE_TEXT_TRUNCATED) : static_cast<uint8_t>(0U);
        if (final) transcript_flags_ |= MICROPIXEL_VOICE_TEXT_FINAL;
        ++transcript_revision_;
        payload.kind = MICROPIXEL_VOICE_TEXT_TRANSCRIPT;
        payload.flags = transcript_flags_;
        payload.revision = transcript_revision_;
        payload.total_length = transcript_length_;
    }
    Emit(MICROPIXEL_VOICE_EVENT_TRANSCRIPT_UPDATED, MICROPIXEL_STATUS_OK, payload);
}

void VoiceSessionState::ResetTextLocked() {
    transcript_.fill('\0');
    response_.fill('\0');
    transcript_length_ = 0U;
    response_length_ = 0U;
    transcript_flags_ = 0U;
    response_flags_ = 0U;
    ++transcript_revision_;
    ++response_revision_;
}

int32_t VoiceSessionState::ReadText(uint8_t kind, uint32_t revision, uint32_t offset, std::span<uint8_t> destination,
                                    device::VoiceTextResult& result) const {
    std::lock_guard lock(mutex_);
    if (host_owned_session_) return MICROPIXEL_STATUS_STALE_STATE;
    const char* source = nullptr;
    uint32_t length = 0U;
    uint32_t current_revision = 0U;
    uint8_t flags = 0U;
    if (kind == MICROPIXEL_VOICE_TEXT_TRANSCRIPT) {
        source = transcript_.data();
        length = transcript_length_;
        current_revision = transcript_revision_;
        flags = transcript_flags_;
    } else if (kind == MICROPIXEL_VOICE_TEXT_RESPONSE) {
        source = response_.data();
        length = response_length_;
        current_revision = response_revision_;
        flags = response_flags_;
    } else {
        return MICROPIXEL_STATUS_INVALID_ARGUMENT;
    }
    if (revision != current_revision) return MICROPIXEL_STATUS_STALE_STATE;
    if (offset > length) return MICROPIXEL_STATUS_INVALID_ARGUMENT;
    const uint32_t copied = std::min<uint32_t>(destination.size(), length - offset);
    if (copied != 0U) std::memcpy(destination.data(), source + offset, copied);
    result = {.revision = current_revision,
              .total_length = length,
              .chunk_length = static_cast<uint16_t>(copied),
              .flags = flags};
    return MICROPIXEL_STATUS_OK;
}

int32_t VoiceSessionState::GetState(micropixel_voice_state_response_t& state) const {
    std::lock_guard lock(mutex_);
    state = {};
    state.size = sizeof(state);
    state.state = state_;
    state.session_id = follow_up_listening_ ? 0U : session_id_;
    state.input_level_per_mille = input_level_;
    state.transcript_revision = transcript_revision_;
    state.response_revision = response_revision_;
    return MICROPIXEL_STATUS_OK;
}

void VoiceSessionState::FillDiagnostics(micropixel_voice_diagnostics_t& diagnostics) const {
    std::lock_guard lock(mutex_);
    if (session_active_atomic_.load(std::memory_order_acquire)) {
        diagnostics.flags |= MICROPIXEL_VOICE_DIAGNOSTIC_SESSION_ACTIVE;
    }
    diagnostics.input_level_per_mille = input_level_;
    diagnostics.first_transcript_ms = first_transcript_ms_.load(std::memory_order_relaxed);
    diagnostics.first_response_text_ms = first_response_text_ms_.load(std::memory_order_relaxed);
    diagnostics.first_audio_ms = first_audio_ms_.load(std::memory_order_relaxed);
    diagnostics.last_status = last_status_.load(std::memory_order_relaxed);
}

void VoiceSessionState::BindUpdateSink(device::VoiceUpdateSink sink, void* context) {
    std::lock_guard lock(mutex_);
    for (SinkSlot& slot : sinks_) {
        if (slot.context == context) {
            slot.sink = sink;
            return;
        }
    }
    for (SinkSlot& slot : sinks_) {
        if (slot.sink == nullptr && slot.context == nullptr) {
            slot.sink = sink;
            slot.context = context;
            return;
        }
    }
    sinks_.back() = {.sink = sink, .context = context};
}

void VoiceSessionState::UnbindUpdateSink(void* context) {
    std::unique_lock lock(mutex_);
    for (SinkSlot& slot : sinks_) {
        if (slot.context == context) {
            slot = {};
        }
    }
    emit_cv_.wait(lock, [this]() { return emit_inflight_ == 0U; });
}

void VoiceSessionState::Emit(uint16_t event_id, int32_t status, const micropixel_voice_event_payload_t& payload) const {
    std::array<SinkSlot, 2U> snapshot{};
    bool host_only = false;
    {
        std::lock_guard lock(mutex_);
        snapshot = sinks_;
        host_only = host_owned_session_ && event_id != MICROPIXEL_VOICE_EVENT_LOCAL_COMMAND;
        ++emit_inflight_;
    }
    const device::VoiceUpdate update{.event_id = event_id,
                                     .status = status,
                                     .payload = payload,
                                     .timestamp_us = static_cast<uint64_t>(esp_timer_get_time())};
    if (snapshot[0].sink != nullptr) {
        snapshot[0].sink(snapshot[0].context, update);
    }
    if (!host_only && snapshot[1].sink != nullptr) {
        snapshot[1].sink(snapshot[1].context, update);
    }
    {
        std::lock_guard lock(mutex_);
        if (--emit_inflight_ == 0U) {
            emit_cv_.notify_all();
        }
    }
}

void VoiceSessionState::EmitLocalCommand(uint8_t command_id, int32_t status) const {
    micropixel_voice_event_payload_t payload{};
    {
        std::lock_guard lock(mutex_);
        payload.revision = generation_;
    }
    payload.value = command_id;
    Emit(MICROPIXEL_VOICE_EVENT_LOCAL_COMMAND, status, payload);
}

}  // namespace micropixel::host::voice
