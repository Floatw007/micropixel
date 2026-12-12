#pragma once

#include <cstdint>
#include <expected>

#include "esp_lv_adapter.h"
#include "host/ui/bear/bear_renderer.hpp"
#include "host/ui/system_ui.hpp"

namespace micropixel::host_ui::lvgl::square_common {

class SquareSystemUiState;

class BearHomeUi final {
   public:
    static constexpr int32_t kCanvasWidth = 448;
    static constexpr int32_t kCanvasHeight = 400;

    explicit BearHomeUi(SquareSystemUiState& state);
    BearHomeUi(const BearHomeUi&) = delete;
    BearHomeUi& operator=(const BearHomeUi&) = delete;
    ~BearHomeUi();

    [[nodiscard]] std::expected<void, host_ui::SystemUiError> Show(const host_ui::BearHomeModel& model,
                                                                   host_ui::SystemUiActionSink action_sink,
                                                                   void* action_context);
    void Update(const host_ui::BearHomeModel& model);
    void Leave();
    void ApplyTheme();
    [[nodiscard]] bool IsActiveLocked() const { return active_; }

   private:
    static void FrameTimerCallback(lv_timer_t* timer);
    static void RootTouchEvent(lv_event_t* event);
    static void FaceDeleteEvent(lv_event_t* event);
    static void AppsButtonEvent(lv_event_t* event);

    [[nodiscard]] bool EnsurePixelBuffer();
    void ReleasePixelBuffer();
    void StopTimerLocked();
    void ClearWidgetsLocked();
    void RenderFrameLocked(int64_t now_us);
    void UpdateStatusLabelsLocked(const host_ui::BearHomeModel& model);
    void EmitAction(host_ui::SystemUiActionType type, uint32_t value = 0U);

    SquareSystemUiState& state_;
    bear::BearRig rig_{};
    host_ui::BearHomeModel model_{};
    host_ui::SystemUiActionSink action_sink_{};
    void* action_context_{};
    uint8_t* face_pixels_{};
    uint32_t face_stride_bytes_{};
    bear::BearRenderRect prev_dirty_rect_{};
    bool full_frame_pending_{true};
    size_t face_allocation_bytes_{};
    lv_image_dsc_t face_descriptor_{};
    lv_obj_t* face_image_{};
    lv_obj_t* clock_label_{};
    lv_obj_t* status_label_{};
    lv_obj_t* apps_button_{};
    lv_timer_t* frame_timer_{};
    int32_t screen_width_{1024};
    int32_t screen_height_{600};
    int32_t canvas_origin_x_{};
    int32_t canvas_origin_y_{};
    int64_t last_frame_us_{};
    int64_t high_fps_until_us_{};
    bear::BearMood last_external_mood_{bear::BearMood::kIdle};
    bool hold_triggered_{};
    bool pointer_down_{};
    bool active_period_{false};
    bool active_{};
};

}  // namespace micropixel::host_ui::lvgl::square_common
