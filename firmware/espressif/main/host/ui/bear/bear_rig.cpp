#include "host/ui/bear/bear_rig.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace micropixel::host_ui::bear {
namespace {

std::uint64_t ElapsedUs(std::uint64_t now_us, std::uint64_t since_us) {
    return now_us >= since_us ? now_us - since_us : 0U;
}

BearSoundCue TouchCueForMood(BearMood mood, const BearPreferences& preferences) {
    if (!BearPreferenceEnabled(preferences, kTouchSounds)) return BearSoundCue::kNone;
    switch (mood) {
        case BearMood::kListening:
            return BearSoundCue::kListen;
        case BearMood::kCurious:
            return BearSoundCue::kCurious;
        case BearMood::kExcited:
            return BearSoundCue::kExcited;
        case BearMood::kIdle:
        case BearMood::kDrowsy:
        case BearMood::kSleeping:
        case BearMood::kWaking:
            break;
    }
    return BearSoundCue::kNone;
}

}  // namespace

void BearRig::Spring::Advance(float frequency, float damping, float dt) {
    velocity += (-2.0F * damping * frequency * velocity - frequency * frequency * (x - target)) * dt;
    x += velocity * dt;
}

float BearRig::MinimumDimension() const {
    return static_cast<float>(std::max<std::int32_t>(0, std::min(width_, height_)));
}

void BearRig::Configure(std::int32_t width, std::int32_t height, std::uint64_t now_us) {
    width_ = width;
    height_ = height;
    ResetPose(now_us);
}

void BearRig::ResetPose(std::uint64_t now_us) {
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
    last_simulation_us_ = now_us;
    last_interaction_us_ = now_us;
    mood_since_us_ = now_us;
    next_blink_us_ = now_us + 2600000ULL;
    blink_open_us_ = 0U;
    wink_started_us_ = 0U;
    wink_active_ = false;
    voice_ = {};
    hold_started_us_ = 0U;
    blink_sequence_ = 0U;
    mood_ = BearMood::kIdle;
    touch_region_ = BearTouchRegion::kOutside;
    active_touch_ = false;
    touch_on_bear_ = false;
    hold_candidate_ = false;
}

void BearRig::OnResume(std::uint64_t now_us) {
    last_simulation_us_ = now_us;
    last_interaction_us_ = now_us;
}

void BearRig::CancelTouchAndHold() {
    hold_candidate_ = false;
    active_touch_ = false;
    touch_on_bear_ = false;
    touch_region_ = BearTouchRegion::kOutside;
}

bool BearRig::ShouldEnterSettings(std::uint64_t now_us) const {
    return hold_candidate_ && ElapsedUs(now_us, hold_started_us_) >= kSettingsHoldUs;
}

BearTouchRegion BearRig::RegionAt(Vector point) const {
    const float radius = MinimumDimension() * 0.245F;
    if (radius <= 0.0F) return BearTouchRegion::kOutside;
    const float local_x = point.x - center_x_.x;
    const float local_y = point.y - center_y_.x;
    for (std::uint32_t side = 0U; side < 2U; ++side) {
        const float eye_x = (side == 0U ? -0.27F : 0.27F) * radius;
        const float dx = (local_x - eye_x) / (radius * 0.22F);
        const float dy = (local_y + radius * 0.05F) / (radius * 0.20F);
        if (dx * dx + dy * dy < 1.0F) return side == 0U ? BearTouchRegion::kLeftEye : BearTouchRegion::kRightEye;
    }
    const float dx = local_x / radius;
    const float dy = local_y / (radius * 0.92F);
    if (dx * dx + dy * dy >= 1.18F) return BearTouchRegion::kOutside;
    return local_y < 0.0F ? BearTouchRegion::kUpperBody : BearTouchRegion::kLowerBody;
}

