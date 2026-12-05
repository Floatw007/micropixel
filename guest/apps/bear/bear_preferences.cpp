#include "apps/bear/bear_preferences.hpp"

namespace bear {

Preferences DefaultPreferences() { return Preferences{}; }

bool ValidPreferences(const Preferences& preferences) {
    return preferences.magic == kSettingsMagic && preferences.version == kSettingsVersion &&
           preferences.size == sizeof(Preferences) &&
           (preferences.idle_timeout_seconds == 30U || preferences.idle_timeout_seconds == 40U ||
            preferences.idle_timeout_seconds == 50U) &&
           preferences.answer_gain_per_mille <= 1000U && preferences.animation_percent <= 100U &&
           (preferences.flags & ~kKnownPreferenceFlags) == 0U && preferences.reserved == 0U;
}

bool PreferenceEnabled(const Preferences& preferences, PreferenceFlag flag) { return (preferences.flags & flag) != 0U; }

void TogglePreferenceFlag(Preferences* preferences, PreferenceFlag flag) {
    if (preferences == nullptr) return;
    preferences->flags ^= flag;
}

uint16_t CycleIdleTimeoutSeconds(uint16_t current) { return current == 30U ? 40U : (current == 40U ? 50U : 30U); }

uint8_t CycleAnimationPercent(uint8_t current) {
    return current < 50U ? 50U : (current < 75U ? 75U : (current < 100U ? 100U : 25U));
}

uint16_t CycleAnswerGainPerMille(uint16_t current) {
    return current >= 1000U ? 100U : static_cast<uint16_t>(current + 100U);
}

float AnimationScale(const Preferences& preferences) {
    return static_cast<float>(preferences.animation_percent) / 65.0F;
}

#if !defined(MICROPIXEL_MODEL_TESTING)

namespace mp = micropixel;

void LoadPreferences(mp::KVStore storage, Preferences* preferences) {
    if (preferences == nullptr) return;
    auto size = storage.GetBytesSize(kSettingsKey);
    if (!size.has_value() || size.value() != sizeof(Preferences)) return;
    Preferences loaded{};
    auto value = storage.GetBytes(kSettingsKey, reinterpret_cast<uint8_t*>(&loaded), sizeof(loaded));
    if (value.has_value() && value.value() == sizeof(loaded) && ValidPreferences(loaded)) {
        *preferences = loaded;
    }
}

bool SavePreferences(mp::KVStore storage, Preferences* preferences) {
    if (preferences == nullptr) return false;
    preferences->magic = kSettingsMagic;
    preferences->version = kSettingsVersion;
    preferences->size = sizeof(Preferences);
    preferences->reserved = 0U;
    return storage.SetBytes(kSettingsKey, reinterpret_cast<const uint8_t*>(preferences), sizeof(*preferences))
        .has_value();
}

#endif

}  // namespace bear
