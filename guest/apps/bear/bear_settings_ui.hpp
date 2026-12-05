#ifndef MICROPIXEL_BEAR_SETTINGS_UI_HPP
#define MICROPIXEL_BEAR_SETTINGS_UI_HPP

#include <stdint.h>

#include "apps/bear/bear_preferences.hpp"
#include "sdk/geometry.hpp"

#if !defined(MICROPIXEL_MODEL_TESTING)
#include "sdk/resources.hpp"
#include "sdk/voice.hpp"
#endif

namespace bear {

enum class SettingsAction : uint8_t {
    kNone,
    kClose,
    kSelectPage,
    kCycleIdleTimeout,
    kCycleAnimation,
    kToggleCuriousReaction,
    kToggleTouchSounds,
    kCycleAnswerGain,
    kToggleWakeCue,
    kToggleLocalCommands,
    kClearVoiceContext,
    kRunMicDiagnostic,
    kRunSpeakerDiagnostic,
    kRefreshDiagnostics,
    kOpenSystemSettings,
};

struct SettingsHit final {
    SettingsAction action{SettingsAction::kNone};
    SettingsPage page{SettingsPage::kOverview};
};

[[nodiscard]] const char* SettingsTitle(SettingsPage page);
[[nodiscard]] micropixel::Rect CloseButtonHitRect(int32_t width);
[[nodiscard]] micropixel::Rect CloseButtonVisualRect(int32_t width);
[[nodiscard]] micropixel::Rect NavItemHitRect(uint32_t index);
[[nodiscard]] micropixel::Rect ContentRowHitRect(int32_t width, uint32_t row);
[[nodiscard]] micropixel::Rect ContentRowVisualRect(int32_t width, uint32_t row);
[[nodiscard]] SettingsHit HitTestSettings(micropixel::Point point, int32_t width, int32_t height, SettingsPage page);

#if !defined(MICROPIXEL_MODEL_TESTING)
[[nodiscard]] bool DrawSettings(micropixel::RasterDrawList& list, int32_t width, int32_t height, SettingsPage page,
                                const Preferences& preferences, const micropixel::VoiceInfo& voice_info,
                                const micropixel::VoiceDiagnostics& voice_diagnostics, bool voice_available,
                                bool audio_enabled);
#endif

}  // namespace bear

#endif
