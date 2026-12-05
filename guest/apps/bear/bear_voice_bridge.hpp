#ifndef MICROPIXEL_BEAR_VOICE_BRIDGE_HPP
#define MICROPIXEL_BEAR_VOICE_BRIDGE_HPP

#include <stdint.h>

#include "apps/bear/bear_pet_rig.hpp"
#include "apps/bear/bear_preferences.hpp"
#include "sdk/voice.hpp"

#if !defined(MICROPIXEL_MODEL_TESTING)
#include "sdk/event.hpp"
#endif

namespace bear {

struct VoiceEventOutcome final {
    bool clear_hold{};
    bool leave_settings{};
    bool invalidate_buffers{};
    SoundCue cue{SoundCue::kNone};
};

class BearVoiceBridge final {
   public:
    // Pure state-transition rule exposed for both runtime HandleVoiceEvent and Host model tests.
    [[nodiscard]] VoiceEventOutcome ApplyVoiceState(bool is_error, micropixel::VoiceState incoming_state,
                                                    uint64_t now_us, const Preferences& preferences, bool settings_open,
                                                    BearPetRig* rig);

#if !defined(MICROPIXEL_MODEL_TESTING)
    void Initialize(micropixel::Voice voice, const Preferences& preferences);
    void SyncPreferences(micropixel::Voice voice, const Preferences& preferences) const;
    void RefreshSettingsSnapshot(micropixel::Voice voice);
    void RefreshDiagnostics(micropixel::Voice voice);

    [[nodiscard]] bool StartSession(micropixel::Voice voice);
    void CancelActiveOnTouch(micropixel::Voice voice, uint64_t now_us);
    void CancelSessionIfActive(micropixel::Voice voice);
    void PollRetry(micropixel::Voice voice, uint64_t now_us, const Preferences& preferences, BearPetRig* rig);

    [[nodiscard]] VoiceEventOutcome HandleVoiceEvent(const micropixel::VoiceEvent& event, micropixel::Voice voice,
                                                     uint64_t now_us, const Preferences& preferences,
                                                     bool settings_open, BearPetRig* rig);
#endif

    [[nodiscard]] bool available() const { return available_; }
    [[nodiscard]] bool active() const { return active_; }
    [[nodiscard]] micropixel::VoiceState state() const { return state_; }
    [[nodiscard]] const micropixel::VoiceInfo& info() const { return info_; }
    [[nodiscard]] const micropixel::VoiceDiagnostics& diagnostics() const { return diagnostics_; }
    [[nodiscard]] VoiceVisualState visual_state() const;

   private:
#if !defined(MICROPIXEL_MODEL_TESTING)
    void RefreshText(micropixel::Voice voice, micropixel::VoiceTextKind kind, uint32_t revision, uint32_t total_length);
#endif

    micropixel::VoiceInfo info_{};
    micropixel::VoiceDiagnostics diagnostics_{};
    micropixel::VoiceState state_{micropixel::VoiceState::kIdle};
    [[maybe_unused]] uint64_t next_retry_us_{};
    [[maybe_unused]] uint32_t transcript_revision_{};
    [[maybe_unused]] uint32_t response_revision_{};
    uint16_t level_per_mille_{};
    bool available_{};
    bool active_{};
    bool restart_pending_{};
    [[maybe_unused]] char transcript_[513]{};
    [[maybe_unused]] char response_[1025]{};
};

}  // namespace bear

#endif
