// bear: an interactive spring-driven vector pet.
//
// The body uses the ESP32-P4 hardware benchmark's chosen quality tier:
// 96 vertices, a one-pixel palette-interpolated AA fringe and two buffers.

#include <stdint.h>

#include "apps/bear/bear_pet_rig.hpp"
#include "apps/bear/bear_preferences.hpp"
#include "apps/bear/bear_settings_ui.hpp"
#include "apps/bear/bear_voice_bridge.hpp"
#include "bear_sfx_profiles.hpp"
#include "sdk/micropixel.hpp"
#include "sdk/tone_sequencer.hpp"

namespace bear {
namespace {

namespace mp = micropixel;

constexpr uint32_t kStatsFrames = 120U;
constexpr mp::Color kBackground = mp::Color::Rgb(247U, 245U, 240U);
constexpr mp::Color kBody = mp::Color::Rgb(10U, 10U, 11U);
constexpr mp::Color kEye = mp::Color::Rgb(247U, 245U, 240U);
constexpr mp::Color kGood = mp::Color::Rgb(44U, 145U, 91U);

using Line = mp::FixedString<240U>;

enum class View : uint8_t {
    kPet,
    kSettings,
};

PetTouchPhase ToPetTouchPhase(mp::TouchPhase phase) {
    switch (phase) {
        case mp::TouchPhase::kDown:
            return PetTouchPhase::kDown;
        case mp::TouchPhase::kMove:
            return PetTouchPhase::kMove;
        case mp::TouchPhase::kUp:
            return PetTouchPhase::kUp;
        case mp::TouchPhase::kCancel:
            return PetTouchPhase::kCancel;
    }
    return PetTouchPhase::kCancel;
}

class Bear final {
   public:
    int Run() {
        if (!app_.renderer().ConfigureDisplay({}).has_value()) return Fail("bear: configure display failed");
        const mp::RendererInfo renderer = app_.renderer().info();
        if (!renderer.raster_supported() || !renderer.polygon_supported()) {
            return Fail("bear: Host raster polygon capability required");
        }

        auto resources = app_.renderer().CreateRasterResources();
        if (!resources.has_value()) return Fail("bear: raster resources unavailable");
        resources_ = resources.value();
        BuildPalette();
        if (!resources_.UploadLitPalette(kPaletteSlot, kPaletteRows, palette_).has_value()) {
            return Fail("bear: palette upload failed");
        }

        auto surface = app_.renderer().CreateHostSurface(kBufferCount, 1U);
        if (!surface.has_value()) return Fail("bear: HostSurface creation failed");
        surface_ = static_cast<mp::HostSurface&&>(surface.value());
        width_ = static_cast<int32_t>(surface_.buffer_width());
        height_ = static_cast<int32_t>(surface_.buffer_height());

        const auto audio = app_.audio().info();
        tones_.set_enabled(audio.has_value() && audio.value().Supports(mp::Waveform::kSine) &&
                           audio.value().Supports(mp::Waveform::kTriangle));
        preferences_ = DefaultPreferences();
        LoadPreferences(app_.storage(), &preferences_);
        voice_.Initialize(app_.voice(), preferences_);

        const uint64_t now = app_.clock().Now().microseconds();
        rig_.Configure(width_, height_, now);
        stats_started_us_ = now;
        view_ = View::kPet;
        settings_page_ = SettingsPage::kOverview;
        LogSetup(renderer);

        for (;;) {
            if (!DrainEvents()) break;
            uint32_t buffer = 0U;
            const uint64_t wait_started = app_.clock().Now().microseconds();
            while (!surface_.AcquireFree(buffer)) {
                if (!HandleEvent(app_.WaitEvent())) {
                    surface_.Reset();
                    return 0;
                }
            }
            const uint64_t frame_started = app_.clock().Now().microseconds();
            Advance(frame_started);
            rig_.BuildGeometry(frame_started, view_ == View::kSettings);
            const uint64_t geometry_done = app_.clock().Now().microseconds();
            bool drawn = false;
            auto updated = surface_.Update(buffer, [&](mp::RasterDrawList& list) { drawn = Draw(list, buffer); });
            const uint64_t update_done = app_.clock().Now().microseconds();
            if (!drawn || !updated.has_value() || !surface_.Present(buffer).has_value()) {
                return Fail("bear: frame rejected");
            }
            const uint64_t present_done = app_.clock().Now().microseconds();
            RecordStats(wait_started, frame_started, geometry_done, update_done, present_done);
        }
        surface_.Reset();
        return 0;
    }