BearSoundCue BearRig::SetMood(BearMood mood, std::uint64_t now_us, const BearPreferences& preferences) {
    if (mood_ == mood) return BearSoundCue::kNone;
    mood_ = mood;
    mood_since_us_ = now_us;
    BearSoundCue cue = BearSoundCue::kNone;
    switch (mood) {
        case BearMood::kListening:
            happiness_.target = 0.25F;
            break;
        case BearMood::kCurious:
            happiness_.target = 0.45F;
            break;
        case BearMood::kExcited:
            happiness_.target = 1.0F;
            break;
        case BearMood::kDrowsy:
        case BearMood::kSleeping:
        case BearMood::kIdle:
            happiness_.target = 0.0F;
            break;
        case BearMood::kWaking:
            happiness_.target = 0.8F;
            blink_.target = 1.0F;
            blink_open_us_ = 0U;
            next_blink_us_ = now_us + 2200000ULL;
            center_y_.velocity -= static_cast<float>(height_) * 0.22F;
            if (BearPreferenceEnabled(preferences, kWakeCue)) cue = BearSoundCue::kWake;
            break;
    }
    return cue;
}

// Touch feedback follows only a real mood change: hold-to-settings, settling
// and voice-cancelling touches stay silent, and the same mood never retriggers.
BearSoundCue BearRig::SetTouchMood(BearMood mood, std::uint64_t now_us, const BearPreferences& preferences) {
    const BearMood previous = mood_;
    const BearSoundCue wake_cue = SetMood(mood, now_us, preferences);
    if (mood_ == previous) return BearSoundCue::kNone;
    return wake_cue != BearSoundCue::kNone ? wake_cue : TouchCueForMood(mood_, preferences);
}

BearSoundCue BearRig::ApplyBearTap(BearTouchRegion region, std::uint64_t now_us, const BearPreferences& preferences) {
    switch (region) {
        case BearTouchRegion::kLeftEye:
        case BearTouchRegion::kRightEye:
            wink_eye_ = region == BearTouchRegion::kLeftEye ? 0U : 1U;
            wink_started_us_ = now_us;
            wink_active_ = true;
            return SetTouchMood(BearMood::kExcited, now_us, preferences);
        case BearTouchRegion::kUpperBody: {
            const BearSoundCue cue = SetTouchMood(BearMood::kExcited, now_us, preferences);
            center_y_.velocity -= static_cast<float>(height_) * 0.30F;
            squash_.velocity -= 0.55F;
            return cue;
        }
        case BearTouchRegion::kLowerBody: {
            const BearSoundCue cue = SetTouchMood(BearMood::kExcited, now_us, preferences);
            center_y_.velocity -= static_cast<float>(height_) * 0.20F;
            tilt_.velocity += touch_.x < center_x_.x ? 1.1F : -1.1F;
            return cue;
        }
        case BearTouchRegion::kOutside:
            break;
    }
    return BearSoundCue::kNone;
}

BearTouchOutcome BearRig::HandleTouch(BearTouchPhase phase, std::uint32_t id, float x, float y, std::uint64_t now_us,
                                      const BearPreferences& preferences, const BearVoiceVisualState& voice,
                                      bool voice_available) {
    if ((phase == BearTouchPhase::kDown || phase == BearTouchPhase::kMove) && (!std::isfinite(x) || !std::isfinite(y)))
        return {};
    if (phase == BearTouchPhase::kDown && !active_touch_) {
        active_touch_ = true;
        touch_id_ = id;
        touch_ = {x, y};
        touch_origin_ = touch_;
        touch_region_ = RegionAt(touch_);
        touch_on_bear_ = touch_region_ != BearTouchRegion::kOutside;
        last_interaction_us_ = now_us;
        if (mood_ == BearMood::kSleeping || mood_ == BearMood::kDrowsy) {
            return {false, SetMood(BearMood::kWaking, now_us, preferences)};
        }
        if (touch_on_bear_ && mood_ == BearMood::kIdle && voice.idle) {
            hold_candidate_ = true;
            hold_started_us_ = now_us;
            return {};
        }
        if (touch_region_ == BearTouchRegion::kOutside) {
            if (voice_available) return {true, BearSoundCue::kNone};
            (void)SetMood(BearMood::kDrowsy, now_us, preferences);
            return {};
        }
        return {false, ApplyBearTap(touch_region_, now_us, preferences)};
    }
    if (!active_touch_ || id != touch_id_) return {};
    if (phase == BearTouchPhase::kMove) {
        touch_ = {x, y};
        touch_region_ = RegionAt(touch_);
        touch_on_bear_ = touch_region_ != BearTouchRegion::kOutside;
        last_interaction_us_ = now_us;
        const float dx = touch_.x - touch_origin_.x;
        const float dy = touch_.y - touch_origin_.y;
        if (dx * dx + dy * dy > kHoldMoveCancelSquared) {
            hold_candidate_ = false;
            if (mood_ != BearMood::kWaking && BearPreferenceEnabled(preferences, kCuriousReaction)) {
                return {false, SetTouchMood(BearMood::kCurious, now_us, preferences)};
            }
        }
        return {};
    }
    if (phase == BearTouchPhase::kUp || phase == BearTouchPhase::kCancel) {
        const bool short_tap = hold_candidate_ && phase == BearTouchPhase::kUp;
        const BearTouchRegion released_region = touch_region_;
        hold_candidate_ = false;
        active_touch_ = false;
        touch_on_bear_ = false;
        touch_region_ = BearTouchRegion::kOutside;
        last_interaction_us_ = now_us;
        BearSoundCue cue = BearSoundCue::kNone;
        if (short_tap) cue = ApplyBearTap(released_region, now_us, preferences);
        if (!voice.active && (mood_ == BearMood::kListening || mood_ == BearMood::kCurious)) {
            (void)SetMood(BearMood::kIdle, now_us, preferences);
        }
        return {false, cue};
    }
    return {};
}

