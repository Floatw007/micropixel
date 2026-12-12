#ifndef MICROPIXEL_HOST_UI_BEAR_BEAR_SFX_HPP
#define MICROPIXEL_HOST_UI_BEAR_BEAR_SFX_HPP

#include <array>
#include <cstdint>

#include "abi/micropixel_abi.h"
#include "host/ui/bear/bear_preferences.hpp"
#include "host/ui/bear/bear_rig.hpp"

namespace micropixel::host_ui::bear {
namespace sfx_detail {

struct ToneSpec final {
    uint16_t waveform{MICROPIXEL_AUDIO_WAVE_SINE};
    uint16_t volume_per_mille{};
    uint32_t frequency_millihz{};
    uint32_t duration_ms{};
    uint16_t attack_ms{};
    uint16_t release_ms{};
};

struct SpecEntry final {
    int64_t min_interval_us{};
    ToneSpec first{};
    bool has_second{};
    int64_t second_delay_us{};
    ToneSpec second{};
};

struct PendingNote final {
    bool active{};
    int64_t due_us{};
    ToneSpec tone{};
};

inline constexpr std::size_t kCueCount = 5U;

inline constexpr std::array<SpecEntry, kCueCount> kSpecs{{
    // kListen: max 1.0 Hz
    {
        .min_interval_us = 1000000LL,
        .first = {.waveform = MICROPIXEL_AUDIO_WAVE_SINE,
                  .volume_per_mille = 89U,
                  .frequency_millihz = 392000U,
                  .duration_ms = 90U,
                  .attack_ms = 8U,
                  .release_ms = 35U},
        .has_second = false,
        .second_delay_us = 0,
        .second = {},
    },
    // kCurious: max 1.0 Hz
    {
        .min_interval_us = 1000000LL,
        .first = {.waveform = MICROPIXEL_AUDIO_WAVE_SINE,
                  .volume_per_mille = 120U,
                  .frequency_millihz = 440000U,
                  .duration_ms = 80U,
                  .attack_ms = 6U,
                  .release_ms = 30U},
        .has_second = true,
        .second_delay_us = 70000LL,
        .second = {.waveform = MICROPIXEL_AUDIO_WAVE_SINE,
                   .volume_per_mille = 110U,
                   .frequency_millihz = 587000U,
                   .duration_ms = 105U,
                   .attack_ms = 6U,
                   .release_ms = 40U},
    },
    // kExcited: max 1.5 Hz (min interval 667 ms)
    {
        .min_interval_us = 667000LL,
        .first = {.waveform = MICROPIXEL_AUDIO_WAVE_TRIANGLE,
                  .volume_per_mille = 205U,
                  .frequency_millihz = 523000U,
                  .duration_ms = 85U,
                  .attack_ms = 4U,
                  .release_ms = 30U},
        .has_second = true,
        .second_delay_us = 75000LL,
        .second = {.waveform = MICROPIXEL_AUDIO_WAVE_SINE,
                   .volume_per_mille = 178U,
                   .frequency_millihz = 784000U,
                   .duration_ms = 125U,
                   .attack_ms = 6U,
                   .release_ms = 45U},
    },
    // kSleep: max 0.1 Hz
    {
        .min_interval_us = 10000000LL,
        .first = {.waveform = MICROPIXEL_AUDIO_WAVE_SINE,
                  .volume_per_mille = 85U,
                  .frequency_millihz = 330000U,
                  .duration_ms = 130U,
                  .attack_ms = 12U,
                  .release_ms = 55U},
        .has_second = true,
        .second_delay_us = 105000LL,
        .second = {.waveform = MICROPIXEL_AUDIO_WAVE_SINE,
                   .volume_per_mille = 75U,
                   .frequency_millihz = 220000U,
                   .duration_ms = 190U,
                   .attack_ms = 12U,
                   .release_ms = 80U},
    },
    // kWake: max 0.3 Hz (min interval 3333 ms)
    {
        .min_interval_us = 3333000LL,
        .first = {.waveform = MICROPIXEL_AUDIO_WAVE_SINE,
                  .volume_per_mille = 115U,
                  .frequency_millihz = 330000U,
                  .duration_ms = 90U,
                  .attack_ms = 7U,
                  .release_ms = 35U},
        .has_second = true,
        .second_delay_us = 80000LL,
        .second = {.waveform = MICROPIXEL_AUDIO_WAVE_SINE,
                   .volume_per_mille = 125U,
                   .frequency_millihz = 554000U,
                   .duration_ms = 130U,
                   .attack_ms = 7U,
                   .release_ms = 50U},
    },
}};

}  // namespace sfx_detail

// Header-only port of the 5 synthesized cues from guest/apps/bear/audio/sfx.json
// using a single non-blocking delayed-note slot with zero heap allocations.
class BearSfxPlayer final {
   public:
    [[nodiscard]] static constexpr micropixel_audio_tone_t ToAbiTone(const sfx_detail::ToneSpec& spec) {
        micropixel_audio_tone_t tone{};
        tone.size = sizeof(tone);
        tone.waveform = spec.waveform;
        tone.volume_per_mille = spec.volume_per_mille;
        tone.frequency_millihz = spec.frequency_millihz;
        tone.duration_ms = spec.duration_ms;
        tone.attack_ms = spec.attack_ms;
        tone.release_ms = spec.release_ms;
        return tone;
    }

    template <typename PlayFn>
    void Play(BearSoundCue cue, int64_t now_us, const BearPreferences& preferences, PlayFn&& play_tone) {
        const std::size_t slot = CueIndex(cue);
        if (slot >= sfx_detail::kCueCount) {
            return;
        }
        if (cue == BearSoundCue::kWake || cue == BearSoundCue::kSleep) {
            if (!BearPreferenceEnabled(preferences, kWakeCue)) {
                return;
            }
        } else if (!BearPreferenceEnabled(preferences, kTouchSounds)) {
            return;
        }
        const sfx_detail::SpecEntry& entry = sfx_detail::kSpecs[slot];
        if (last_played_us_[slot] > 0 && (now_us - last_played_us_[slot]) < entry.min_interval_us) {
            return;
        }
        last_played_us_[slot] = now_us;
        pending_ = {};
        play_tone(ToAbiTone(entry.first));
        if (entry.has_second) {
            pending_.active = true;
            pending_.due_us = now_us + entry.second_delay_us;
            pending_.tone = entry.second;
        }
    }

    template <typename PlayFn>
    void Tick(int64_t now_us, PlayFn&& play_tone) {
        if (pending_.active && now_us >= pending_.due_us) {
            const sfx_detail::ToneSpec tone = pending_.tone;
            pending_ = {};
            play_tone(ToAbiTone(tone));
        }
    }

    [[nodiscard]] int64_t NextDueUs() const { return pending_.active ? pending_.due_us : 0; }
    [[nodiscard]] bool HasPending() const { return pending_.active; }

   private:
    [[nodiscard]] static constexpr std::size_t CueIndex(BearSoundCue cue) {
        switch (cue) {
            case BearSoundCue::kListen:
                return 0U;
            case BearSoundCue::kCurious:
                return 1U;
            case BearSoundCue::kExcited:
                return 2U;
            case BearSoundCue::kSleep:
                return 3U;
            case BearSoundCue::kWake:
                return 4U;
            case BearSoundCue::kNone:
            default:
                return sfx_detail::kCueCount;
        }
    }

    std::array<int64_t, sfx_detail::kCueCount> last_played_us_{};
    sfx_detail::PendingNote pending_{};
};

}  // namespace micropixel::host_ui::bear

#endif