   private:
    int Fail(const char* message) {
        app_.log().Error(message);
        return 1;
    }

    void BuildPalette() {
        for (uint32_t level = 0U; level < kPaletteRows; ++level) {
            uint16_t* row = palette_ + level * mp::RasterResources::kPaletteEntries;
            for (uint32_t index = 0U; index < mp::RasterResources::kPaletteEntries; ++index) {
                row[index] = kBackground.rgb565();
            }
            const uint8_t opacity = static_cast<uint8_t>((level * 255U + 15U) / (kPaletteRows - 1U));
            row[kBodyColor] = mp::Color::Mix(kBody, kBackground, opacity).rgb565();
            row[kEyeColor] = mp::Color::Mix(kEye, kBody, opacity).rgb565();
            row[kHoldColor] = mp::Color::Mix(kGood, kBackground, opacity).rgb565();
        }
    }

    void SaveAndSyncPreferences() {
        if (!SavePreferences(app_.storage(), &preferences_)) {
            app_.log().Warning("bear: settings save failed");
        }
        voice_.SyncPreferences(app_.voice(), preferences_);
    }

    void PlayCue(SoundCue cue) {
        switch (cue) {
            case SoundCue::kWake:
                (void)tones_.Play(bear_sfx::kWake);
                break;
            case SoundCue::kListen:
                (void)tones_.Play(bear_sfx::kListen);
                break;
            case SoundCue::kCurious:
                (void)tones_.Play(bear_sfx::kCurious);
                break;
            case SoundCue::kExcited:
                (void)tones_.Play(bear_sfx::kExcited);
                break;
            case SoundCue::kNone:
                break;
        }
    }

    void MaybeLogAndPlay(Mood previous_mood, SoundCue cue) {
        if (rig_.mood() != previous_mood) {
            Line line;
            line.Append("bear: mood=");
            line.Append(MoodName(rig_.mood()));
            app_.log().Info(line.c_str());
        }
        PlayCue(cue);
    }

    bool DrainEvents() {
        mp::Event event;
        while (app_.PollEvent(event)) {
            if (!HandleEvent(event)) return false;
        }
        return true;
    }

    bool HandleEvent(const mp::Event& event) {
        if (event.type() == mp::EventType::kStop) {
            voice_.CancelSessionIfActive(app_.voice());
            (void)tones_.StopAll();
            return false;
        }
        if (event.type() == mp::EventType::kResume) {
            rig_.OnResume(app_.clock().Now().microseconds());
        }
        if (const mp::VoiceEvent* voice_event = event.voice()) {
            const uint64_t now = app_.clock().Now().microseconds();
            const Mood previous_mood = rig_.mood();
            const VoiceEventOutcome outcome =
                voice_.HandleVoiceEvent(*voice_event, app_.voice(), now, preferences_, view_ == View::kSettings, &rig_);
            if (outcome.invalidate_buffers) rig_.InvalidateBuffers();
            if (outcome.leave_settings) ExitSettingsView(now);
            MaybeLogAndPlay(previous_mood, outcome.cue);
        }
        if (const mp::TouchEvent* touch = event.touch()) OnTouch(*touch);
        if (const mp::KeyEvent* key = event.key()) {
            if ((key->code() == mp::KeyCode::kConfirm || key->code() == mp::KeyCode::kSouth) &&
                key->phase() == mp::KeyPhase::kDown) {
                const Mood previous_mood = rig_.mood();
                const SoundCue cue = rig_.HandleConfirmKey(app_.clock().Now().microseconds(), preferences_);
                MaybeLogAndPlay(previous_mood, cue);
            }
        }
        return true;
    }