void BearRig::AdvanceSimulation(float dt, std::uint64_t now_us, const BearPreferences& preferences,
                                const BearVoiceVisualState& voice) {
    if (!std::isfinite(dt) || dt <= 0.0F || width_ <= 0 || height_ <= 0) return;
    dt = std::min(dt, 0.05F);
    last_simulation_us_ = now_us;
    voice_ = voice;

    const float elapsed = static_cast<float>(ElapsedUs(now_us, started_us_)) / 1000000.0F;
    const float middle_x = static_cast<float>(width_) * 0.5F;
    const float middle_y = static_cast<float>(height_) * 0.49F;
    const float minimum = MinimumDimension();

    const float animation_scale = AnimationScale(preferences);
    if (active_touch_) {
        const float dx = touch_.x - middle_x;
        const float dy = touch_.y - middle_y;
        center_x_.target = middle_x + std::clamp(dx * 0.075F, -minimum * 0.075F, minimum * 0.075F);
        center_y_.target = middle_y + std::clamp(dy * 0.045F, -minimum * 0.045F, minimum * 0.045F);
        tilt_.target = std::clamp(dx / static_cast<float>(width_) * 0.34F, -0.16F, 0.16F);
        gaze_x_.target = std::clamp(dx * 0.085F, -minimum * 0.033F, minimum * 0.033F);
        gaze_y_.target = std::clamp(dy * 0.055F, -minimum * 0.020F, minimum * 0.020F);
        squash_.target = touch_on_bear_ ? 0.965F : 1.0F;
    } else {
        center_x_.target = middle_x + std::sin(elapsed * 0.43F) * minimum * 0.008F * animation_scale;
        center_y_.target = middle_y + std::sin(elapsed * 0.81F) * minimum * 0.006F * animation_scale;
        tilt_.target = std::sin(elapsed * 0.37F) * 0.025F * animation_scale;
        gaze_x_.target = std::sin(elapsed * 0.61F) * minimum * 0.014F * animation_scale;
        gaze_y_.target = std::sin(elapsed * 0.83F) * minimum * 0.008F * animation_scale;
        squash_.target = 1.0F + std::sin(elapsed * 1.65F) * 0.010F * animation_scale;
    }

    if (!active_touch_) {
        if (!voice.active && mood_ == BearMood::kExcited && ElapsedUs(now_us, mood_since_us_) >= 1200000ULL) {
            (void)SetMood(BearMood::kIdle, now_us, preferences);
        } else if (mood_ == BearMood::kWaking && ElapsedUs(now_us, mood_since_us_) >= 1500000ULL) {
            (void)SetMood(BearMood::kIdle, now_us, preferences);
        } else if (mood_ == BearMood::kIdle &&
                   ElapsedUs(now_us, last_interaction_us_) >=
                       static_cast<std::uint64_t>(preferences.idle_timeout_seconds) * 1000000ULL) {
            (void)SetMood(BearMood::kDrowsy, now_us, preferences);
        } else if (mood_ == BearMood::kDrowsy &&
                   ElapsedUs(now_us, last_interaction_us_) >=
                       static_cast<std::uint64_t>(preferences.idle_timeout_seconds + 20U) * 1000000ULL) {
            (void)SetMood(BearMood::kSleeping, now_us, preferences);
        }
    }

    const float mood_time = static_cast<float>(ElapsedUs(now_us, mood_since_us_)) / 1000000.0F;
    if (mood_ == BearMood::kExcited) {
        const float amplitude = voice.speaking ? 0.007F : 0.018F;
        squash_.target = 0.985F + std::sin(mood_time * 5.0F) * amplitude;
    } else if (mood_ == BearMood::kCurious && active_touch_) {
        tilt_.target += std::sin(mood_time * 2.5F) * 0.035F;
    } else if (mood_ == BearMood::kDrowsy) {
        center_y_.target = middle_y + minimum * 0.030F;
        tilt_.target = 0.075F;
        gaze_x_.target = 0.0F;
        gaze_y_.target = minimum * 0.010F;
        squash_.target = 0.99F;
    } else if (mood_ == BearMood::kSleeping) {
        center_y_.target = middle_y + minimum * 0.045F + std::sin(mood_time * 0.65F) * minimum * 0.006F;
        tilt_.target = 0.105F;
        gaze_x_.target = 0.0F;
        gaze_y_.target = 0.0F;
        squash_.target = 0.985F + std::sin(mood_time * 0.65F) * 0.012F;
    } else if (mood_ == BearMood::kWaking) {
        const float jump = std::sin(std::clamp(mood_time / 1.5F, 0.0F, 1.0F) * std::numbers::pi_v<float>);
        center_y_.target = middle_y - jump * minimum * 0.035F;
        tilt_.target = std::sin(mood_time * 8.0F) * 0.045F * std::clamp(1.0F - mood_time / 1.5F, 0.0F, 1.0F);
    }
    if (voice.listening || voice.speaking) {
        squash_.target += static_cast<float>(voice.level_per_mille) / 1000.0F * 0.012F;
    }

    if (mood_ == BearMood::kSleeping) {
        blink_.target = 0.035F;
        blink_open_us_ = 0U;
    } else if (mood_ == BearMood::kDrowsy) {
        blink_.target = 0.34F;
        blink_open_us_ = 0U;
    } else {
        if (now_us >= next_blink_us_) {
            blink_.target = 0.035F;
            blink_open_us_ = now_us + 105000ULL;
            const std::uint64_t variation = (blink_sequence_++ % 3U) * 620000ULL;
            next_blink_us_ = now_us + 2700000ULL + variation;
        }
        if (blink_open_us_ != 0U && now_us >= blink_open_us_) {
            blink_.target = 1.0F;
            blink_open_us_ = 0U;
        }
    }

    std::uint32_t steps = static_cast<std::uint32_t>(dt * 120.0F) + 1U;
    if (steps > 6U) steps = 6U;
    const float step = dt / static_cast<float>(steps);
    const float follow_omega = active_touch_ ? 11.0F : 8.0F;
    const float center_damping = active_touch_ ? 0.86F : 0.78F;
    const float tilt_damping = active_touch_ ? 0.80F : 0.78F;
    for (std::uint32_t index = 0U; index < steps; ++index) {
        center_x_.Advance(follow_omega, center_damping, step);
        center_y_.Advance(follow_omega, center_damping, step);
        tilt_.Advance(follow_omega, tilt_damping, step);
        gaze_x_.Advance(11.0F, 0.75F, step);
        gaze_y_.Advance(11.0F, 0.75F, step);
        squash_.Advance(11.0F, 0.68F, step);
        happiness_.Advance(7.0F, 0.72F, step);
        blink_.Advance(22.0F, 0.82F, step);
    }
}

