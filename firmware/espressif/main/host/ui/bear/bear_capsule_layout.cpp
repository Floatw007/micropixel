#include "host/ui/bear/bear_capsule_layout.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace micropixel::host_ui::bear {
namespace {

constexpr std::uint64_t kPauseUs = 80000;
constexpr float kMaxVelocity = 2400.0F;
constexpr float kCoastDamping = 12.0F;

struct AxisBounds final {
    float low;
    float high;
};

float Nonnegative(float value) { return std::isfinite(value) ? std::max(0.0F, value) : 0.0F; }

AxisBounds Bounds(float screen, float capsule, float near_margin, float far_margin) {
    const float travel = std::max(0.0F, Nonnegative(screen) - Nonnegative(capsule));
    const float low = std::min(Nonnegative(near_margin), travel);
    const float high = std::max(0.0F, travel - Nonnegative(far_margin));
    if (low <= high) return {low, high};
    const float center = std::midpoint(low, high);
    return {center, center};
}

float ClampAxis(float value, AxisBounds bounds) {
    return std::isnan(value) ? bounds.low : std::clamp(value, bounds.low, bounds.high);
}

}  // namespace

BearCapsuleLayout::BearCapsuleLayout(float screen_w, float screen_h, float capsule_w, float capsule_h,
                                     CapsuleMargins margins, float drag_threshold)
    : screen_w_(screen_w),
      screen_h_(screen_h),
      capsule_w_(capsule_w),
      capsule_h_(capsule_h),
      margins_(margins),
      drag_threshold_(Nonnegative(drag_threshold)),
      position_(DefaultPosition(screen_w, screen_h, capsule_w, capsule_h, margins)),
      snap_target_(position_) {}

CapsulePosition BearCapsuleLayout::DefaultPosition(float screen_w, float screen_h, float capsule_w, float capsule_h,
                                                   CapsuleMargins margins) {
    const AxisBounds horizontal = Bounds(screen_w, capsule_w, margins.left, margins.right);
    const AxisBounds vertical = Bounds(screen_h, capsule_h, margins.top, margins.bottom);
    return {horizontal.high, std::midpoint(vertical.low, vertical.high)};
}

CapsulePosition BearCapsuleLayout::ClampPosition(float x, float y, float screen_w, float screen_h) const {
    return {
        ClampAxis(x, Bounds(screen_w, capsule_w_, margins_.left, margins_.right)),
        ClampAxis(y, Bounds(screen_h, capsule_h_, margins_.top, margins_.bottom)),
    };
}

void BearCapsuleLayout::BeginPointer(float x, float y, std::uint64_t now_us) {
    if (pointer_active_ || !std::isfinite(x) || !std::isfinite(y)) return;
    pointer_start_ = {x, y};
    last_pointer_ = pointer_start_;
    last_pointer_us_ = now_us;
    vel_x_ = 0.0F;
    vel_y_ = 0.0F;
    drag_origin_ = position_;
    snap_target_.y = position_.y;
    snap_velocity_y_ = 0.0F;
    snap_velocity_x_ = 0.0F;
    pointer_active_ = true;
}

BearCapsuleLayout::MoveResult BearCapsuleLayout::MovePointer(float x, float y, std::uint64_t now_us) {
    if (!pointer_active_ || !std::isfinite(x) || !std::isfinite(y)) return {position_, false};
    // Repeated stationary samples must not renew a stale flick.
    if (now_us > last_pointer_us_) {
        const auto elapsed_us = now_us - last_pointer_us_;
        if (elapsed_us > kPauseUs) {
            vel_x_ = 0.0F;
            vel_y_ = 0.0F;
        }
        if (x != last_pointer_.x || y != last_pointer_.y) {
            if (elapsed_us <= kPauseUs) {
                const float dt = static_cast<float>(std::max(elapsed_us, std::uint64_t{1000})) * 1e-6F;
                const float weight = dt / (0.016F + dt);
                const auto smooth = [dt, weight](float previous, float delta) {
                    const float speed = std::clamp(delta / dt, -kMaxVelocity, kMaxVelocity);
                    return previous + weight * (speed - previous);
                };
                vel_x_ = smooth(vel_x_, x - last_pointer_.x);
                vel_y_ = smooth(vel_y_, y - last_pointer_.y);
            }
            last_pointer_ = {x, y};
            last_pointer_us_ = now_us;
        }
    }
    const float dx = x - pointer_start_.x;
    const float dy = y - pointer_start_.y;
    const bool started = !dragging_ && (dx != 0.0F || dy != 0.0F) && std::hypot(dx, dy) >= drag_threshold_;
    dragging_ = dragging_ || started;
    if (dragging_) {
        position_ = ClampPosition(drag_origin_.x + dx, drag_origin_.y + dy, screen_w_, screen_h_);
        snap_target_ = position_;
        snap_velocity_x_ = 0.0F;
    }
    return {position_, started};
}