    void OnTouch(const mp::TouchEvent& touch) {
        const mp::Point point = surface_.ToBuffer(touch.position());
        const uint64_t now = app_.clock().Now().microseconds();
        if (touch.phase() == mp::TouchPhase::kDown && voice_.active()) {
            voice_.CancelActiveOnTouch(app_.voice(), now);
            if (view_ == View::kSettings) LeaveSettings(now);
            const Mood previous_mood = rig_.mood();
            (void)rig_.SetMood(Mood::kIdle, now, preferences_);
            MaybeLogAndPlay(previous_mood, SoundCue::kNone);
            return;
        }
        if (view_ == View::kSettings) {
            OnSettingsTouch(touch, point, now);
            return;
        }
        const Mood previous_mood = rig_.mood();
        TouchOutcome outcome =
            rig_.HandleTouch(ToPetTouchPhase(touch.phase()), touch.id(), static_cast<float>(point.x),
                             static_cast<float>(point.y), now, preferences_, voice_.visual_state(), voice_.available());
        if (outcome.request_voice_start) {
            if (voice_.StartSession(app_.voice())) {
                outcome.cue = rig_.SetTouchMood(Mood::kListening, now, preferences_);
            } else {
                outcome.cue = rig_.SetMood(Mood::kDrowsy, now, preferences_);
            }
        }
        MaybeLogAndPlay(previous_mood, outcome.cue);
    }

    void EnterSettings(uint64_t now) {
        rig_.CancelTouchAndHold();
        (void)tones_.StopAll();
        view_ = View::kSettings;
        settings_page_ = SettingsPage::kOverview;
        rig_.SetLastInteractionUs(now);
        voice_.RefreshSettingsSnapshot(app_.voice());
        rig_.InvalidateBuffers();
    }

    void ExitSettingsView(uint64_t now) {
        view_ = View::kPet;
        rig_.SetLastInteractionUs(now);
        rig_.InvalidateBuffers();
    }

    void LeaveSettings(uint64_t now) {
        ExitSettingsView(now);
        const Mood previous_mood = rig_.mood();
        (void)rig_.SetMood(Mood::kIdle, now, preferences_);
        MaybeLogAndPlay(previous_mood, SoundCue::kNone);
    }

    void OnSettingsTouch(const mp::TouchEvent& touch, mp::Point point, uint64_t now) {
        if (touch.phase() != mp::TouchPhase::kDown) return;
        rig_.SetLastInteractionUs(now);
        const SettingsHit hit = HitTestSettings(point, width_, height_, settings_page_);
        switch (hit.action) {
            case SettingsAction::kNone:
                break;
            case SettingsAction::kClose:
                LeaveSettings(now);
                break;
            case SettingsAction::kSelectPage:
                settings_page_ = hit.page;
                break;
            case SettingsAction::kCycleIdleTimeout:
                preferences_.idle_timeout_seconds = CycleIdleTimeoutSeconds(preferences_.idle_timeout_seconds);
                SaveAndSyncPreferences();
                break;
            case SettingsAction::kCycleAnimation:
                preferences_.animation_percent = CycleAnimationPercent(preferences_.animation_percent);
                SaveAndSyncPreferences();
                break;
            case SettingsAction::kToggleCuriousReaction:
                TogglePreferenceFlag(&preferences_, kCuriousReaction);
                SaveAndSyncPreferences();
                break;
            case SettingsAction::kToggleTouchSounds:
                TogglePreferenceFlag(&preferences_, kTouchSounds);
                SaveAndSyncPreferences();
                break;
            case SettingsAction::kCycleAnswerGain:
                preferences_.answer_gain_per_mille = CycleAnswerGainPerMille(preferences_.answer_gain_per_mille);
                SaveAndSyncPreferences();
                break;
            case SettingsAction::kToggleWakeCue:
                TogglePreferenceFlag(&preferences_, kWakeCue);
                SaveAndSyncPreferences();
                break;
            case SettingsAction::kToggleLocalCommands:
                TogglePreferenceFlag(&preferences_, kLocalCommands);
                SaveAndSyncPreferences();
                break;
            case SettingsAction::kClearVoiceContext:
                (void)app_.voice().ClearContext();
                break;
            case SettingsAction::kRunMicDiagnostic:
                (void)app_.voice().RunDiagnostic(mp::VoiceDiagnosticKind::kMicrophone);
                voice_.RefreshDiagnostics(app_.voice());
                break;
            case SettingsAction::kRunSpeakerDiagnostic:
                (void)app_.voice().RunDiagnostic(mp::VoiceDiagnosticKind::kSpeaker);
                voice_.RefreshDiagnostics(app_.voice());
                break;
            case SettingsAction::kRefreshDiagnostics:
                voice_.RefreshDiagnostics(app_.voice());
                break;
            case SettingsAction::kOpenSystemSettings:
                if (!app_.system().OpenSettings()) {
                    app_.log().Warning("bear: system settings unavailable");
                }
                break;
        }
    }

