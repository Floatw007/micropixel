#include <assert.h>
#include <stdint.h>

#include "apps/bear/bear_pet_rig.hpp"
#include "apps/bear/bear_preferences.hpp"
#include "apps/bear/bear_settings_ui.hpp"
#include "apps/bear/bear_voice_bridge.hpp"

namespace {

using bear::BearPetRig;
using bear::BearVoiceBridge;
using bear::CycleAnimationPercent;
using bear::CycleAnswerGainPerMille;
using bear::CycleIdleTimeoutSeconds;
using bear::DefaultPreferences;
using bear::HitTestSettings;
using bear::Mood;
using bear::PetTouchPhase;
using bear::PreferenceEnabled;
using bear::PreferenceFlag;
using bear::Preferences;
using bear::SettingsAction;
using bear::SettingsHit;
using bear::SettingsPage;
using bear::SoundCue;
using bear::TouchOutcome;
using bear::TouchRegion;
using bear::ValidPreferences;
using bear::VoiceVisualState;

void TestPreferencesValidationAndCycles() {
    Preferences prefs = DefaultPreferences();
    assert(ValidPreferences(prefs));
    assert(prefs.idle_timeout_seconds == 40U);
    assert(prefs.answer_gain_per_mille == 300U);
    assert(prefs.animation_percent == 65U);
    assert(PreferenceEnabled(prefs, bear::kWakeCue));
    assert(PreferenceEnabled(prefs, bear::kTouchSounds));
    assert(PreferenceEnabled(prefs, bear::kCuriousReaction));
    assert(PreferenceEnabled(prefs, bear::kLocalCommands));

    Preferences bad = prefs;
    bad.magic = 0xDEADBEEFU;
    assert(!ValidPreferences(bad));

    bad = prefs;
    bad.version = 2U;
    assert(!ValidPreferences(bad));

    bad = prefs;
    bad.size = 12U;
    assert(!ValidPreferences(bad));

    bad = prefs;
    bad.idle_timeout_seconds = 60U;
    assert(!ValidPreferences(bad));

    bad = prefs;
    bad.answer_gain_per_mille = 1001U;
    assert(!ValidPreferences(bad));

    bad = prefs;
    bad.animation_percent = 101U;
    assert(!ValidPreferences(bad));

    bad = prefs;
    bad.reserved = 1U;
    assert(!ValidPreferences(bad));

    bad = prefs;
    bad.flags |= static_cast<uint8_t>(1U << 7U);
    assert(!ValidPreferences(bad));

    // Legacy streaming response bit must still be accepted for stored v1 settings.
    Preferences legacy = prefs;
    legacy.flags |= bear::kStreamingResponse;
    assert(ValidPreferences(legacy));

    assert(CycleIdleTimeoutSeconds(30U) == 40U);
    assert(CycleIdleTimeoutSeconds(40U) == 50U);
    assert(CycleIdleTimeoutSeconds(50U) == 30U);

    assert(CycleAnimationPercent(65U) == 75U);
    assert(CycleAnimationPercent(75U) == 100U);
    assert(CycleAnimationPercent(100U) == 25U);
    assert(CycleAnimationPercent(25U) == 50U);
    assert(CycleAnimationPercent(50U) == 75U);

    assert(CycleAnswerGainPerMille(100U) == 200U);
    assert(CycleAnswerGainPerMille(900U) == 1000U);
    assert(CycleAnswerGainPerMille(1000U) == 100U);

    bear::TogglePreferenceFlag(&prefs, bear::kTouchSounds);
    assert(!PreferenceEnabled(prefs, bear::kTouchSounds));
    bear::TogglePreferenceFlag(&prefs, bear::kTouchSounds);
    assert(PreferenceEnabled(prefs, bear::kTouchSounds));
}

void TestWakeCueAndTouchSoundRules() {
    BearPetRig rig;
    uint64_t now = 1000000ULL;
    rig.Configure(1024, 600, now);
    Preferences prefs = DefaultPreferences();

    // Wake cue fires only when leaving sleep/drowsy AND kWakeCue is enabled.
    assert(rig.WakeFromRest(now, prefs) == SoundCue::kNone);
    assert(rig.SetMood(Mood::kSleeping, now + 1000ULL, prefs) == SoundCue::kNone);
    assert(rig.WakeFromRest(now + 2000ULL, prefs) == SoundCue::kWake);
    assert(rig.mood() == Mood::kWaking);

    bear::TogglePreferenceFlag(&prefs, bear::kWakeCue);
    assert(rig.SetMood(Mood::kDrowsy, now + 3000ULL, prefs) == SoundCue::kNone);
    assert(rig.WakeFromRest(now + 4000ULL, prefs) == SoundCue::kNone);
    assert(rig.mood() == Mood::kWaking);

    // Touch sounds emit only on real transitions into listening/curious/excited.
    prefs = DefaultPreferences();
    assert(rig.SetMood(Mood::kIdle, now + 5000ULL, prefs) == SoundCue::kNone);
    assert(rig.SetTouchMood(Mood::kListening, now + 6000ULL, prefs) == SoundCue::kListen);
    assert(rig.SetTouchMood(Mood::kListening, now + 7000ULL, prefs) == SoundCue::kNone);
    assert(rig.SetTouchMood(Mood::kCurious, now + 8000ULL, prefs) == SoundCue::kCurious);
    assert(rig.SetTouchMood(Mood::kExcited, now + 9000ULL, prefs) == SoundCue::kExcited);
    assert(rig.SetTouchMood(Mood::kExcited, now + 10000ULL, prefs) == SoundCue::kNone);
    assert(rig.SetTouchMood(Mood::kIdle, now + 11000ULL, prefs) == SoundCue::kNone);

    bear::TogglePreferenceFlag(&prefs, bear::kTouchSounds);
    assert(rig.SetTouchMood(Mood::kExcited, now + 12000ULL, prefs) == SoundCue::kNone);
}

void TestHoldToSettingsAndIdleTransitions() {
    BearPetRig rig;
    uint64_t t = 1000000ULL;
    rig.Configure(1024, 600, t);
    const Preferences prefs = DefaultPreferences();
    const VoiceVisualState idle_voice{};

    const float cx = rig.center_x();
    const float cy = rig.center_y();
    assert(rig.HitBear({cx, cy}));
    assert(!rig.HitBear({10.0F, 10.0F}));
    assert(rig.RegionAt({cx - 39.0F, cy - 7.0F}) == TouchRegion::kLeftEye);
    assert(rig.RegionAt({cx + 39.0F, cy - 7.0F}) == TouchRegion::kRightEye);
    assert(rig.RegionAt({cx, cy + 50.0F}) == TouchRegion::kLowerBody);

    // Holding awake idle bear opens settings after 5s silently; moving > 20px cancels hold.
    const TouchOutcome down = rig.HandleTouch(PetTouchPhase::kDown, 1U, cx, cy, t, prefs, idle_voice, false);
    assert(down.cue == SoundCue::kNone);
    assert(!down.request_voice_start);
    assert(rig.hold_candidate());
    assert(!rig.ShouldEnterSettings(t + bear::kSettingsHoldUs - 1ULL));
    assert(rig.ShouldEnterSettings(t + bear::kSettingsHoldUs));

    // Move by 21px horizontally (dx^2 = 441 > 400): cancels hold and transitions to curious if enabled.
    const TouchOutcome drag =
        rig.HandleTouch(PetTouchPhase::kMove, 1U, cx + 21.0F, cy, t + 100000ULL, prefs, idle_voice, false);
    assert(!rig.hold_candidate());
    assert(rig.mood() == Mood::kCurious);
    assert(drag.cue == SoundCue::kCurious);

    const TouchOutcome release =
        rig.HandleTouch(PetTouchPhase::kUp, 1U, cx + 21.0F, cy, t + 200000ULL, prefs, idle_voice, false);
    assert(release.cue == SoundCue::kNone);
    assert(rig.mood() == Mood::kIdle);

    // Excited settles to idle after 1.2s, idle transitions to drowsy at 40s, sleeping at 60s.
    assert(rig.ApplyBearTap(TouchRegion::kUpperBody, t + 300000ULL, prefs) == SoundCue::kExcited);
    assert(rig.mood() == Mood::kExcited);
    rig.AdvanceSimulation(0.016F, t + 1500000ULL, prefs, idle_voice);
    assert(rig.mood() == Mood::kIdle);

    const uint64_t drowsy_time = rig.last_interaction_us() + 40000000ULL;
    rig.AdvanceSimulation(0.016F, drowsy_time, prefs, idle_voice);
    assert(rig.mood() == Mood::kDrowsy);

    const uint64_t sleep_time = rig.last_interaction_us() + 60000000ULL;
    rig.AdvanceSimulation(0.016F, sleep_time, prefs, idle_voice);
    assert(rig.mood() == Mood::kSleeping);

    // First touch while sleeping wakes bear silently or with wake cue, and never starts hold.
    const TouchOutcome wake_touch =
        rig.HandleTouch(PetTouchPhase::kDown, 2U, cx, cy, sleep_time + 100000ULL, prefs, idle_voice, false);
    assert(wake_touch.cue == SoundCue::kWake);
    assert(rig.mood() == Mood::kWaking);
    assert(!rig.hold_candidate());
    (void)rig.HandleTouch(PetTouchPhase::kUp, 2U, cx, cy, sleep_time + 150000ULL, prefs, idle_voice, false);

    // Waking settles to idle after 1.5s.
    rig.AdvanceSimulation(0.016F, sleep_time + 1600000ULL, prefs, idle_voice);
    assert(rig.mood() == Mood::kIdle);
}

void TestSettingsHitGeometry() {
    constexpr int32_t kWidth = 1024;
    constexpr int32_t kHeight = 600;

    const SettingsHit close_hit = HitTestSettings({900, 40}, kWidth, kHeight, SettingsPage::kOverview);
    assert(close_hit.action == SettingsAction::kClose);

    const SettingsHit nav_behavior = HitTestSettings({100, 92 + 58 + 20}, kWidth, kHeight, SettingsPage::kOverview);
    assert(nav_behavior.action == SettingsAction::kSelectPage);
    assert(nav_behavior.page == SettingsPage::kBehavior);

    const SettingsHit timeout_hit = HitTestSettings({400, 150}, kWidth, kHeight, SettingsPage::kBehavior);
    assert(timeout_hit.action == SettingsAction::kCycleIdleTimeout);

    const SettingsHit touch_sound_hit =
        HitTestSettings({400, 132 + 3 * 70 + 20}, kWidth, kHeight, SettingsPage::kBehavior);
    assert(touch_sound_hit.action == SettingsAction::kToggleTouchSounds);

    const SettingsHit wake_cue_hit = HitTestSettings({400, 132 + 70 + 20}, kWidth, kHeight, SettingsPage::kVoice);
    assert(wake_cue_hit.action == SettingsAction::kToggleWakeCue);

    const SettingsHit outside_hit = HitTestSettings({100, 10}, kWidth, kHeight, SettingsPage::kOverview);
    assert(outside_hit.action == SettingsAction::kNone);
}

void TestVoiceActivationExitsSettingsWithoutResettingMood() {
    BearPetRig rig;
    uint64_t t = 1000000ULL;
    rig.Configure(1024, 600, t);
    const Preferences prefs = DefaultPreferences();
    BearVoiceBridge bridge;

    // Simulate waking/listening while Settings view is open: must request leaving Settings AND preserve voice mood.
    const bear::VoiceEventOutcome woken =
        bridge.ApplyVoiceState(false, micropixel::VoiceState::kListening, t + 1000ULL, prefs, true, &rig);
    assert(woken.leave_settings);
    assert(woken.clear_hold);
    assert(woken.cue == SoundCue::kNone);
    assert(bridge.active());
    assert(rig.mood() == Mood::kListening);

    const bear::VoiceEventOutcome thinking =
        bridge.ApplyVoiceState(false, micropixel::VoiceState::kThinking, t + 2000ULL, prefs, false, &rig);
    assert(!thinking.leave_settings);
    assert(rig.mood() == Mood::kCurious);

    const bear::VoiceEventOutcome speaking =
        bridge.ApplyVoiceState(false, micropixel::VoiceState::kSpeaking, t + 3000ULL, prefs, true, &rig);
    assert(speaking.leave_settings);
    assert(rig.mood() == Mood::kExcited);

    const bear::VoiceEventOutcome err =
        bridge.ApplyVoiceState(true, micropixel::VoiceState::kIdle, t + 4000ULL, prefs, true, &rig);
    assert(!err.leave_settings);
    assert(!bridge.active());
    assert(rig.mood() == Mood::kDrowsy);
}

}  // namespace

int main() {
    TestPreferencesValidationAndCycles();
    TestWakeCueAndTouchSoundRules();
    TestHoldToSettingsAndIdleTransitions();
    TestSettingsHitGeometry();
    TestVoiceActivationExitsSettingsWithoutResettingMood();
    return 0;
}