BearCapsuleLayout::Action BearCapsuleLayout::EndPointer(float x, float y, std::uint64_t now_us) {
    if (!pointer_active_) return Action::kNone;
    (void)MovePointer(x, y, now_us);
    pointer_active_ = false;
    const bool dragged = dragging_;
    dragging_ = false;
    if (!dragged) return Action::kTap;

    const AxisBounds horizontal = Bounds(screen_w_, capsule_w_, margins_.left, margins_.right);
    const float mid = std::midpoint(horizontal.low, horizontal.high);
    const float predicted_x = position_.x + 0.12F * vel_x_;
    const auto vertical = Bounds(screen_h_, capsule_h_, margins_.top, margins_.bottom);
    snap_target_ = {predicted_x < mid ? horizontal.low : horizontal.high,
                    ClampAxis(position_.y + vel_y_ / kCoastDamping, vertical)};
    snap_velocity_x_ = vel_x_;
    snap_velocity_y_ = vel_y_;
    return Action::kDragged;
}

void BearCapsuleLayout::CancelPointer() {
    pointer_active_ = false;
    dragging_ = false;
    snap_velocity_y_ = 0.0F;
    const AxisBounds horizontal = Bounds(screen_w_, capsule_w_, margins_.left, margins_.right);
    const float mid = std::midpoint(horizontal.low, horizontal.high);
    snap_target_ = {position_.x < mid ? horizontal.low : horizontal.high, position_.y};
    snap_velocity_x_ = 0.0F;
}

void BearCapsuleLayout::Step(float dt_sec) {
    if (pointer_active_ || !std::isfinite(dt_sec) || dt_sec <= 0.0F || !IsSnapping()) return;
    const AxisBounds horizontal = Bounds(screen_w_, capsule_w_, margins_.left, margins_.right);
    dt_sec = std::min(dt_sec, 2.0F);
    const int steps = std::max(static_cast<int>(std::ceil(dt_sec * 120.0F)), 1);
    const float step = dt_sec / static_cast<float>(steps);
    // Exact integral of exponentially damped velocity, independent of the frame rate.
    if (snap_velocity_y_ != 0.0F) {
        const float remaining = std::exp(-kCoastDamping * dt_sec);
        const auto vertical = Bounds(screen_h_, capsule_h_, margins_.top, margins_.bottom);
        position_.y = ClampAxis(position_.y + snap_velocity_y_ * (1.0F - remaining) / kCoastDamping, vertical);
        snap_velocity_y_ *= remaining;
        if (position_.y == snap_target_.y || std::abs(snap_velocity_y_) < 2.0F) {
            position_.y = snap_target_.y;
            snap_velocity_y_ = 0.0F;
        }
    }
    constexpr float kSnapOmega = 18.0F;
    constexpr float kSnapZeta = 0.94F;
    for (int i = 0; i < steps; ++i) {
        const float disp = position_.x - snap_target_.x;
        const float accel = -kSnapOmega * kSnapOmega * disp - 2.0F * kSnapZeta * kSnapOmega * snap_velocity_x_;
        snap_velocity_x_ += accel * step;
        position_.x = std::clamp(position_.x + snap_velocity_x_ * step, horizontal.low, horizontal.high);
        if (std::abs(position_.x - snap_target_.x) < 0.25F && std::abs(snap_velocity_x_) < 4.0F) {
            position_.x = snap_target_.x;
            snap_velocity_x_ = 0.0F;
            break;
        }
    }
}

}  // namespace micropixel::host_ui::bear