    void Advance(uint64_t now_us) {
        uint64_t elapsed_us = 0U;
        const float dt = rig_.AdvanceFrameClock(now_us, &elapsed_us);
        tones_.Advance(mp::Duration::Microseconds(elapsed_us));
        if (view_ == View::kSettings) return;
        if (rig_.ShouldEnterSettings(now_us)) {
            EnterSettings(now_us);
            return;
        }
        const Mood before_retry = rig_.mood();
        voice_.PollRetry(app_.voice(), now_us, preferences_, &rig_);
        MaybeLogAndPlay(before_retry, SoundCue::kNone);

        const Mood before_sim = rig_.mood();
        rig_.AdvanceSimulation(dt, now_us, preferences_, voice_.visual_state());
        MaybeLogAndPlay(before_sim, SoundCue::kNone);
    }

    bool Draw(mp::RasterDrawList& list, uint32_t buffer) {
        if (view_ == View::kSettings) {
            if (!DrawSettings(list, width_, height_, settings_page_, preferences_, voice_.info(), voice_.diagnostics(),
                              voice_.available(), tones_.enabled())) {
                return false;
            }
            rig_.MarkSettingsBufferDrawn(buffer);
            return true;
        }
        return rig_.DrawPet(list, buffer, app_.clock().Now().microseconds());
    }

    void RecordStats(uint64_t wait_started, uint64_t frame_started, uint64_t geometry_done, uint64_t update_done,
                     uint64_t present_done) {
        wait_us_ += frame_started - wait_started;
        geometry_us_ += geometry_done - frame_started;
        update_us_ += update_done - geometry_done;
        present_us_ += present_done - update_done;
        ++stats_frames_;
        if (stats_frames_ != kStatsFrames) return;

        const uint64_t elapsed = present_done > stats_started_us_ ? present_done - stats_started_us_ : 1U;
        Line line;
        line.Append("bear: fps_x100=");
        line.AppendUint(kStatsFrames * 100000000ULL / elapsed);
        line.Append(" wait_us=");
        line.AppendUint(wait_us_ / kStatsFrames);
        line.Append(" geometry_us=");
        line.AppendUint(geometry_us_ / kStatsFrames);
        line.Append(" update_us=");
        line.AppendUint(update_us_ / kStatsFrames);
        line.Append(" present_us=");
        line.AppendUint(present_us_ / kStatsFrames);
        line.Append(" audio_dropped=");
        line.AppendUint(tones_.dropped());
        app_.log().Info(line.c_str());
        stats_frames_ = 0U;
        wait_us_ = 0U;
        geometry_us_ = 0U;
        update_us_ = 0U;
        present_us_ = 0U;
        stats_started_us_ = present_done;
    }

    void LogSetup(const mp::RendererInfo& renderer) {
        Line line;
        line.Append("bear: display=");
        line.AppendUint(renderer.physical_width());
        line.Append("x");
        line.AppendUint(renderer.physical_height());
        line.Append(" vertices=96 aa=1 buffers=2");
        line.Append(" audio=");
        line.AppendUint(tones_.enabled() ? 1U : 0U);
        line.Append(" voice=");
        line.AppendUint(voice_.available() ? 1U : 0U);
        app_.log().Info(line.c_str());
    }

    mp::Application app_{};
    mp::ToneSequencer<8U> tones_{app_.audio(), false};
    mp::HostSurface surface_{};
    mp::RasterResources resources_{};
    uint16_t palette_[kPaletteRows * mp::RasterResources::kPaletteEntries]{};

    BearPetRig rig_{};
    BearVoiceBridge voice_{};
    Preferences preferences_{};
    View view_{View::kPet};
    SettingsPage settings_page_{SettingsPage::kOverview};
    int32_t width_{};
    int32_t height_{};

    uint64_t stats_started_us_{};
    uint64_t wait_us_{};
    uint64_t geometry_us_{};
    uint64_t update_us_{};
    uint64_t present_us_{};
    uint32_t stats_frames_{};
};

}  // namespace
}  // namespace bear

int main() {
    static bear::Bear bear __attribute__((no_destroy));
    return bear.Run();
}
