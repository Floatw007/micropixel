#ifndef MICROPIXEL_BEAR_PET_RIG_HPP
#define MICROPIXEL_BEAR_PET_RIG_HPP

#include <stdint.h>

#include "apps/bear/bear_preferences.hpp"
#include "sdk/geometry.hpp"

#if !defined(MICROPIXEL_MODEL_TESTING)
#include "sdk/resources.hpp"
#endif

namespace bear {

inline constexpr uint32_t kPaletteRows = 32U;
inline constexpr uint8_t kPaletteSlot = 0U;
inline constexpr uint32_t kBufferCount = 2U;
inline constexpr uint32_t kBodyVertices = 96U;
inline constexpr uint32_t kEyeVertices = 48U;
inline constexpr uint64_t kSettingsHoldUs = 5000000ULL;
inline constexpr uint64_t kSettingsProgressDelayUs = 500000ULL;
inline constexpr float kHoldMoveCancelSquared = 400.0F;

inline constexpr uint8_t kBodyColor = 1U;
inline constexpr uint8_t kEyeColor = 2U;
inline constexpr uint8_t kHoldColor = 3U;

struct Vector final {
    float x{};
    float y{};
};

struct Spring final {
    float x{};
    float velocity{};
    float target{};
};

enum class Mood : uint8_t {
    kIdle,
    kListening,
    kCurious,
    kExcited,
    kDrowsy,
    kSleeping,
    kWaking,
};

enum class TouchRegion : uint8_t {
    kOutside,
    kLeftEye,
    kRightEye,
    kUpperBody,
    kLowerBody,
};

enum class PetTouchPhase : uint8_t {
    kDown,
    kMove,
    kUp,
    kCancel,
};

enum class SoundCue : uint8_t {
    kNone,
    kWake,
    kListen,
    kCurious,
    kExcited,
};

struct VoiceVisualState final {
    bool active{};
    bool idle{true};
    bool listening{};
    bool speaking{};
    uint16_t level_per_mille{};
};

struct TouchOutcome final {
    bool request_voice_start{};
    SoundCue cue{SoundCue::kNone};
};

void StepSpring(Spring& spring, float frequency, float damping, float dt);
[[nodiscard]] const char* MoodName(Mood mood);

class BearPetRig final {
   public:
    void Configure(int32_t width, int32_t height, uint64_t now_us);
    void ResetPose(uint64_t now_us);
    void OnResume(uint64_t now_us);
    void InvalidateBuffers();
    void SetLastInteractionUs(uint64_t now_us) { last_interaction_us_ = now_us; }
    void ClearHold() { hold_candidate_ = false; }
    void CancelTouchAndHold();

    [[nodiscard]] float AdvanceFrameClock(uint64_t now_us, uint64_t* elapsed_us = nullptr);
    [[nodiscard]] bool ShouldEnterSettings(uint64_t now_us) const;
    void AdvanceSimulation(float dt, uint64_t now_us, const Preferences& preferences, const VoiceVisualState& voice);
    void BuildGeometry(uint64_t now_us, bool settings_open);

    [[nodiscard]] TouchOutcome HandleTouch(PetTouchPhase phase, uint32_t id, float x, float y, uint64_t now_us,
                                           const Preferences& preferences, const VoiceVisualState& voice,
                                           bool voice_available);
    [[nodiscard]] SoundCue HandleConfirmKey(uint64_t now_us, const Preferences& preferences);

    [[nodiscard]] TouchRegion RegionAt(Vector point) const;
    [[nodiscard]] bool HitBear(Vector point) const;
    [[nodiscard]] SoundCue SetMood(Mood mood, uint64_t now_us, const Preferences& preferences);
    [[nodiscard]] SoundCue SetTouchMood(Mood mood, uint64_t now_us, const Preferences& preferences);
    [[nodiscard]] SoundCue WakeFromRest(uint64_t now_us, const Preferences& preferences);
    [[nodiscard]] SoundCue ApplyBearTap(TouchRegion region, uint64_t now_us, const Preferences& preferences);

    void MarkSettingsBufferDrawn(uint32_t buffer);

#if !defined(MICROPIXEL_MODEL_TESTING)
    [[nodiscard]] bool DrawPet(micropixel::RasterDrawList& list, uint32_t buffer, uint64_t now_us);
#endif

    [[nodiscard]] Mood mood() const { return mood_; }
    [[nodiscard]] uint64_t mood_since_us() const { return mood_since_us_; }
    [[nodiscard]] uint64_t last_interaction_us() const { return last_interaction_us_; }
    [[nodiscard]] bool hold_candidate() const { return hold_candidate_; }
    [[nodiscard]] bool active_touch() const { return active_touch_; }
    [[nodiscard]] uint32_t wink_eye() const { return wink_eye_; }
    [[nodiscard]] int32_t width() const { return width_; }
    [[nodiscard]] int32_t height() const { return height_; }
    [[nodiscard]] float center_x() const { return center_x_.x; }
    [[nodiscard]] float center_y() const { return center_y_.x; }

   private:
    [[nodiscard]] Vector Transform(float local_x, float local_y) const;
    void BuildOval(Vector* inner, Vector* outer, uint32_t count, Vector center, float radius_x, float radius_y,
                   float rotation, float fringe = 1.25F);
    [[nodiscard]] static SoundCue TouchCueForMood(Mood mood, const Preferences& preferences);

#if !defined(MICROPIXEL_MODEL_TESTING)
    [[nodiscard]] bool DrawHoldProgress(micropixel::RasterDrawList& list, uint64_t now_us);
    [[nodiscard]] bool DrawShape(micropixel::RasterDrawList& list, Vector center, const Vector* inner,
                                 const Vector* outer, uint32_t count, uint8_t color);
#endif

    Vector body_[kBodyVertices]{};
    Vector body_outer_[kBodyVertices]{};
    Vector eye_[2][kEyeVertices]{};
    Vector eye_outer_[2][kEyeVertices]{};

    Vector center_{};
    Vector eye_center_[2]{};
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

    micropixel::Rect previous_[kBufferCount]{};
    bool buffer_ready_[kBufferCount]{};
    micropixel::Rect current_bounds_{};

    uint64_t started_us_{};
    uint64_t last_frame_us_{};
    uint64_t next_blink_us_{};
    uint64_t blink_open_us_{};
    uint64_t wink_started_us_{};
    uint64_t last_interaction_us_{};
    uint64_t mood_since_us_{};
    uint64_t hold_started_us_{};
    uint32_t blink_sequence_{};
    uint32_t touch_id_{};
    uint32_t wink_eye_{};
    int32_t width_{};
    int32_t height_{};
    Mood mood_{Mood::kIdle};
    TouchRegion touch_region_{TouchRegion::kOutside};
    bool active_touch_{};
    bool touch_on_bear_{};
    bool hold_candidate_{};
};

}  // namespace bear

#endif