float BearRig::HoldProgress(std::uint64_t now_us) const {
    if (!hold_candidate_) return 0.0F;
    const auto elapsed = ElapsedUs(now_us, hold_started_us_);
    if (elapsed <= kSettingsProgressDelayUs) return 0.0F;
    const auto visible = std::min(elapsed, kSettingsHoldUs) - kSettingsProgressDelayUs;
    return static_cast<float>(visible) / static_cast<float>(kSettingsHoldUs - kSettingsProgressDelayUs);
}

BearRenderSnapshot BearRig::Snapshot(std::uint64_t now_us) const {
    const float base = MinimumDimension() * 0.245F;
    const float eye_scale = 1.0F + happiness_.x * 0.16F;
    BearRenderSnapshot snapshot{
        .center_x = center_x_.x,
        .center_y = center_y_.x,
        .base_radius = base,
        .body_x = base * (1.0F + happiness_.x * 0.055F),
        .body_y = base * (1.0F - happiness_.x * 0.025F) * squash_.x,
        .tilt = tilt_.x,
        .elapsed_sec = static_cast<float>(ElapsedUs(now_us, started_us_)) / 1000000.0F,
        .eye_rx = base * 0.155F * eye_scale,
        .hold_progress = HoldProgress(now_us),
        .voice_ring_alpha =
            voice_.listening || voice_.speaking
                ? 0.45F + 0.55F * static_cast<float>(std::min<std::uint16_t>(voice_.level_per_mille, 1000U)) / 1000.0F
                : 0.0F,
        .mood = mood_,
    };
    const float cosine = std::cos(tilt_.x);
    const float sine = std::sin(tilt_.x);
    const auto wink_elapsed = ElapsedUs(now_us, wink_started_us_);
    for (std::uint32_t side = 0U; side < 2U; ++side) {
        const float sign = side == 0U ? -1.0F : 1.0F;
        const float local_x = sign * base * 0.27F + gaze_x_.x;
        const float local_y = -base * 0.05F + gaze_y_.x;
        snapshot.eye_x[side] = snapshot.center_x + local_x * cosine - local_y * sine;
        snapshot.eye_y[side] = snapshot.center_y + local_x * sine + local_y * cosine;
        float wink = 1.0F;
        if (wink_active_ && side == wink_eye_ && wink_elapsed < 360000ULL) {
            const float progress = static_cast<float>(wink_elapsed) / 360000.0F;
            const float distance = progress < 0.42F ? 1.0F - progress / 0.42F : (progress - 0.42F) / 0.58F;
            wink = 0.035F + std::clamp(distance, 0.0F, 1.0F) * 0.965F;
        }
        snapshot.eye_ry[side] = base * 0.135F * std::clamp(blink_.x * wink, 0.035F, 1.10F) * eye_scale;
    }
    return snapshot;
}

