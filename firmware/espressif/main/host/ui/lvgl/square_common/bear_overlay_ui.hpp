#pragma once

#include <atomic>
#include <cstdint>

#include "device/contracts/input.hpp"
#include "esp_lv_adapter.h"
#include "freertos/FreeRTOS.h"
#include "host/ui/bear/bear_capsule_layout.hpp"
#include "host/ui/bear/bear_rig.hpp"
#include "host/ui/system_ui.hpp"

namespace micropixel::host_ui::lvgl::square_common {

class SquareSystemUiState;

class BearOverlayUi final {
   public:
    static constexpr int32_t kCapsuleSize = 84;
    static constexpr int32_t kAvatarSize = 76;

    explicit BearOverlayUi(SquareSystemUiState& state);
    BearOverlayUi(const BearOverlayUi&) = delete;
    BearOverlayUi& operator=(const BearOverlayUi&) = delete;
    ~BearOverlayUi();

    void SetCapsuleVisible(bool visible, bear::BearMood mood, host_ui::SystemUiActionSink action_sink,
                           void* action_context);
    void UpdateCapsule(bear::BearMood mood, float speech_level);
    void ShowToast(const char* text, uint32_t duration_ms = 2000U);
    void SyncPresentationLocked();
    void HideAll();

   private:
    static bool OnOverlayTouch(void* context, const device::TouchSample& sample);
    static void CapsuleTimerCallback(lv_timer_t* timer);
    static void ToastTimerCallback(lv_timer_t* timer);

    [[nodiscard]] bool HandleTouchSample(const device::TouchSample& sample);
    [[nodiscard]] bool EnsureAvatarBuffer();
    void ReleaseAvatarBuffer();
    [[nodiscard]] bool UsesBakedCapsule() const;
    [[nodiscard]] bool WantsPresenterOverlayLocked() const;
    [[nodiscard]] bool PublishPresenterOverlayLocked(const bear::CapsulePosition& position);
    void ClearPresenterOverlayLocked();
    [[nodiscard]] bool PositionCapsuleLocked(bear::CapsulePosition position);
    void EnsureCapsuleCreatedLocked();
    void EnsureToastCreatedLocked();
    void RenderAvatarLocked(int64_t now_us);

    SquareSystemUiState& state_;
    portMUX_TYPE touch_lock_ = portMUX_INITIALIZER_UNLOCKED;
    bear::BearCapsuleLayout layout_;
    bear::BearRig rig_{};
    bear::BearPreferences preferences_{bear::DefaultBearPreferences()};
    bear::BearVoiceVisualState voice_{};
    host_ui::SystemUiActionSink action_sink_{};
    void* action_context_{};
    uint8_t* avatar_pixels_{};
    uint32_t avatar_stride_bytes_{};
    lv_image_dsc_t avatar_descriptor_{};
    lv_obj_t* capsule_root_{};
    lv_obj_t* capsule_image_{};
    lv_timer_t* capsule_timer_{};
    lv_obj_t* toast_container_{};
    lv_obj_t* toast_label_{};
    lv_timer_t* toast_timer_{};
    int64_t last_frame_us_{};
    int64_t last_avatar_render_us_{};
    int64_t pointer_down_us_{};
    int64_t pointer_released_us_{};
    std::atomic<bool> capsule_visible_{false};
    std::atomic<bool> pending_tap_{false};
    std::atomic<bool> pending_hold_{false};
    std::atomic<bool> wake_timer_pending_{false};
    bool avatar_dirty_{};
    bool hold_fired_{false};
    bool active_period_{false};
    bool layout_initialized_{false};
    bool presenter_overlay_published_{false};
    bool toast_visible_{false};
    int32_t published_overlay_x_{};
    int32_t published_overlay_y_{};
};

}  // namespace micropixel::host_ui::lvgl::square_common
