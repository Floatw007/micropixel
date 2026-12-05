#include "apps/bear/bear_voice_bridge.hpp"

namespace bear {

namespace mp = micropixel;

VoiceEventOutcome BearVoiceBridge::ApplyVoiceState(bool is_error, mp::VoiceState incoming_state, uint64_t now_us,
                                                   const Preferences& preferences, bool settings_open,
                                                   BearPetRig* rig) {
    VoiceEventOutcome outcome{};
    state_ = is_error ? mp::VoiceState::kError : incoming_state;
    active_ = state_ == mp::VoiceState::kWoken || state_ == mp::VoiceState::kListening ||
              state_ == mp::VoiceState::kThinking || state_ == mp::VoiceState::kSpeaking;
    if (!is_error && state_ != mp::VoiceState::kIdle) {
        if (rig != nullptr) rig->ClearHold();
        outcome.clear_hold = true;
    }
    if (active_ && settings_open) outcome.leave_settings = true;
    if (rig == nullptr) return outcome;
    switch (state_) {
        case mp::VoiceState::kWoken:
        case mp::VoiceState::kListening:
            outcome.cue = rig->SetMood(Mood::kListening, now_us, preferences);
            break;
        case mp::VoiceState::kThinking:
            outcome.cue = rig->SetMood(Mood::kCurious, now_us, preferences);
            break;
        case mp::VoiceState::kSpeaking:
            outcome.cue = rig->SetMood(Mood::kExcited, now_us, preferences);
            break;
        case mp::VoiceState::kOffline:
        case mp::VoiceState::kError:
            active_ = false;
            outcome.cue = rig->SetMood(Mood::kDrowsy, now_us, preferences);
            break;
        case mp::VoiceState::kIdle:
            active_ = false;
            if (!restart_pending_) outcome.cue = rig->SetMood(Mood::kIdle, now_us, preferences);
            break;
    }
    return outcome;
}

VoiceVisualState BearVoiceBridge::visual_state() const {
    return {
        .active = active_,
        .idle = state_ == mp::VoiceState::kIdle,
        .listening = state_ == mp::VoiceState::kListening,
        .speaking = state_ == mp::VoiceState::kSpeaking,
        .level_per_mille = level_per_mille_,
    };
}

#if !defined(MICROPIXEL_MODEL_TESTING)

void BearVoiceBridge::Initialize(mp::Voice voice, const Preferences& preferences) {
    const auto voice_info = voice.info();
    available_ = voice_info.has_value() && voice_info.value().streaming_text && voice_info.value().streaming_audio;
    if (voice_info.has_value()) info_ = voice_info.value();
    SyncPreferences(voice, preferences);
}

void BearVoiceBridge::SyncPreferences(mp::Voice voice, const Preferences& preferences) const {
    if (!available_) return;
    mp::VoicePreferenceUpdate update{};
    update.set_response_gain = true;
    update.set_local_commands = true;
    update.response_gain_per_mille = preferences.answer_gain_per_mille;
    update.local_commands_enabled = PreferenceEnabled(preferences, kLocalCommands);
    (void)voice.SetPreferences(update);
}

void BearVoiceBridge::RefreshSettingsSnapshot(mp::Voice voice) {
    auto voice_info = voice.info();
    if (voice_info.has_value()) info_ = voice_info.value();
    RefreshDiagnostics(voice);
}

void BearVoiceBridge::RefreshDiagnostics(mp::Voice voice) {
    auto current = voice.diagnostics();
    if (current.has_value()) diagnostics_ = current.value();
}

bool BearVoiceBridge::StartSession(mp::Voice voice) {
    if (!available_ || !voice.StartSession().has_value()) return false;
    active_ = true;
    state_ = mp::VoiceState::kWoken;
    return true;
}

void BearVoiceBridge::CancelActiveOnTouch(mp::Voice voice, uint64_t now_us) {
    const bool restart = state_ == mp::VoiceState::kSpeaking;
    (void)voice.CancelSession();
    active_ = false;
    restart_pending_ = restart;
    next_retry_us_ = now_us + 100000ULL;
}

void BearVoiceBridge::CancelSessionIfActive(mp::Voice voice) {
    if (active_) (void)voice.CancelSession();
}

void BearVoiceBridge::PollRetry(mp::Voice voice, uint64_t now_us, const Preferences& preferences, BearPetRig* rig) {
    if (!restart_pending_ || now_us < next_retry_us_) return;
    if (voice.StartSession().has_value()) {
        restart_pending_ = false;
        active_ = true;
        state_ = mp::VoiceState::kWoken;
        if (rig != nullptr) (void)rig->SetMood(Mood::kListening, now_us, preferences);
    } else {
        next_retry_us_ = now_us + 100000ULL;
    }
}

VoiceEventOutcome BearVoiceBridge::HandleVoiceEvent(const mp::VoiceEvent& event, mp::Voice voice, uint64_t now_us,
                                                    const Preferences& preferences, bool settings_open,
                                                    BearPetRig* rig) {
    VoiceEventOutcome outcome{};
    if (event.event_type() == mp::VoiceEventType::kLocalCommand) {
        active_ = false;
        state_ = mp::VoiceState::kIdle;
        level_per_mille_ = 0U;
        if (rig != nullptr) {
            rig->SetLastInteractionUs(now_us);
            switch (event.local_command()) {
                case mp::VoiceLocalCommand::kSleep:
                    outcome.cue = rig->SetMood(Mood::kSleeping, now_us, preferences);
                    break;
                case mp::VoiceLocalCommand::kWake:
                    outcome.cue = rig->SetMood(Mood::kWaking, now_us, preferences);
                    break;
                case mp::VoiceLocalCommand::kVolumeUp:
                case mp::VoiceLocalCommand::kVolumeDown:
                    outcome.cue = rig->SetMood(Mood::kExcited, now_us, preferences);
                    break;
            }
        }
        return outcome;
    }
    if (event.event_type() == mp::VoiceEventType::kInputLevel) {
        level_per_mille_ = event.input_level_per_mille();
        return outcome;
    }
    if (event.event_type() == mp::VoiceEventType::kTranscriptUpdated ||
        event.event_type() == mp::VoiceEventType::kResponseUpdated) {
        RefreshText(voice, event.text_kind(), event.revision(), event.total_length());
        outcome.invalidate_buffers = true;
        return outcome;
    }
    if (event.event_type() == mp::VoiceEventType::kSessionEnded) {
        active_ = false;
        state_ = mp::VoiceState::kIdle;
        level_per_mille_ = 0U;
        if (!restart_pending_ && rig != nullptr) outcome.cue = rig->SetMood(Mood::kIdle, now_us, preferences);
        return outcome;
    }
    if (event.event_type() != mp::VoiceEventType::kStateChanged && event.event_type() != mp::VoiceEventType::kError) {
        return outcome;
    }
    return ApplyVoiceState(event.event_type() == mp::VoiceEventType::kError, event.state(), now_us, preferences,
                           settings_open, rig);
}

void BearVoiceBridge::RefreshText(mp::Voice voice, mp::VoiceTextKind kind, uint32_t revision, uint32_t total_length) {
    char* destination = kind == mp::VoiceTextKind::kTranscript ? transcript_ : response_;
    const uint32_t capacity = kind == mp::VoiceTextKind::kTranscript ? sizeof(transcript_) : sizeof(response_);
    const uint32_t wanted = total_length < capacity - 1U ? total_length : capacity - 1U;
    uint32_t offset = 0U;
    while (offset < wanted) {
        const uint32_t chunk_capacity = (wanted - offset) < 512U ? wanted - offset : 512U;
        auto chunk = voice.ReadText(kind, revision, offset, destination + offset, chunk_capacity);
        if (!chunk.has_value() || chunk.value().length == 0U) break;
        offset += chunk.value().length;
    }
    destination[offset] = '\0';
    if (kind == mp::VoiceTextKind::kTranscript) {
        transcript_revision_ = revision;
    } else {
        response_revision_ = revision;
    }
}

#endif

}  // namespace bear