void BearRig::Reset() { Configure(detail::kLegacyViewportSize, detail::kLegacyViewportSize, 0U); }

void BearRig::SetMood(BearMood mood) {
    (void)SetMood(mood, last_simulation_us_, DefaultBearPreferences());
    voice_.listening = mood == BearMood::kListening;
    voice_.active = voice_.listening || voice_.speaking;
    voice_.idle = !voice_.active;
}

void BearRig::SetSpeechLevel(float level) {
    if (!std::isfinite(level)) level = 0.0F;
    voice_.level_per_mille = static_cast<std::uint16_t>(std::clamp(level, 0.0F, 1.0F) * 1000.0F);
    voice_.speaking = voice_.level_per_mille != 0U && !voice_.listening;
    voice_.active = voice_.listening || voice_.speaking;
    voice_.idle = !voice_.active;
}

void BearRig::OnTap(float norm_x, float norm_y) {
    const float x = (norm_x + 1.0F) * 0.5F * static_cast<float>(width_);
    const float y = (norm_y + 1.0F) * 0.5F * static_cast<float>(height_);
    const auto preferences = DefaultBearPreferences();
    (void)HandleTouch(BearTouchPhase::kDown, 0U, x, y, last_simulation_us_, preferences, voice_, false);
    (void)HandleTouch(BearTouchPhase::kUp, 0U, x, y, last_simulation_us_, preferences, voice_, false);
}

void BearRig::OnHold(float norm_x, float norm_y) { OnTap(norm_x, norm_y); }

void BearRig::Step(float dt) {
    if (!std::isfinite(dt) || dt <= 0.0F) return;
    const auto elapsed_us = static_cast<std::uint64_t>(std::min(dt, 0.25F) * 1000000.0F);
    AdvanceSimulation(dt, last_simulation_us_ + elapsed_us, DefaultBearPreferences(), voice_);
}

}  // namespace micropixel::host_ui::bear
