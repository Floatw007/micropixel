#ifndef MICROPIXEL_BEAR_PREFERENCES_HPP
#define MICROPIXEL_BEAR_PREFERENCES_HPP

#include <stdint.h>

#if !defined(MICROPIXEL_MODEL_TESTING)
#include "sdk/storage.hpp"
#endif

namespace bear {

inline constexpr char kSettingsKey[] = "settings_v1";
inline constexpr uint32_t kSettingsMagic = 0x31544542U;  // BET1
inline constexpr uint16_t kSettingsVersion = 1U;

enum class SettingsPage : uint8_t {
    kOverview,
    kBehavior,
    kVoice,
    kCommands,
    kPrivacy,
    kDiagnostics,
    kAbout,
    kCount,
};

enum PreferenceFlag : uint8_t {
    kTouchSounds = 1U << 0U,
    kCuriousReaction = 1U << 1U,
    kWakeCue = 1U << 2U,
    kLocalCommands = 1U << 3U,
    // Legacy stored bit from settings v1. Response streaming is a Host capability with no Guest-side consumer,
    // so it is no longer a setting; keep accepting the bit so existing stores remain valid.
    kStreamingResponse = 1U << 4U,
};

inline constexpr uint8_t kKnownPreferenceFlags =
    kTouchSounds | kCuriousReaction | kWakeCue | kLocalCommands | kStreamingResponse;

struct Preferences final {
    uint32_t magic{kSettingsMagic};
    uint16_t version{kSettingsVersion};
    uint16_t size{sizeof(Preferences)};
    uint16_t idle_timeout_seconds{40U};
    uint16_t answer_gain_per_mille{300U};
    uint8_t animation_percent{65U};
    uint8_t flags{kTouchSounds | kCuriousReaction | kWakeCue | kLocalCommands};
    uint16_t reserved{};
};
static_assert(sizeof(Preferences) == 16U);

[[nodiscard]] Preferences DefaultPreferences();
[[nodiscard]] bool ValidPreferences(const Preferences& preferences);
[[nodiscard]] bool PreferenceEnabled(const Preferences& preferences, PreferenceFlag flag);
void TogglePreferenceFlag(Preferences* preferences, PreferenceFlag flag);
[[nodiscard]] uint16_t CycleIdleTimeoutSeconds(uint16_t current);
[[nodiscard]] uint8_t CycleAnimationPercent(uint8_t current);
[[nodiscard]] uint16_t CycleAnswerGainPerMille(uint16_t current);
[[nodiscard]] float AnimationScale(const Preferences& preferences);

#if !defined(MICROPIXEL_MODEL_TESTING)
void LoadPreferences(micropixel::KVStore storage, Preferences* preferences);
bool SavePreferences(micropixel::KVStore storage, Preferences* preferences);
#endif

}  // namespace bear

#endif
