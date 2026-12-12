#ifndef MICROPIXEL_HOST_UI_BEAR_BEAR_CAPSULE_LAYOUT_HPP
#define MICROPIXEL_HOST_UI_BEAR_BEAR_CAPSULE_LAYOUT_HPP

#include <cstdint>

namespace micropixel::host_ui::bear {

struct CapsulePosition final {
    float x{};
    float y{};
};

struct CapsuleMargins final {
    float left{12.0F};
    float top{12.0F};
    float right{12.0F};
    float bottom{12.0F};
};

class BearCapsuleLayout final {
   public:
    enum class Action : std::uint8_t { kNone, kTap, kDragged };

    struct MoveResult final {
        CapsulePosition position;
        bool drag_started{};  // True only on the move that crosses the threshold.
    };

    BearCapsuleLayout(float screen_w, float screen_h, float capsule_w = 88.0F, float capsule_h = 88.0F,
                      CapsuleMargins margins = {}, float drag_threshold = 12.0F);

    // Positions are the capsule's top-left corner in screen pixels.
    [[nodiscard]] static CapsulePosition DefaultPosition(float screen_w, float screen_h, float capsule_w,
                                                         float capsule_h, CapsuleMargins margins = {});
    [[nodiscard]] CapsulePosition ClampPosition(float x, float y, float screen_w, float screen_h) const;

    // BeginPointer accepts a pointer already hit-tested by the caller.
    void BeginPointer(float x, float y, std::uint64_t now_us = 0);
    [[nodiscard]] MoveResult MovePointer(float x, float y, std::uint64_t now_us = 0);
    [[nodiscard]] Action EndPointer(float x, float y, std::uint64_t now_us = 0);
    void CancelPointer();

    // After a drag, advances the displayed position toward the edge selected at release.
    void Step(float dt_sec);
    [[nodiscard]] CapsulePosition Position() const { return position_; }
    [[nodiscard]] CapsulePosition SnapTarget() const { return snap_target_; }
    [[nodiscard]] bool IsPointerActive() const { return pointer_active_; }
    [[nodiscard]] bool IsDragging() const { return dragging_; }
    [[nodiscard]] bool IsSnapping() const {
        return !pointer_active_ &&
               (position_.x != snap_target_.x || snap_velocity_x_ != 0.0F || snap_velocity_y_ != 0.0F);
    }

   private:
    float screen_w_;
    float screen_h_;
    float capsule_w_;
    float capsule_h_;
    CapsuleMargins margins_;
    float drag_threshold_;
    CapsulePosition position_;
    CapsulePosition snap_target_;
    CapsulePosition pointer_start_{};
    CapsulePosition drag_origin_{};
    CapsulePosition last_pointer_{};
    std::uint64_t last_pointer_us_{};
    float vel_x_{};
    float vel_y_{};
    float snap_velocity_x_{};
    float snap_velocity_y_{};
    bool pointer_active_{};
    bool dragging_{};
};

}  // namespace micropixel::host_ui::bear

#endif
