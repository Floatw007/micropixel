#include "apps/bear/bear_pet_rig.hpp"

#include "sdk/math.hpp"

namespace bear {

namespace mp = micropixel;

#if !defined(MICROPIXEL_MODEL_TESTING)
namespace {

constexpr mp::Color kBackground = mp::Color::Rgb(247U, 245U, 240U);

}  // namespace
#endif

void StepSpring(Spring& spring, float frequency, float damping, float dt) {
    spring.velocity +=
        (-2.0F * damping * frequency * spring.velocity - frequency * frequency * (spring.x - spring.target)) * dt;
    spring.x += spring.velocity * dt;
}

const char* MoodName(Mood mood) {
    switch (mood) {
        case Mood::kIdle:
            return "idle";
        case Mood::kListening:
            return "listening";
        case Mood::kCurious:
            return "curious";
        case Mood::kExcited:
            return "excited";
        case Mood::kDrowsy:
            return "drowsy";
        case Mood::kSleeping:
            return "sleeping";
        case Mood::kWaking:
            return "waking";
    }
    return "unknown";
}

void BearPetRig::Configure(int32_t width, int32_t height, uint64_t now_us) {
    width_ = width;
    height_ = height;
    ResetPose(now_us);
}

void BearPetRig::ResetPose(uint64_t now_us) {
    const float middle_x = static_cast<float>(width_) * 0.5F;
    const float middle_y = static_cast<float>(height_) * 0.49F;
    center_x_ = {middle_x, 0.0F, middle_x};
    center_y_ = {middle_y, 0.0F, middle_y};
    tilt_ = {};
    gaze_x_ = {};
    gaze_y_ = {};
    squash_ = {1.0F, 0.0F, 1.0F};
    happiness_ = {};
    blink_ = {1.0F, 0.0F, 1.0F};
    started_us_ = now_us;
    last_frame_us_ = now_us;
    last_interaction_us_ = now_us;
    mood_since_us_ = now_us;
    next_blink_us_ = now_us + 2600000ULL;
    blink_open_us_ = 0U;
    wink_started_us_ = 0U;
    hold_started_us_ = 0U;
    blink_sequence_ = 0U;
    mood_ = Mood::kIdle;
    touch_region_ = TouchRegion::kOutside;
    active_touch_ = false;
    touch_on_bear_ = false;
    hold_candidate_ = false;
    InvalidateBuffers();
}

void BearPetRig::OnResume(uint64_t now_us) {
    last_frame_us_ = now_us;
    last_interaction_us_ = now_us;
    InvalidateBuffers();
}

void BearPetRig::InvalidateBuffers() {
    for (uint32_t index = 0U; index < kBufferCount; ++index) {
        buffer_ready_[index] = false;
        previous_[index] = {};
    }
}

void BearPetRig::CancelTouchAndHold() {
    hold_candidate_ = false;
    active_touch_ = false;
    touch_on_bear_ = false;
    touch_region_ = TouchRegion::kOutside;
}

float BearPetRig::AdvanceFrameClock(uint64_t now_us, uint64_t* elapsed_us) {
    const uint64_t elapsed_frame_us = now_us - last_frame_us_;
    last_frame_us_ = now_us;
    if (elapsed_us != nullptr) *elapsed_us = elapsed_frame_us;
    return mp::math::Clamp(static_cast<float>(elapsed_frame_us) / 1000000.0F, 1.0F / 240.0F, 0.05F);
}

bool BearPetRig::ShouldEnterSettings(uint64_t now_us) const {
    return hold_candidate_ && now_us - hold_started_us_ >= kSettingsHoldUs;
}

TouchRegion BearPetRig::RegionAt(Vector point) const {
    const float minimum = static_cast<float>(width_ < height_ ? width_ : height_);
    const float radius = minimum * 0.245F;
    const float local_x = point.x - center_x_.x;
    const float local_y = point.y - center_y_.x;
    for (uint32_t side = 0U; side < 2U; ++side) {
        const float eye_x = (side == 0U ? -0.27F : 0.27F) * radius;
        const float dx = (local_x - eye_x) / (radius * 0.22F);
        const float dy = (local_y + radius * 0.05F) / (radius * 0.20F);
        if (dx * dx + dy * dy < 1.0F) return side == 0U ? TouchRegion::kLeftEye : TouchRegion::kRightEye;
    }
    if (!HitBear(point)) return TouchRegion::kOutside;
    return local_y < 0.0F ? TouchRegion::kUpperBody : TouchRegion::kLowerBody;
}

bool BearPetRig::HitBear(Vector point) const {
    const float minimum = static_cast<float>(width_ < height_ ? width_ : height_);
    const float radius = minimum * 0.245F;
    const float dx = (point.x - center_x_.x) / radius;
    const float dy = (point.y - center_y_.x) / (radius * 0.92F);
    return dx * dx + dy * dy < 1.18F;
}

SoundCue BearPetRig::TouchCueForMood(Mood mood, const Preferences& preferences) {
    if (!PreferenceEnabled(preferences, kTouchSounds)) return SoundCue::kNone;
    switch (mood) {
        case Mood::kListening:
            return SoundCue::kListen;
        case Mood::kCurious:
            return SoundCue::kCurious;
        case Mood::kExcited:
            return SoundCue::kExcited;
        case Mood::kIdle:
        case Mood::kDrowsy:
        case Mood::kSleeping:
        case Mood::kWaking:
            break;
    }
    return SoundCue::kNone;
}

SoundCue BearPetRig::SetMood(Mood mood, uint64_t now_us, const Preferences& preferences) {
    if (mood_ == mood) return SoundCue::kNone;
    mood_ = mood;
    mood_since_us_ = now_us;
    SoundCue cue = SoundCue::kNone;
    switch (mood) {
        case Mood::kListening:
            happiness_.target = 0.25F;
            break;
        case Mood::kCurious:
            happiness_.target = 0.45F;
            break;
        case Mood::kExcited:
            happiness_.target = 1.0F;
            break;
        case Mood::kDrowsy:
        case Mood::kSleeping:
        case Mood::kIdle:
            happiness_.target = 0.0F;
            break;
        case Mood::kWaking:
            happiness_.target = 0.8F;
            blink_.target = 1.0F;
            blink_open_us_ = 0U;
            next_blink_us_ = now_us + 2200000ULL;
            center_y_.velocity -= static_cast<float>(height_) * 0.22F;
            if (PreferenceEnabled(preferences, kWakeCue)) cue = SoundCue::kWake;
            break;
    }
    return cue;
}

// Touch feedback follows only a real mood change: hold-to-settings, settling
// and voice-cancelling touches stay silent, and the same mood never retriggers.
SoundCue BearPetRig::SetTouchMood(Mood mood, uint64_t now_us, const Preferences& preferences) {
    const Mood previous = mood_;
    const SoundCue wake_cue = SetMood(mood, now_us, preferences);
    if (mood_ == previous) return SoundCue::kNone;
    return wake_cue != SoundCue::kNone ? wake_cue : TouchCueForMood(mood_, preferences);
}

SoundCue BearPetRig::WakeFromRest(uint64_t now_us, const Preferences& preferences) {
    if (mood_ != Mood::kSleeping && mood_ != Mood::kDrowsy) return SoundCue::kNone;
    return SetMood(Mood::kWaking, now_us, preferences);
}

SoundCue BearPetRig::ApplyBearTap(TouchRegion region, uint64_t now_us, const Preferences& preferences) {
    switch (region) {
        case TouchRegion::kLeftEye:
        case TouchRegion::kRightEye:
            wink_eye_ = region == TouchRegion::kLeftEye ? 0U : 1U;
            wink_started_us_ = now_us;
            return SetTouchMood(Mood::kExcited, now_us, preferences);
        case TouchRegion::kUpperBody: {
            const SoundCue cue = SetTouchMood(Mood::kExcited, now_us, preferences);
            center_y_.velocity -= static_cast<float>(height_) * 0.30F;
            squash_.velocity -= 0.55F;
            return cue;
        }
        case TouchRegion::kLowerBody: {
            const SoundCue cue = SetTouchMood(Mood::kExcited, now_us, preferences);
            center_y_.velocity -= static_cast<float>(height_) * 0.20F;
            tilt_.velocity += touch_.x < center_x_.x ? 1.1F : -1.1F;
            return cue;
        }
        case TouchRegion::kOutside:
            break;
    }
    return SoundCue::kNone;
}

TouchOutcome BearPetRig::HandleTouch(PetTouchPhase phase, uint32_t id, float x, float y, uint64_t now_us,
                                     const Preferences& preferences, const VoiceVisualState& voice,
                                     bool voice_available) {
    if (phase == PetTouchPhase::kDown && !active_touch_) {
        active_touch_ = true;
        touch_id_ = id;
        touch_ = {x, y};
        touch_origin_ = touch_;
        touch_region_ = RegionAt(touch_);
        touch_on_bear_ = touch_region_ != TouchRegion::kOutside;
        last_interaction_us_ = now_us;
        if (mood_ == Mood::kSleeping || mood_ == Mood::kDrowsy) {
            return {false, WakeFromRest(now_us, preferences)};
        }
        if (touch_on_bear_ && mood_ == Mood::kIdle && voice.idle) {
            hold_candidate_ = true;
            hold_started_us_ = now_us;
            return {};
        }
        if (touch_region_ == TouchRegion::kOutside) {
            if (voice_available) return {true, SoundCue::kNone};
            (void)SetMood(Mood::kDrowsy, now_us, preferences);
            return {};
        }
        return {false, ApplyBearTap(touch_region_, now_us, preferences)};
    }
    if (!active_touch_ || id != touch_id_) return {};
    if (phase == PetTouchPhase::kMove) {
        touch_ = {x, y};
        touch_region_ = RegionAt(touch_);
        touch_on_bear_ = touch_region_ != TouchRegion::kOutside;
        last_interaction_us_ = now_us;
        const float dx = touch_.x - touch_origin_.x;
        const float dy = touch_.y - touch_origin_.y;
        if (dx * dx + dy * dy > kHoldMoveCancelSquared) {
            hold_candidate_ = false;
            if (mood_ != Mood::kWaking && PreferenceEnabled(preferences, kCuriousReaction)) {
                return {false, SetTouchMood(Mood::kCurious, now_us, preferences)};
            }
        }
        return {};
    }
    if (phase == PetTouchPhase::kUp || phase == PetTouchPhase::kCancel) {
        const bool short_tap = hold_candidate_ && phase == PetTouchPhase::kUp;
        const TouchRegion released_region = touch_region_;
        hold_candidate_ = false;
        active_touch_ = false;
        touch_on_bear_ = false;
        touch_region_ = TouchRegion::kOutside;
        last_interaction_us_ = now_us;
        SoundCue cue = SoundCue::kNone;
        if (short_tap) cue = ApplyBearTap(released_region, now_us, preferences);
        if (!voice.active && (mood_ == Mood::kListening || mood_ == Mood::kCurious)) {
            (void)SetMood(Mood::kIdle, now_us, preferences);
        }
        return {false, cue};
    }
    return {};
}

SoundCue BearPetRig::HandleConfirmKey(uint64_t now_us, const Preferences& preferences) {
    last_interaction_us_ = now_us;
    const SoundCue cue = SetMood(mood_ == Mood::kSleeping ? Mood::kWaking : Mood::kExcited, now_us, preferences);
    center_y_.velocity -= static_cast<float>(height_) * 0.34F;
    return cue;
}

void BearPetRig::AdvanceSimulation(float dt, uint64_t now_us, const Preferences& preferences,
                                   const VoiceVisualState& voice) {
    const float elapsed = static_cast<float>(now_us - started_us_) / 1000000.0F;
    const float middle_x = static_cast<float>(width_) * 0.5F;
    const float middle_y = static_cast<float>(height_) * 0.49F;
    const float minimum = static_cast<float>(width_ < height_ ? width_ : height_);

    const float animation_scale = AnimationScale(preferences);
    if (active_touch_) {
        const float dx = touch_.x - middle_x;
        const float dy = touch_.y - middle_y;
        center_x_.target = middle_x + mp::math::Clamp(dx * 0.075F, -minimum * 0.075F, minimum * 0.075F);
        center_y_.target = middle_y + mp::math::Clamp(dy * 0.045F, -minimum * 0.045F, minimum * 0.045F);
        tilt_.target = mp::math::Clamp(dx / static_cast<float>(width_) * 0.34F, -0.16F, 0.16F);
        gaze_x_.target = mp::math::Clamp(dx * 0.085F, -minimum * 0.033F, minimum * 0.033F);
        gaze_y_.target = mp::math::Clamp(dy * 0.055F, -minimum * 0.020F, minimum * 0.020F);
        squash_.target = touch_on_bear_ ? 0.965F : 1.0F;
    } else {
        center_x_.target = middle_x + mp::math::Sin(elapsed * 0.43F) * minimum * 0.008F * animation_scale;
        center_y_.target = middle_y + mp::math::Sin(elapsed * 0.81F) * minimum * 0.006F * animation_scale;
        tilt_.target = mp::math::Sin(elapsed * 0.37F) * 0.025F * animation_scale;
        gaze_x_.target = mp::math::Sin(elapsed * 0.61F) * minimum * 0.014F * animation_scale;
        gaze_y_.target = mp::math::Sin(elapsed * 0.83F) * minimum * 0.008F * animation_scale;
        squash_.target = 1.0F + mp::math::Sin(elapsed * 1.65F) * 0.010F * animation_scale;
    }

    if (!active_touch_) {
        if (!voice.active && mood_ == Mood::kExcited && now_us - mood_since_us_ >= 1200000ULL) {
            (void)SetMood(Mood::kIdle, now_us, preferences);
        } else if (mood_ == Mood::kWaking && now_us - mood_since_us_ >= 1500000ULL) {
            (void)SetMood(Mood::kIdle, now_us, preferences);
        } else if (mood_ == Mood::kIdle && now_us - last_interaction_us_ >=
                                               static_cast<uint64_t>(preferences.idle_timeout_seconds) * 1000000ULL) {
            (void)SetMood(Mood::kDrowsy, now_us, preferences);
        } else if (mood_ == Mood::kDrowsy &&
                   now_us - last_interaction_us_ >=
                       static_cast<uint64_t>(preferences.idle_timeout_seconds + 20U) * 1000000ULL) {
            (void)SetMood(Mood::kSleeping, now_us, preferences);
        }
    }

    const float mood_time = static_cast<float>(now_us - mood_since_us_) / 1000000.0F;
    if (mood_ == Mood::kExcited) {
        const float amplitude = voice.speaking ? 0.007F : 0.018F;
        squash_.target = 0.985F + mp::math::Sin(mood_time * 5.0F) * amplitude;
    } else if (mood_ == Mood::kCurious && active_touch_) {
        tilt_.target += mp::math::Sin(mood_time * 2.5F) * 0.035F;
    } else if (mood_ == Mood::kDrowsy) {
        center_y_.target = middle_y + minimum * 0.030F;
        tilt_.target = 0.075F;
        gaze_x_.target = 0.0F;
        gaze_y_.target = minimum * 0.010F;
        squash_.target = 0.99F;
    } else if (mood_ == Mood::kSleeping) {
        center_y_.target = middle_y + minimum * 0.045F + mp::math::Sin(mood_time * 0.65F) * minimum * 0.006F;
        tilt_.target = 0.105F;
        gaze_x_.target = 0.0F;
        gaze_y_.target = 0.0F;
        squash_.target = 0.985F + mp::math::Sin(mood_time * 0.65F) * 0.012F;
    } else if (mood_ == Mood::kWaking) {
        const float jump = mp::math::Sin(mp::math::Clamp(mood_time / 1.5F, 0.0F, 1.0F) * mp::math::kPi);
        center_y_.target = middle_y - jump * minimum * 0.035F;
        tilt_.target = mp::math::Sin(mood_time * 8.0F) * 0.045F * mp::math::Clamp(1.0F - mood_time / 1.5F, 0.0F, 1.0F);
    }
    if (voice.listening || voice.speaking) {
        squash_.target += static_cast<float>(voice.level_per_mille) / 1000.0F * 0.012F;
    }

    if (mood_ == Mood::kSleeping) {
        blink_.target = 0.035F;
        blink_open_us_ = 0U;
    } else if (mood_ == Mood::kDrowsy) {
        blink_.target = 0.34F;
        blink_open_us_ = 0U;
    } else {
        if (now_us >= next_blink_us_) {
            blink_.target = 0.035F;
            blink_open_us_ = now_us + 105000ULL;
            const uint64_t variation = (blink_sequence_++ % 3U) * 620000ULL;
            next_blink_us_ = now_us + 2700000ULL + variation;
        }
        if (blink_open_us_ != 0U && now_us >= blink_open_us_) {
            blink_.target = 1.0F;
            blink_open_us_ = 0U;
        }
    }

    uint32_t steps = static_cast<uint32_t>(dt * 120.0F) + 1U;
    if (steps > 6U) steps = 6U;
    const float step = dt / static_cast<float>(steps);
    for (uint32_t index = 0U; index < steps; ++index) {
        StepSpring(center_x_, 5.2F, 0.82F, step);
        StepSpring(center_y_, 5.2F, 0.78F, step);
        StepSpring(tilt_, 7.0F, 0.72F, step);
        StepSpring(gaze_x_, 11.0F, 0.75F, step);
        StepSpring(gaze_y_, 11.0F, 0.75F, step);
        StepSpring(squash_, 11.0F, 0.68F, step);
        StepSpring(happiness_, 7.0F, 0.72F, step);
        StepSpring(blink_, 22.0F, 0.82F, step);
    }
}

Vector BearPetRig::Transform(float local_x, float local_y) const {
    const float cosine = mp::math::Cos(tilt_.x);
    const float sine = mp::math::Sin(tilt_.x);
    return {center_x_.x + local_x * cosine - local_y * sine, center_y_.x + local_x * sine + local_y * cosine};
}

void BearPetRig::BuildOval(Vector* inner, Vector* outer, uint32_t count, Vector center, float radius_x, float radius_y,
                           float rotation, float fringe) {
    const float cosine = mp::math::Cos(rotation);
    const float sine = mp::math::Sin(rotation);
    for (uint32_t index = 0U; index < count; ++index) {
        const float angle = mp::math::kTwoPi * static_cast<float>(index) / static_cast<float>(count);
        const float local_x = mp::math::Cos(angle) * radius_x;
        const float local_y = mp::math::Sin(angle) * radius_y;
        const float dx = local_x * cosine - local_y * sine;
        const float dy = local_x * sine + local_y * cosine;
        inner[index] = {center.x + dx, center.y + dy};
        const float length = mp::math::Sqrt(dx * dx + dy * dy);
        const float scale = length > 0.0F ? (length + fringe) / length : 1.0F;
        outer[index] = {center.x + dx * scale, center.y + dy * scale};
    }
}

void BearPetRig::BuildGeometry(uint64_t now_us, bool settings_open) {
    if (settings_open) {
        current_bounds_ = {0, 0, width_, height_};
        return;
    }
    const float minimum = static_cast<float>(width_ < height_ ? width_ : height_);
    const float base = minimum * 0.245F;
    const float elapsed = static_cast<float>(now_us - started_us_) / 1000000.0F;
    center_ = {center_x_.x, center_y_.x};

    const float body_x = base * (1.0F + happiness_.x * 0.055F);
    const float body_y = base * (1.0F - happiness_.x * 0.025F) * squash_.x;
    for (uint32_t index = 0U; index < kBodyVertices; ++index) {
        const float angle = mp::math::kTwoPi * static_cast<float>(index) / static_cast<float>(kBodyVertices);
        const float ripple = 1.0F + mp::math::Sin(angle * 3.0F + elapsed * 0.72F) * 0.008F +
                             mp::math::Sin(angle * 5.0F - elapsed * 0.53F) * 0.004F;
        const float local_x = mp::math::Cos(angle) * body_x * ripple;
        const float local_y = mp::math::Sin(angle) * body_y * ripple;
        body_[index] = Transform(local_x, local_y);
        const float dx = body_[index].x - center_.x;
        const float dy = body_[index].y - center_.y;
        const float length = mp::math::Sqrt(dx * dx + dy * dy);
        const float scale = length > 0.0F ? (length + 1.35F) / length : 1.0F;
        body_outer_[index] = {center_.x + dx * scale, center_.y + dy * scale};
    }

    if (wink_started_us_ != 0U && now_us - wink_started_us_ >= 360000ULL) wink_started_us_ = 0U;
    for (uint32_t side = 0U; side < 2U; ++side) {
        const float sign = side == 0U ? -1.0F : 1.0F;
        eye_center_[side] = Transform(sign * base * 0.27F + gaze_x_.x, -base * 0.05F + gaze_y_.x);
        const float eye_scale = 1.0F + happiness_.x * 0.16F;
        float wink = 1.0F;
        if (wink_started_us_ != 0U && side == wink_eye_) {
            const float progress = static_cast<float>(now_us - wink_started_us_) / 360000.0F;
            const float distance = progress < 0.42F ? 1.0F - progress / 0.42F : (progress - 0.42F) / 0.58F;
            wink = 0.035F + mp::math::Clamp(distance, 0.0F, 1.0F) * 0.965F;
        }
        BuildOval(eye_[side], eye_outer_[side], kEyeVertices, eye_center_[side], base * 0.155F * eye_scale,
                  base * 0.135F * mp::math::Clamp(blink_.x * wink, 0.035F, 1.10F) * eye_scale, tilt_.x);
    }

    const int32_t margin = static_cast<int32_t>(base * 1.12F + 6.0F);
    current_bounds_ = {static_cast<int32_t>(center_.x) - margin, static_cast<int32_t>(center_.y) - margin,
                       margin * 2 + 1, margin * 2 + 1};
    current_bounds_ = current_bounds_.intersection({0, 0, width_, height_});
}

void BearPetRig::MarkSettingsBufferDrawn(uint32_t buffer) {
    previous_[buffer] = {0, 0, width_, height_};
    buffer_ready_[buffer] = true;
}

#if !defined(MICROPIXEL_MODEL_TESTING)

bool BearPetRig::DrawPet(mp::RasterDrawList& list, uint32_t buffer, uint64_t now_us) {
    list.SetPalette(kPaletteSlot);
    const mp::Rect clear =
        buffer_ready_[buffer] ? previous_[buffer].united(current_bounds_) : mp::Rect{0, 0, width_, height_};
    if (!list.FillRect(clear, kBackground)) return false;

    if (!DrawShape(list, center_, body_, body_outer_, kBodyVertices, kBodyColor)) return false;
    for (uint32_t side = 0U; side < 2U; ++side) {
        if (!DrawShape(list, eye_center_[side], eye_[side], eye_outer_[side], kEyeVertices, kEyeColor)) {
            return false;
        }
    }
    if (hold_candidate_) {
        if (now_us - hold_started_us_ >= kSettingsProgressDelayUs && !DrawHoldProgress(list, now_us)) return false;
    }
    previous_[buffer] = current_bounds_;
    buffer_ready_[buffer] = true;
    return true;
}

bool BearPetRig::DrawHoldProgress(mp::RasterDrawList& list, uint64_t now_us) {
    constexpr uint32_t kSegments = 48U;
    const uint64_t elapsed = now_us > hold_started_us_ ? now_us - hold_started_us_ : 0U;
    const uint64_t visible = elapsed > kSettingsProgressDelayUs ? elapsed - kSettingsProgressDelayUs : 0U;
    const uint64_t duration = kSettingsHoldUs - kSettingsProgressDelayUs;
    uint32_t count = static_cast<uint32_t>(visible * kSegments / duration);
    if (count > kSegments) count = kSegments;
    const float minimum = static_cast<float>(width_ < height_ ? width_ : height_);
    const float inner = minimum * 0.245F + 12.0F;
    const float outer = inner + 6.0F;
    for (uint32_t index = 0U; index < count; ++index) {
        const float first =
            -mp::math::kPi * 0.5F + mp::math::kTwoPi * static_cast<float>(index) / static_cast<float>(kSegments);
        const float second =
            -mp::math::kPi * 0.5F + mp::math::kTwoPi * static_cast<float>(index + 1U) / static_cast<float>(kSegments);
        const mp::RasterVertex quad[4] = {
            mp::RasterVertex::At(center_.x + mp::math::Cos(first) * inner, center_.y + mp::math::Sin(first) * inner,
                                 0.0F, 0.0F, kPaletteRows - 1U),
            mp::RasterVertex::At(center_.x + mp::math::Cos(second) * inner, center_.y + mp::math::Sin(second) * inner,
                                 0.0F, 0.0F, kPaletteRows - 1U),
            mp::RasterVertex::At(center_.x + mp::math::Cos(second) * outer, center_.y + mp::math::Sin(second) * outer,
                                 0.0F, 0.0F, kPaletteRows - 1U),
            mp::RasterVertex::At(center_.x + mp::math::Cos(first) * outer, center_.y + mp::math::Sin(first) * outer,
                                 0.0F, 0.0F, kPaletteRows - 1U),
        };
        if (!list.FlatQuad(quad, kHoldColor)) return false;
    }
    return true;
}

bool BearPetRig::DrawShape(mp::RasterDrawList& list, Vector center, const Vector* inner, const Vector* outer,
                           uint32_t count, uint8_t color) {
    for (uint32_t index = 0U; index < count; ++index) {
        const uint32_t next = (index + 1U) % count;
        const mp::RasterVertex triangle[3] = {
            mp::RasterVertex::At(center.x, center.y, 0.0F, 0.0F, kPaletteRows - 1U),
            mp::RasterVertex::At(inner[index].x, inner[index].y, 0.0F, 0.0F, kPaletteRows - 1U),
            mp::RasterVertex::At(inner[next].x, inner[next].y, 0.0F, 0.0F, kPaletteRows - 1U),
        };
        if (!list.FlatTriangle(triangle, color)) return false;
    }
    for (uint32_t index = 0U; index < count; ++index) {
        const uint32_t next = (index + 1U) % count;
        const mp::RasterVertex fringe[4] = {
            mp::RasterVertex::At(inner[index].x, inner[index].y, 0.0F, 0.0F, kPaletteRows - 1U),
            mp::RasterVertex::At(inner[next].x, inner[next].y, 0.0F, 0.0F, kPaletteRows - 1U),
            mp::RasterVertex::At(outer[next].x, outer[next].y, 0.0F, 0.0F, 0U),
            mp::RasterVertex::At(outer[index].x, outer[index].y, 0.0F, 0.0F, 0U),
        };
        if (!list.FlatQuad(fringe, color)) return false;
    }
    return true;
}

#endif

}  // namespace bear
