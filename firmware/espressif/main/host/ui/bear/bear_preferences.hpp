#ifndef MICROPIXEL_HOST_UI_BEAR_BEAR_PREFERENCES_HPP
#define MICROPIXEL_HOST_UI_BEAR_BEAR_PREFERENCES_HPP

#include <cstdint>

namespace micropixel::host_ui::bear {

enum class BearSettingsPage : std::uint8_t {
    kOverview,
    kBehavior,
    kVoice,
    kCommands,
    kPrivacy,
    kAbout,
    kCount,
};

enum BearPreferenceFlag : std::uint8_t {
    kTouchSounds = 1U << 0U,
    kCuriousReaction = 1U << 1U,
    kWakeCue = 1U << 2U,
    kLocalCommands = 1U << 3U,
    kStreamingResponse = 1U << 4U,
    kContinuousListening = 1U << 5U,
};

inline constexpr std::uint32_t kSettingsMagic = 0x31544542U;
inline constexpr std::uint16_t kSettingsVersion = 1U;
inline constexpr std::uint8_t kDefaultPreferenceFlags =
    kTouchSounds | kCuriousReaction | kWakeCue | kLocalCommands | kContinuousListening;
inline constexpr std::uint8_t kKnownPreferenceFlags = kDefaultPreferenceFlags | kStreamingResponse;

struct BearPreferences final {
    std::uint32_t magic{kSettingsMagic};
    std::uint16_t version{kSettingsVersion};
    std::uint16_t size{16U};
    std::uint16_t idle_timeout_seconds{40U};
    std::uint16_t answer_gain_per_mille{300U};
    std::uint8_t animation_percent{65U};
    std::uint8_t flags{kDefaultPreferenceFlags};
    std::uint16_t reserved{};
};
static_assert(sizeof(BearPreferences) == 16U);

[[nodiscard]] constexpr BearPreferences DefaultBearPreferences() { return {}; }

[[nodiscard]] constexpr bool ValidBearPreferences(const BearPreferences& preferences) {
    return preferences.magic == kSettingsMagic && preferences.version == kSettingsVersion &&
           preferences.size == sizeof(BearPreferences) &&
           (preferences.idle_timeout_seconds == 30U || preferences.idle_timeout_seconds == 40U ||
            preferences.idle_timeout_seconds == 50U) &&
           preferences.answer_gain_per_mille <= 1000U && preferences.animation_percent <= 100U &&
           (preferences.flags & ~kKnownPreferenceFlags) == 0U && preferences.reserved == 0U;
}

[[nodiscard]] constexpr bool BearPreferenceEnabled(const BearPreferences& preferences, BearPreferenceFlag flag) {
    return (preferences.flags & flag) != 0U;
}

constexpr void ToggleBearPreferenceFlag(BearPreferences* preferences, BearPreferenceFlag flag) {
    if (preferences != nullptr) preferences->flags ^= flag;
}

[[nodiscard]] constexpr std::uint16_t CycleIdleTimeoutSeconds(std::uint16_t current) {
    if (current == 30U) return 40U;
    return current == 40U ? 50U : 30U;
}

[[nodiscard]] constexpr std::uint8_t CycleAnimationPercent(std::uint8_t current) {
    if (current == 40U) return 65U;
    return current == 65U ? 100U : 40U;
}

[[nodiscard]] constexpr std::uint16_t CycleAnswerGainPerMille(std::uint16_t current) {
    if (current == 200U) return 300U;
    return current == 300U ? 450U : 200U;
}

[[nodiscard]] constexpr float AnimationScale(const BearPreferences& preferences) {
    return static_cast<float>(preferences.animation_percent) / 65.0F;
}

}  // namespace micropixel::host_ui::bear

#endif
