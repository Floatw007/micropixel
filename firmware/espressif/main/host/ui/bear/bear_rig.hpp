#ifndef MICROPIXEL_HOST_UI_BEAR_BEAR_RIG_HPP
#define MICROPIXEL_HOST_UI_BEAR_BEAR_RIG_HPP

#include <cstdint>

#include "host/ui/bear/bear_preferences.hpp"

namespace micropixel::host_ui::bear {

inline constexpr std::uint64_t kSettingsHoldUs = 5000000ULL;
inline constexpr std::uint64_t kSettingsProgressDelayUs = 500000ULL;
inline constexpr float kHoldMoveCancelSquared = 400.0F;

enum class BearMood : std::uint8_t {
    kIdle,
    kListening,
    kCurious,
    kExcited,
    kDrowsy,
    kSleeping,
    kWaking,
};

enum class BearTouchRegion : std::uint8_t {
    kOutside,
    kLeftEye,
    kRightEye,
    kUpperBody,
    kLowerBody,
};

enum class BearTouchPhase : std::uint8_t {
    kDown,
    kMove,
    kUp,
    kCancel,
};

enum class BearSoundCue : std::uint8_t {
    kNone,
    kWake,
    kListen,
    kCurious,
    kExcited,
    kSleep,
};

struct BearVoiceVisualState final {
    bool active{};
    bool idle{true};
    bool listening{};
    bool speaking{};
    std::uint16_t level_per_mille{};
};

struct BearTouchOutcome final {
    bool request_voice_start{};
    BearSoundCue cue{BearSoundCue::kNone};
};

struct BearRenderSnapshot final {
    float center_x{};
    float center_y{};
    float base_radius{};
    float body_x{};
    float body_y{};
    float tilt{};
    float elapsed_sec{};
    // Canvas-space eye centers and local ellipse radii, with the left eye first.
    float eye_x[2]{};
    float eye_y[2]{};
    float eye_rx{};
    float eye_ry[2]{};
    float hold_progress{};
    float voice_ring_alpha{};
    BearMood mood{BearMood::kIdle};
};

namespace detail {
inline constexpr std::int32_t kLegacyViewportSize = 100;
}

class BearRig final {
   public:
    void Configure(std::int32_t width, std::int32_t height, std::uint64_t now_us);
    void ResetPose(std::uint64_t now_us);
    void OnResume(std::uint64_t now_us);
    void SetLastInteractionUs(std::uint64_t now_us) { last_interaction_us_ = now_us; }
    void ClearHold() { hold_candidate_ = false; }
    void CancelTouchAndHold();

    [[nodiscard]] BearTouchOutcome HandleTouch(BearTouchPhase phase, std::uint32_t touch_id, float x, float y,
                                               std::uint64_t now_us, const BearPreferences& preferences,
                                               const BearVoiceVisualState& voice, bool voice_available);
    void AdvanceSimulation(float dt, std::uint64_t now_us, const BearPreferences& preferences,
                           const BearVoiceVisualState& voice);
    [[nodiscard]] BearSoundCue SetMood(BearMood mood, std::uint64_t now_us, const BearPreferences& preferences);

    [[nodiscard]] bool ShouldEnterSettings(std::uint64_t now_us) const;
    [[nodiscard]] float HoldProgress(std::uint64_t now_us) const;
    [[nodiscard]] BearMood Mood() const { return mood_; }
    [[nodiscard]] BearRenderSnapshot Snapshot(std::uint64_t now_us) const;

    // Adapters for the existing Home and capsule event and render callbacks.
    void Reset();
    void SetMood(BearMood mood);
    void SetSpeechLevel(float level);
    void OnTap(float norm_x, float norm_y);
    void OnHold(float norm_x, float norm_y);
    void Step(float dt);
    [[nodiscard]] BearRenderSnapshot Pose() const { return Snapshot(last_simulation_us_); }

   private:
    struct Vector final {
        float x{};
        float y{};
    };

    struct Spring final {
        float x{};
        float velocity{};
        float target{};

        void Advance(float frequency, float damping, float dt);
    };

    [[nodiscard]] float MinimumDimension() const;
    [[nodiscard]] BearTouchRegion RegionAt(Vector point) const;
    [[nodiscard]] BearSoundCue SetTouchMood(BearMood mood, std::uint64_t now_us, const BearPreferences& preferences);
    [[nodiscard]] BearSoundCue ApplyBearTap(BearTouchRegion region, std::uint64_t now_us,
                                            const BearPreferences& preferences);

    Vector touch_{};
    Vector touch_origin_{};

    Spring center_x_{};
    Spring center_y_{};
    Spring tilt_{};
    Spring gaze_x_{};
    Spring gaze_y_{};
    Spring squash_{};
    Spring happiness_{};
    Spring blink_{};

    std::uint64_t started_us_{};
    std::uint64_t last_simulation_us_{};
    std::uint64_t next_blink_us_{};
    std::uint64_t blink_open_us_{};
    std::uint64_t wink_started_us_{};
    std::uint64_t last_interaction_us_{};
    std::uint64_t mood_since_us_{};
    std::uint64_t hold_started_us_{};
    std::uint32_t blink_sequence_{};
    std::uint32_t touch_id_{};
    std::uint32_t wink_eye_{};
    BearVoiceVisualState voice_{};
    bool wink_active_{};
    std::int32_t width_{};
    std::int32_t height_{};
    BearMood mood_{BearMood::kIdle};
    BearTouchRegion touch_region_{BearTouchRegion::kOutside};
    bool active_touch_{};
    bool touch_on_bear_{};
    bool hold_candidate_{};
};

}  // namespace micropixel::host_ui::bear

#endif
