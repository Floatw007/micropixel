#include "host/ui/lvgl/square_common/bear_home_ui.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "host/ui/bear/bear_renderer.hpp"
#include "host/ui/lvgl/square_common/square_ui_state.hpp"
#include "platform/lvgl/fonts/font_registry.hpp"
#include "platform/lvgl/lvgl_wakeup.hpp"

namespace micropixel::host_ui::lvgl::square_common {
namespace {

constexpr uint32_t kFrameIdlePeriodMs = 33U;
constexpr uint32_t kFrameActivePeriodMs = 16U;
constexpr int64_t kReleaseSettleWindowUs = 1800000LL;
constexpr size_t kBufferAlignment = 128U;
constexpr uint32_t kBackdropWarmIvory = 0xF7F7EFU;
constexpr uint16_t kBackdropWarmIvory565 = 0xF7BDU;
constexpr uint32_t kInkColor = 0x181819U;
constexpr uint32_t kMutedInkColor = 0x69655EU;
constexpr uint32_t kCardColor = 0xFFFDF9U;
constexpr uint32_t kBorderColor = 0xDDD8CFU;

}  // namespace

BearHomeUi::BearHomeUi(SquareSystemUiState& state) : state_(state) {}

BearHomeUi::~BearHomeUi() {
    Leave();
    ReleasePixelBuffer();
}

bool BearHomeUi::EnsurePixelBuffer() {
    if (face_pixels_ != nullptr) {
        return true;
    }
    const auto format = lv_display_get_color_format(state_.display) == LV_COLOR_FORMAT_RGB888 ? LV_COLOR_FORMAT_RGB888
                                                                                              : LV_COLOR_FORMAT_RGB565;
    face_stride_bytes_ = lv_draw_buf_width_to_stride(kCanvasWidth, format);
    const size_t data_bytes = static_cast<size_t>(face_stride_bytes_) * static_cast<size_t>(kCanvasHeight);
    face_allocation_bytes_ = (data_bytes + kBufferAlignment - 1U) & ~(kBufferAlignment - 1U);
    face_pixels_ = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(kBufferAlignment, face_allocation_bytes_, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (face_pixels_ == nullptr) {
        face_stride_bytes_ = 0U;
        face_allocation_bytes_ = 0U;
        return false;
    }
    std::memset(&face_descriptor_, 0, sizeof(face_descriptor_));
    face_descriptor_.header.magic = LV_IMAGE_HEADER_MAGIC;
    face_descriptor_.header.cf = format;
    face_descriptor_.header.flags = 0U;
    face_descriptor_.header.w = static_cast<uint32_t>(kCanvasWidth);
    face_descriptor_.header.h = static_cast<uint32_t>(kCanvasHeight);
    face_descriptor_.header.stride = face_stride_bytes_;
    face_descriptor_.data_size = static_cast<uint32_t>(data_bytes);
    face_descriptor_.data = face_pixels_;
    return true;
}

void BearHomeUi::ReleasePixelBuffer() {
    if (face_pixels_ != nullptr) {
        heap_caps_free(face_pixels_);
        face_pixels_ = nullptr;
    }
    face_stride_bytes_ = 0U;
    face_allocation_bytes_ = 0U;
    std::memset(&face_descriptor_, 0, sizeof(face_descriptor_));
}

void BearHomeUi::StopTimerLocked() {
    if (frame_timer_ != nullptr) {
        lv_timer_delete(frame_timer_);
        frame_timer_ = nullptr;
    }
}

void BearHomeUi::ClearWidgetsLocked() {
    StopTimerLocked();
    full_frame_pending_ = true;
    active_ = false;
    active_period_ = false;
    high_fps_until_us_ = 0;
    pointer_down_ = false;
    hold_triggered_ = false;
    face_image_ = nullptr;
    clock_label_ = nullptr;
    status_label_ = nullptr;
    apps_button_ = nullptr;
}

void BearHomeUi::EmitAction(host_ui::SystemUiActionType type, uint32_t value) {
    if (action_sink_ == nullptr) {
        return;
    }
    host_ui::SystemUiAction action{};
    action.type = type;
    action.value = value;
    action.timestamp_us = static_cast<uint64_t>(esp_timer_get_time());
    action_sink_(action_context_, action);
}

std::expected<void, host_ui::SystemUiError> BearHomeUi::Show(const host_ui::BearHomeModel& model,
                                                             host_ui::SystemUiActionSink action_sink,
                                                             void* action_context) {
    if (state_.display == nullptr || esp_lv_adapter_lock(-1) != ESP_OK) {
        return std::unexpected(host_ui::SystemUiError::kRenderFailed);
    }
    if (!EnsurePixelBuffer()) {
        esp_lv_adapter_unlock();
        return std::unexpected(host_ui::SystemUiError::kRenderFailed);
    }

    StopTimerLocked();
    state_.ResetHallPresentationLocked();
    state_.DeleteRootLocked();
    ClearWidgetsLocked();

    lv_obj_t* root = state_.EnsureRootLocked(kBackdropWarmIvory);
    if (root == nullptr) {
        esp_lv_adapter_unlock();
        return std::unexpected(host_ui::SystemUiError::kRenderFailed);
    }

    screen_width_ = lv_display_get_horizontal_resolution(state_.display);
    screen_height_ = lv_display_get_vertical_resolution(state_.display);
    canvas_origin_x_ = (screen_width_ - kCanvasWidth) / 2;
    canvas_origin_y_ = (screen_height_ - kCanvasHeight) / 2;

    const int64_t now_us = esp_timer_get_time();
    model_ = model;
    action_sink_ = action_sink;
    action_context_ = action_context;
    rig_.Configure(screen_width_, screen_height_, static_cast<uint64_t>(now_us));
    last_external_mood_ = model_.mood;
    (void)rig_.SetMood(model_.mood, static_cast<uint64_t>(now_us), model_.preferences);
    last_frame_us_ = now_us;
    high_fps_until_us_ = now_us + kReleaseSettleWindowUs;
    active_period_ = true;
    hold_triggered_ = false;
    pointer_down_ = false;

    lv_obj_set_clickable(root, true);
    lv_obj_add_event_cb(root, RootTouchEvent, LV_EVENT_PRESSED, this);
    lv_obj_add_event_cb(root, RootTouchEvent, LV_EVENT_PRESSING, this);
    lv_obj_add_event_cb(root, RootTouchEvent, LV_EVENT_RELEASED, this);
    lv_obj_add_event_cb(root, RootTouchEvent, LV_EVENT_PRESS_LOST, this);

    face_image_ = lv_image_create(root);
    lv_obj_set_size(face_image_, kCanvasWidth, kCanvasHeight);
    lv_obj_set_pos(face_image_, canvas_origin_x_, canvas_origin_y_);
    lv_obj_set_clickable(face_image_, false);
    lv_obj_add_event_cb(face_image_, FaceDeleteEvent, LV_EVENT_DELETE, this);

    clock_label_ = lv_label_create(root);
    lv_obj_set_style_text_font(clock_label_, platform::lvgl::BuiltinLatinFont(platform::lvgl::SystemFontRole::kLarge),
                               0);
    lv_obj_set_style_text_color(clock_label_, lv_color_hex(kInkColor), 0);
    lv_obj_align(clock_label_, LV_ALIGN_TOP_LEFT, 28, 18);

    status_label_ = lv_label_create(root);
    lv_obj_set_style_text_font(status_label_, platform::lvgl::BuiltinLatinFont(platform::lvgl::SystemFontRole::kMedium),
                               0);
    lv_obj_set_style_text_color(status_label_, lv_color_hex(kMutedInkColor), 0);
    lv_obj_align(status_label_, LV_ALIGN_TOP_RIGHT, -28, 20);

    apps_button_ = lv_button_create(root);
    lv_obj_set_size(apps_button_, 112, 42);
    lv_obj_align(apps_button_, LV_ALIGN_BOTTOM_RIGHT, -24, -18);
    lv_obj_set_style_radius(apps_button_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(apps_button_, lv_color_hex(kCardColor), 0);
    lv_obj_set_style_bg_opa(apps_button_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(apps_button_, 1, 0);
    lv_obj_set_style_border_color(apps_button_, lv_color_hex(kBorderColor), 0);
    lv_obj_set_style_shadow_width(apps_button_, 0, 0);
    lv_obj_add_event_cb(apps_button_, AppsButtonEvent, LV_EVENT_CLICKED, this);

    lv_obj_t* apps_label = lv_label_create(apps_button_);
    lv_label_set_text(apps_label, LV_SYMBOL_LIST "  Apps");
    lv_obj_set_style_text_font(apps_label, platform::lvgl::BuiltinLatinFont(platform::lvgl::SystemFontRole::kMedium),
                               0);
    lv_obj_set_style_text_color(apps_label, lv_color_hex(kInkColor), 0);
    lv_obj_center(apps_label);

    UpdateStatusLabelsLocked(model_);
    RenderFrameLocked(now_us);
    lv_image_set_src(face_image_, &face_descriptor_);

    frame_timer_ = lv_timer_create(FrameTimerCallback, kFrameActivePeriodMs, this);
    active_ = true;

    state_.SetHostPointerEnabledLocked(true);
    if (lv_obj_t* guest = state_.GuestFrameLocked(); guest != nullptr) {
        lv_obj_set_hidden(guest, true);
    }
    lv_obj_move_foreground(root);
    lv_obj_invalidate(root);
    lv_refr_now(state_.display);
    esp_lv_adapter_unlock();

    state_.BindHostPointerTouchSink();
    state_.input_router.BindSystemActionSink(action_sink, action_context);
    return {};
}

void BearHomeUi::Update(const host_ui::BearHomeModel& model) {
    if (state_.display == nullptr || esp_lv_adapter_lock(-1) != ESP_OK) {
        return;
    }
    if (!active_) {
        esp_lv_adapter_unlock();
        return;
    }
    const int64_t now_us = esp_timer_get_time();
    model_ = model;
    if (model_.mood != last_external_mood_) {
        (void)rig_.SetMood(model_.mood, static_cast<uint64_t>(now_us), model_.preferences);
        last_external_mood_ = model_.mood;
    }
    if (model_.voice.active) {
        high_fps_until_us_ = now_us + kReleaseSettleWindowUs;
        if (frame_timer_ != nullptr && !active_period_) {
            lv_timer_set_period(frame_timer_, kFrameActivePeriodMs);
            active_period_ = true;
        }
    }
    UpdateStatusLabelsLocked(model_);
    platform::lvgl::RequestPassiveDisplayRefresh(state_.display);
    esp_lv_adapter_unlock();
}

void BearHomeUi::Leave() {
    state_.UnbindHostPointerTouchSink();
    state_.input_router.ClearSystemActionSink(action_context_);
    if (state_.display != nullptr && esp_lv_adapter_lock(-1) == ESP_OK) {
        ClearWidgetsLocked();
        state_.SetHostPointerEnabledLocked(false);
        state_.DeleteRootLocked();
        esp_lv_adapter_unlock();
    } else {
        active_ = false;
        pointer_down_ = false;
        hold_triggered_ = false;
        face_image_ = nullptr;
        clock_label_ = nullptr;
        status_label_ = nullptr;
        apps_button_ = nullptr;
    }
    action_sink_ = nullptr;
    action_context_ = nullptr;
}

void BearHomeUi::ApplyTheme() {
    // Bear Home keeps the prototype palette across system themes.
}

void BearHomeUi::UpdateStatusLabelsLocked(const host_ui::BearHomeModel& model) {
    if (clock_label_ != nullptr && lv_obj_is_valid(clock_label_)) {
        lv_label_set_text(clock_label_, model.clock_text[0] != '\0' ? model.clock_text.data() : "--:--");
    }
    if (status_label_ != nullptr && lv_obj_is_valid(status_label_)) {
        std::array<char, 40> text{};
        const char* wifi = model.wifi_connected ? LV_SYMBOL_WIFI : "Offline";
        if (model.charging || model.battery_percent > 0U) {
            std::snprintf(text.data(), text.size(), "%s  %u%%%s", wifi, static_cast<unsigned>(model.battery_percent),
                          model.charging ? " +" : "");
        } else {
            std::snprintf(text.data(), text.size(), "%s", wifi);
        }
        lv_label_set_text(status_label_, text.data());
    }
}

void BearHomeUi::RenderFrameLocked(int64_t now_us) {
    if (face_pixels_ == nullptr || face_image_ == nullptr || !lv_obj_is_valid(face_image_)) {
        return;
    }
    const bool want_fast = pointer_down_ || now_us < high_fps_until_us_;
    if (!want_fast &&
        !platform::lvgl::ReportDisplayActivity(state_.display, platform::lvgl::DisplayActivityIntent::kPassive)) {
        last_frame_us_ = now_us;
        return;
    }
    if (frame_timer_ != nullptr && want_fast != active_period_) {
        lv_timer_set_period(frame_timer_, want_fast ? kFrameActivePeriodMs : kFrameIdlePeriodMs);
        active_period_ = want_fast;
    }
    const float dt = last_frame_us_ > 0 ? static_cast<float>(now_us - last_frame_us_) * 1e-6F : 0.033F;
    last_frame_us_ = now_us;
    rig_.AdvanceSimulation(std::clamp(dt, 0.005F, 0.1F), static_cast<uint64_t>(now_us), model_.preferences,
                           model_.voice);

    if (!hold_triggered_ && rig_.ShouldEnterSettings(static_cast<uint64_t>(now_us))) {
        hold_triggered_ = true;
        rig_.CancelTouchAndHold();
        ESP_LOGI("bear_home_ui", "5s hold completed; emitting kOpenBearSettings");
        EmitAction(host_ui::SystemUiActionType::kOpenBearSettings);
    }

    bear::BearRenderSnapshot snap = rig_.Snapshot(static_cast<uint64_t>(now_us));
    const float ox = static_cast<float>(canvas_origin_x_);
    const float oy = static_cast<float>(canvas_origin_y_);
    snap.center_x -= ox;
    snap.center_y -= oy;
    snap.eye_x[0] -= ox;
    snap.eye_x[1] -= ox;
    snap.eye_y[0] -= oy;
    snap.eye_y[1] -= oy;

    const auto bounds = bear::BearPrototypeBounds(kCanvasWidth, kCanvasHeight, snap);
    bear::BearRenderRect dirty{0, 0, kCanvasWidth, kCanvasHeight};
    if (!full_frame_pending_) {
        // Both local x and the screen origin (288 on P4) are multiples of 16.
        // Each RGB888 DMA2D span therefore starts and ends on a 48-byte boundary.
        constexpr int32_t kAlign = 16;
        dirty.x1 = std::min(bounds.x1, prev_dirty_rect_.x1) & ~(kAlign - 1);
        dirty.x2 = std::min(kCanvasWidth, (std::max(bounds.x2, prev_dirty_rect_.x2) + kAlign - 1) & ~(kAlign - 1));
        dirty.y1 = std::min(bounds.y1, prev_dirty_rect_.y1);
        dirty.y2 = std::max(bounds.y2, prev_dirty_rect_.y2);
    }
    prev_dirty_rect_ = bounds;
    full_frame_pending_ = false;
    if (dirty.x1 >= dirty.x2 || dirty.y1 >= dirty.y2) return;

    const auto format = static_cast<lv_color_format_t>(face_descriptor_.header.cf);
    if (format == LV_COLOR_FORMAT_RGB888) {
        bear::RenderBearPrototypeRgb888(face_pixels_, kCanvasWidth, kCanvasHeight, face_stride_bytes_,
                                        kBackdropWarmIvory, snap, false, &dirty);
    } else {
        bear::RenderBearPrototypeRgb565(reinterpret_cast<uint16_t*>(face_pixels_), kCanvasWidth, kCanvasHeight,
                                        face_stride_bytes_ / sizeof(uint16_t), kBackdropWarmIvory565, snap, false,
                                        &dirty);
    }
    lv_area_t dirty_area{dirty.x1, dirty.y1, dirty.x2 - 1, dirty.y2 - 1};
    lv_draw_buf_t flush_buf{};
    if (lv_draw_buf_init(&flush_buf, kCanvasWidth, kCanvasHeight, format, face_stride_bytes_, face_pixels_,
                         face_descriptor_.data_size) == LV_RESULT_OK) {
        lv_draw_buf_flush_cache(&flush_buf, &dirty_area);
    }
    const lv_area_t screen_area{dirty_area.x1 + canvas_origin_x_, dirty_area.y1 + canvas_origin_y_,
                                dirty_area.x2 + canvas_origin_x_, dirty_area.y2 + canvas_origin_y_};
    lv_obj_invalidate_area(face_image_, &screen_area);
    if (want_fast) {
        platform::lvgl::RequestDisplayRefresh(state_.display);
    } else {
        platform::lvgl::RequestPassiveDisplayRefresh(state_.display);
    }
}

void BearHomeUi::FrameTimerCallback(lv_timer_t* timer) {
    auto* self = static_cast<BearHomeUi*>(lv_timer_get_user_data(timer));
    if (self == nullptr || !self->active_ || self->state_.display == nullptr || self->face_image_ == nullptr ||
        !lv_obj_is_valid(self->face_image_)) {
        return;
    }
    self->RenderFrameLocked(esp_timer_get_time());
}

void BearHomeUi::FaceDeleteEvent(lv_event_t* event) {
    auto* self = static_cast<BearHomeUi*>(lv_event_get_user_data(event));
    if (self != nullptr) {
        self->ClearWidgetsLocked();
    }
}

void BearHomeUi::RootTouchEvent(lv_event_t* event) {
    auto* self = static_cast<BearHomeUi*>(lv_event_get_user_data(event));
    if (self == nullptr || !self->active_) {
        return;
    }
    const lv_event_code_t code = lv_event_get_code(event);
    bear::BearTouchPhase phase = bear::BearTouchPhase::kCancel;
    switch (code) {
        case LV_EVENT_PRESSED:
            self->pointer_down_ = true;
            phase = bear::BearTouchPhase::kDown;
            break;
        case LV_EVENT_PRESSING:
            if (!self->pointer_down_) {
                return;
            }
            phase = bear::BearTouchPhase::kMove;
            break;
        case LV_EVENT_RELEASED:
            if (!self->pointer_down_) {
                return;
            }
            self->pointer_down_ = false;
            phase = bear::BearTouchPhase::kUp;
            break;
        case LV_EVENT_PRESS_LOST:
            if (!self->pointer_down_) {
                return;
            }
            self->pointer_down_ = false;
            phase = bear::BearTouchPhase::kCancel;
            break;
        default:
            return;
    }

    float px = static_cast<float>(self->screen_width_) * 0.5F;
    float py = static_cast<float>(self->screen_height_) * 0.5F;
    if (lv_indev_t* indev = lv_indev_active(); indev != nullptr) {
        lv_point_t pt{};
        lv_indev_get_point(indev, &pt);
        px = static_cast<float>(pt.x);
        py = static_cast<float>(pt.y);
    }

    const int64_t now_us = esp_timer_get_time();
    self->high_fps_until_us_ = now_us + kReleaseSettleWindowUs;
    if (self->frame_timer_ != nullptr && !self->active_period_) {
        lv_timer_set_period(self->frame_timer_, kFrameActivePeriodMs);
        self->active_period_ = true;
        lv_timer_ready(self->frame_timer_);
    }
    if (self->model_.voice.active && phase == bear::BearTouchPhase::kDown) {
        self->pointer_down_ = false;
        self->rig_.CancelTouchAndHold();
        self->EmitAction(host_ui::SystemUiActionType::kInterruptBearVoice, self->model_.voice.speaking ? 1U : 0U);
        return;
    }
    const bear::BearTouchOutcome outcome =
        self->rig_.HandleTouch(phase, 0U, px, py, static_cast<uint64_t>(now_us), self->model_.preferences,
                               self->model_.voice, self->model_.voice_ready);
    if (!self->hold_triggered_ && self->rig_.ShouldEnterSettings(static_cast<uint64_t>(now_us))) {
        self->hold_triggered_ = true;
        self->rig_.CancelTouchAndHold();
        ESP_LOGI("bear_home_ui", "5s hold completed; emitting kOpenBearSettings");
        self->EmitAction(host_ui::SystemUiActionType::kOpenBearSettings);
        return;
    }
    if (outcome.request_voice_start) {
        self->EmitAction(host_ui::SystemUiActionType::kStartBearVoice);
    }
    if (outcome.cue != bear::BearSoundCue::kNone) {
        self->EmitAction(host_ui::SystemUiActionType::kBearTap, static_cast<uint32_t>(outcome.cue));
    }
}

void BearHomeUi::AppsButtonEvent(lv_event_t* event) {
    auto* self = static_cast<BearHomeUi*>(lv_event_get_user_data(event));
    if (self != nullptr) {
        self->EmitAction(host_ui::SystemUiActionType::kOpenHallFromBear);
    }
}

}  // namespace micropixel::host_ui::lvgl::square_common
