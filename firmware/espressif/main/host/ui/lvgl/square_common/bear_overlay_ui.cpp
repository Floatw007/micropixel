#include "host/ui/lvgl/square_common/bear_overlay_ui.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "host/ui/bear/bear_renderer.hpp"
#include "host/ui/lvgl/square_common/square_ui_state.hpp"
#include "platform/lvgl/lvgl_wakeup.hpp"

namespace micropixel::host_ui::lvgl::square_common {
namespace {

constexpr uint32_t kCapsuleIdlePeriodMs = 33U;
constexpr uint32_t kCapsuleActivePeriodMs = 12U;
constexpr int32_t kBakedSize = 96;
constexpr int32_t kShadowPad = (kBakedSize - BearOverlayUi::kCapsuleSize) / 2;
constexpr int64_t kAvatarRenderIntervalUs = 30000LL;
constexpr int64_t kCapsuleHoldUs = 500000LL;
constexpr size_t kBufferAlignment = 128U;
constexpr uint32_t kCapsuleWarmIvory = 0xF7F7EFU;
constexpr uint16_t kCapsuleWarmIvory565 = 0xF7BDU;
constexpr uint32_t kCapsuleBorderIdle = 0xD6D1C7U;
constexpr uint32_t kCapsuleShadowColor = 0x0A0A0BU;
constexpr uint32_t kToastBg = 0x1E1E20U;
constexpr uint32_t kToastBorder = 0x3A3A3DU;

}  // namespace

BearOverlayUi::BearOverlayUi(SquareSystemUiState& state)
    : state_(state),
      layout_(static_cast<float>(state.profile.square.width), static_cast<float>(state.profile.square.height),
              static_cast<float>(kCapsuleSize), static_cast<float>(kCapsuleSize)) {}

BearOverlayUi::~BearOverlayUi() {
    HideAll();
    ReleaseAvatarBuffer();
}

bool BearOverlayUi::EnsureAvatarBuffer() {
    if (avatar_pixels_ != nullptr) {
        return true;
    }
    const bool baked = lv_display_get_color_format(state_.display) == LV_COLOR_FORMAT_RGB888;
    const auto format = baked ? LV_COLOR_FORMAT_ARGB8888 : LV_COLOR_FORMAT_RGB565;
    const int32_t size = baked ? kBakedSize : kAvatarSize;
    avatar_stride_bytes_ = lv_draw_buf_width_to_stride(size, format);
    const size_t data_bytes = static_cast<size_t>(avatar_stride_bytes_) * static_cast<size_t>(size);
    const size_t aligned_bytes = (data_bytes + kBufferAlignment - 1U) & ~(kBufferAlignment - 1U);
    avatar_pixels_ = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(kBufferAlignment, aligned_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (avatar_pixels_ == nullptr) {
        avatar_stride_bytes_ = 0U;
        return false;
    }
    std::memset(&avatar_descriptor_, 0, sizeof(avatar_descriptor_));
    avatar_descriptor_.header.magic = LV_IMAGE_HEADER_MAGIC;
    avatar_descriptor_.header.cf = format;
    avatar_descriptor_.header.flags = 0U;
    avatar_descriptor_.header.w = static_cast<uint32_t>(size);
    avatar_descriptor_.header.h = static_cast<uint32_t>(size);
    avatar_descriptor_.header.stride = avatar_stride_bytes_;
    avatar_descriptor_.data_size = static_cast<uint32_t>(data_bytes);
    avatar_descriptor_.data = avatar_pixels_;
    return true;
}

void BearOverlayUi::ReleaseAvatarBuffer() {
    if (avatar_pixels_ != nullptr) {
        heap_caps_free(avatar_pixels_);
        avatar_pixels_ = nullptr;
    }
    avatar_stride_bytes_ = 0U;
    std::memset(&avatar_descriptor_, 0, sizeof(avatar_descriptor_));
}

bool BearOverlayUi::UsesBakedCapsule() const { return avatar_descriptor_.header.cf == LV_COLOR_FORMAT_ARGB8888; }

bool BearOverlayUi::WantsPresenterOverlayLocked() const {
    return capsule_visible_.load(std::memory_order_acquire) && UsesBakedCapsule() && !toast_visible_ &&
           avatar_pixels_ != nullptr && state_.DirectOverlayWantedLocked();
}

bool BearOverlayUi::PublishPresenterOverlayLocked(const bear::CapsulePosition& position) {
    if (avatar_pixels_ == nullptr) {
        return false;
    }
    const int32_t x = static_cast<int32_t>(std::lround(position.x)) - kShadowPad;
    const int32_t y = static_cast<int32_t>(std::lround(position.y)) - kShadowPad;
    const platform::lvgl::ScanoutOverlayImage image{
        .pixels = avatar_pixels_,
        .width = kBakedSize,
        .height = kBakedSize,
        .stride = avatar_stride_bytes_,
        .x = x,
        .y = y,
    };
    if (state_.SetDirectSurfaceOverlay(platform::lvgl::ScanoutOverlayLayer::kBearCapsule, image)) {
        presenter_overlay_published_ = true;
        published_overlay_x_ = x;
        published_overlay_y_ = y;
        return true;
    }
    presenter_overlay_published_ = false;
    return false;
}

void BearOverlayUi::ClearPresenterOverlayLocked() {
    if (!presenter_overlay_published_) {
        return;
    }
    presenter_overlay_published_ = false;
    state_.ClearDirectSurfaceOverlay(platform::lvgl::ScanoutOverlayLayer::kBearCapsule);
}

void BearOverlayUi::SyncPresentationLocked() {
    if (!capsule_visible_.load(std::memory_order_acquire) || capsule_root_ == nullptr ||
        !lv_obj_is_valid(capsule_root_)) {
        ClearPresenterOverlayLocked();
        return;
    }
    if (WantsPresenterOverlayLocked()) {
        portENTER_CRITICAL(&touch_lock_);
        const bear::CapsulePosition pos = layout_.Position();
        portEXIT_CRITICAL(&touch_lock_);
        if (!lv_obj_is_hidden(capsule_root_)) {
            lv_obj_set_hidden(capsule_root_, true);
            platform::lvgl::RequestDisplayRefresh(state_.display);
        }
        (void)PublishPresenterOverlayLocked(pos);
    } else {
        ClearPresenterOverlayLocked();
        if (lv_obj_is_hidden(capsule_root_)) {
            lv_obj_set_hidden(capsule_root_, false);
            lv_obj_move_foreground(capsule_root_);
            if (capsule_image_ != nullptr && lv_obj_is_valid(capsule_image_)) {
                lv_obj_invalidate(capsule_image_);
            }
            platform::lvgl::RequestDisplayRefresh(state_.display);
        }
    }
}

bool BearOverlayUi::PositionCapsuleLocked(bear::CapsulePosition position) {
    const int32_t pad = UsesBakedCapsule() ? kShadowPad : 0;
    const int32_t x = static_cast<int32_t>(std::lround(position.x)) - pad;
    const int32_t y = static_cast<int32_t>(std::lround(position.y)) - pad;
    if (lv_obj_get_x(capsule_root_) == x && lv_obj_get_y(capsule_root_) == y) {
        return false;
    }
    lv_obj_set_pos(capsule_root_, x, y);
    return true;
}

void BearOverlayUi::EnsureCapsuleCreatedLocked() {
    if (capsule_root_ != nullptr && lv_obj_is_valid(capsule_root_)) {
        return;
    }
    lv_obj_t* top_layer = lv_display_get_layer_top(state_.display);
    if (top_layer == nullptr) {
        return;
    }
    if (UsesBakedCapsule()) {
        capsule_image_ = lv_image_create(top_layer);
        capsule_root_ = capsule_image_;
        lv_obj_remove_style_all(capsule_root_);
        lv_obj_set_size(capsule_root_, kBakedSize, kBakedSize);
        lv_obj_set_scrollable(capsule_root_, false);
        lv_obj_set_clickable(capsule_root_, false);
        lv_obj_set_hidden(capsule_root_, true);
        lv_image_set_src(capsule_image_, &avatar_descriptor_);
        return;
    }
    capsule_root_ = lv_obj_create(top_layer);
    lv_obj_set_size(capsule_root_, kCapsuleSize, kCapsuleSize);
    lv_obj_set_style_radius(capsule_root_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_clip_corner(capsule_root_, true, 0);
    lv_obj_set_style_pad_all(capsule_root_, 0, 0);
    lv_obj_set_style_bg_color(capsule_root_, lv_color_hex(kCapsuleWarmIvory), 0);
    lv_obj_set_style_bg_opa(capsule_root_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(capsule_root_, 1, 0);
    lv_obj_set_style_border_color(capsule_root_, lv_color_hex(kCapsuleBorderIdle), 0);
    lv_obj_set_style_shadow_width(capsule_root_, 14, 0);
    lv_obj_set_style_shadow_opa(capsule_root_, LV_OPA_20, 0);
    lv_obj_set_style_shadow_ofs_y(capsule_root_, 3, 0);
    lv_obj_set_style_shadow_color(capsule_root_, lv_color_hex(kCapsuleShadowColor), 0);
    lv_obj_set_scrollable(capsule_root_, false);
    lv_obj_set_clickable(capsule_root_, false);
    lv_obj_set_hidden(capsule_root_, true);

    capsule_image_ = lv_image_create(capsule_root_);
    lv_obj_set_size(capsule_image_, kAvatarSize, kAvatarSize);
    lv_obj_center(capsule_image_);
    lv_image_set_src(capsule_image_, &avatar_descriptor_);
}

void BearOverlayUi::EnsureToastCreatedLocked() {
    if (toast_container_ != nullptr && lv_obj_is_valid(toast_container_)) {
        return;
    }
    lv_obj_t* top_layer = lv_display_get_layer_top(state_.display);
    if (top_layer == nullptr) {
        return;
    }
    toast_container_ = lv_obj_create(top_layer);
    lv_obj_set_size(toast_container_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_min_width(toast_container_, 160, 0);
    lv_obj_set_style_max_width(toast_container_, 540, 0);
    lv_obj_set_style_pad_hor(toast_container_, 22, 0);
    lv_obj_set_style_pad_ver(toast_container_, 10, 0);
    lv_obj_set_style_radius(toast_container_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(toast_container_, lv_color_hex(kToastBg), 0);
    lv_obj_set_style_bg_opa(toast_container_, LV_OPA_90, 0);
    lv_obj_set_style_border_width(toast_container_, 1, 0);
    lv_obj_set_style_border_color(toast_container_, lv_color_hex(kToastBorder), 0);
    lv_obj_align(toast_container_, LV_ALIGN_TOP_MID, 0, 20);
    lv_obj_set_scrollable(toast_container_, false);
    lv_obj_set_clickable(toast_container_, false);
    lv_obj_set_hidden(toast_container_, true);

    toast_label_ = lv_label_create(toast_container_);
    lv_label_set_text(toast_label_, "");
    lv_obj_set_style_text_color(toast_label_, lv_color_hex(bear::kBearWarmWhiteRgb888), 0);
    lv_obj_center(toast_label_);
}

void BearOverlayUi::RenderAvatarLocked(int64_t now_us) {
    if (avatar_pixels_ == nullptr || capsule_image_ == nullptr || !lv_obj_is_valid(capsule_image_)) {
        return;
    }
    const float dt = last_avatar_render_us_ > 0 ? static_cast<float>(now_us - last_avatar_render_us_) * 1e-6F : 0.033F;
    last_avatar_render_us_ = now_us;
    rig_.AdvanceSimulation(std::clamp(dt, 0.005F, 0.1F), static_cast<uint64_t>(now_us), preferences_, voice_);

    bear::BearRenderSnapshot snap = rig_.Snapshot(static_cast<uint64_t>(now_us));
    // Boost mini-capsule scale slightly so the iconic silhouette fills the 84px pill cleanly.
    constexpr float kMiniScale = 1.35F;
    const float cx = static_cast<float>(kAvatarSize) * 0.5F;
    const float cy = cx;
    const float image_center = static_cast<float>(avatar_descriptor_.header.w) * 0.5F;
    snap.center_x = image_center + (snap.center_x - cx) * kMiniScale;
    snap.center_y = image_center + (snap.center_y - cy) * kMiniScale;
    snap.base_radius *= kMiniScale;
    snap.body_x *= kMiniScale;
    snap.body_y *= kMiniScale;
    snap.eye_rx *= kMiniScale;
    for (int eye = 0; eye < 2; ++eye) {
        snap.eye_x[eye] = image_center + (snap.eye_x[eye] - cx) * kMiniScale;
        snap.eye_y[eye] = image_center + (snap.eye_y[eye] - cy) * kMiniScale;
        snap.eye_ry[eye] *= kMiniScale;
    }

    const bool voice_active = snap.voice_ring_alpha > 0.0F;
    const auto border_color = voice_active ? bear::kBearGreenRgb888 : kCapsuleBorderIdle;
    const int32_t border_width = voice_active ? 2 : 1;
    if (UsesBakedCapsule()) {
        bear::RenderBearCapsuleArgb8888(avatar_pixels_, kBakedSize, avatar_stride_bytes_, kCapsuleSize, border_color,
                                        static_cast<float>(border_width), true, kCapsuleWarmIvory, snap);
    } else {
        bear::RenderBearPrototypeRgb565(reinterpret_cast<uint16_t*>(avatar_pixels_), kAvatarSize, kAvatarSize,
                                        avatar_stride_bytes_ / sizeof(uint16_t), kCapsuleWarmIvory565, snap, true);
        lv_obj_set_style_border_width(capsule_root_, border_width, 0);
        lv_obj_set_style_border_color(capsule_root_, lv_color_hex(border_color), 0);
    }
    if (!WantsPresenterOverlayLocked()) {
        const auto& header = avatar_descriptor_.header;
        lv_draw_buf_t flush_buf{};
        if (lv_draw_buf_init(&flush_buf, header.w, header.h, static_cast<lv_color_format_t>(header.cf),
                             avatar_stride_bytes_, avatar_pixels_, avatar_descriptor_.data_size) == LV_RESULT_OK) {
            lv_draw_buf_flush_cache(&flush_buf, nullptr);
        }
        lv_obj_invalidate(capsule_image_);
    }
    avatar_dirty_ = false;
}

void BearOverlayUi::SetCapsuleVisible(bool visible, bear::BearMood mood, host_ui::SystemUiActionSink action_sink,
                                      void* action_context) {
    if (!visible) {
        state_.input_router.ClearOverlayTouchInterceptor(this);
        capsule_visible_.store(false, std::memory_order_release);
        pending_tap_.store(false, std::memory_order_release);
        pending_hold_.store(false, std::memory_order_release);
        portENTER_CRITICAL(&touch_lock_);
        layout_.CancelPointer();
        pointer_down_us_ = 0;
        hold_fired_ = false;
        portEXIT_CRITICAL(&touch_lock_);
        if (state_.display != nullptr && esp_lv_adapter_lock(-1) == ESP_OK) {
            if (capsule_timer_ != nullptr) {
                lv_timer_pause(capsule_timer_);
            }
            active_period_ = false;
            wake_timer_pending_.store(false, std::memory_order_release);
            action_sink_ = nullptr;
            action_context_ = nullptr;
            ClearPresenterOverlayLocked();
            if (capsule_root_ != nullptr && lv_obj_is_valid(capsule_root_)) {
                lv_obj_set_hidden(capsule_root_, true);
                platform::lvgl::RequestDisplayRefresh(state_.display);
            }
            esp_lv_adapter_unlock();
        } else {
            action_sink_ = nullptr;
            action_context_ = nullptr;
        }
        return;
    }

    if (state_.display == nullptr || esp_lv_adapter_lock(-1) != ESP_OK) {
        return;
    }
    if (!EnsureAvatarBuffer()) {
        esp_lv_adapter_unlock();
        return;
    }
    const int32_t screen_w = lv_display_get_horizontal_resolution(state_.display);
    const int32_t screen_h = lv_display_get_vertical_resolution(state_.display);
    portENTER_CRITICAL(&touch_lock_);
    if (!layout_initialized_) {
        layout_ = bear::BearCapsuleLayout(static_cast<float>(screen_w), static_cast<float>(screen_h),
                                          static_cast<float>(kCapsuleSize), static_cast<float>(kCapsuleSize));
        layout_initialized_ = true;
    }
    const bear::CapsulePosition pos = layout_.Position();
    portEXIT_CRITICAL(&touch_lock_);

    EnsureCapsuleCreatedLocked();
    const int64_t now_us = esp_timer_get_time();
    rig_.Configure(kAvatarSize, kAvatarSize, static_cast<uint64_t>(now_us));
    (void)rig_.SetMood(mood, static_cast<uint64_t>(now_us), preferences_);
    action_sink_ = action_sink;
    action_context_ = action_context;
    pending_tap_.store(false, std::memory_order_release);
    pending_hold_.store(false, std::memory_order_release);
    last_frame_us_ = now_us;
    last_avatar_render_us_ = now_us;
    active_period_ = false;

    if (capsule_root_ != nullptr) {
        (void)PositionCapsuleLocked(pos);
        lv_obj_set_hidden(capsule_root_, false);
        lv_obj_move_foreground(capsule_root_);
    }
    RenderAvatarLocked(now_us);
    if (capsule_timer_ == nullptr) {
        capsule_timer_ = lv_timer_create(CapsuleTimerCallback, kCapsuleIdlePeriodMs, this);
    } else {
        lv_timer_set_period(capsule_timer_, kCapsuleIdlePeriodMs);
        lv_timer_resume(capsule_timer_);
    }
    capsule_visible_.store(true, std::memory_order_release);
    SyncPresentationLocked();
    if (!WantsPresenterOverlayLocked()) {
        platform::lvgl::RequestDisplayRefresh(state_.display);
    }
    esp_lv_adapter_unlock();

    state_.input_router.BindOverlayTouchInterceptor(OnOverlayTouch, this);
}

void BearOverlayUi::UpdateCapsule(bear::BearMood mood, float speech_level) {
    if (state_.display == nullptr || esp_lv_adapter_lock(-1) != ESP_OK) {
        return;
    }
    const int64_t now_us = esp_timer_get_time();
    const auto level = static_cast<uint16_t>(std::clamp(speech_level, 0.0F, 1.0F) * 1000.0F);
    const bool listening = mood == bear::BearMood::kListening;
    avatar_dirty_ |= rig_.Mood() != mood || voice_.level_per_mille != level || voice_.listening != listening;
    voice_.listening = listening;
    voice_.level_per_mille = level;
    voice_.speaking = (voice_.level_per_mille > 0U && !voice_.listening);
    voice_.active = voice_.listening || voice_.speaking;
    voice_.idle = !voice_.active;
    (void)rig_.SetMood(mood, static_cast<uint64_t>(now_us), preferences_);
    if (capsule_visible_.load(std::memory_order_acquire)) {
        if (WantsPresenterOverlayLocked()) {
            (void)esp_lv_adapter_request_wake();
        } else {
            platform::lvgl::RequestPassiveDisplayRefresh(state_.display);
        }
    }
    esp_lv_adapter_unlock();
}

void BearOverlayUi::ShowToast(const char* text, uint32_t duration_ms) {
    if (text == nullptr || text[0] == '\0' || state_.display == nullptr) {
        return;
    }
    if (esp_lv_adapter_lock(-1) != ESP_OK) {
        return;
    }
    EnsureToastCreatedLocked();
    if (toast_container_ != nullptr && toast_label_ != nullptr) {
        toast_visible_ = true;
        SyncPresentationLocked();
        lv_label_set_text(toast_label_, text);
        lv_obj_set_hidden(toast_container_, false);
        lv_obj_move_foreground(toast_container_);
        if (toast_timer_ == nullptr) {
            toast_timer_ = lv_timer_create(ToastTimerCallback, duration_ms, this);
        } else {
            lv_timer_set_period(toast_timer_, duration_ms);
            lv_timer_reset(toast_timer_);
            lv_timer_resume(toast_timer_);
        }
        platform::lvgl::RequestDisplayRefresh(state_.display);
    }
    esp_lv_adapter_unlock();
}

void BearOverlayUi::HideAll() {
    SetCapsuleVisible(false, bear::BearMood::kIdle, nullptr, nullptr);
    if (state_.display != nullptr && esp_lv_adapter_lock(-1) == ESP_OK) {
        toast_visible_ = false;
        ClearPresenterOverlayLocked();
        if (capsule_timer_ != nullptr) {
            lv_timer_delete(capsule_timer_);
            capsule_timer_ = nullptr;
        }
        if (toast_timer_ != nullptr) {
            lv_timer_delete(toast_timer_);
            toast_timer_ = nullptr;
        }
        if (capsule_root_ != nullptr && lv_obj_is_valid(capsule_root_)) {
            lv_obj_delete(capsule_root_);
        }
        if (toast_container_ != nullptr && lv_obj_is_valid(toast_container_)) {
            lv_obj_delete(toast_container_);
        }
        capsule_root_ = nullptr;
        capsule_image_ = nullptr;
        toast_container_ = nullptr;
        toast_label_ = nullptr;
        esp_lv_adapter_unlock();
    }
}

bool BearOverlayUi::OnOverlayTouch(void* context, const device::TouchSample& sample) {
    return context != nullptr && static_cast<BearOverlayUi*>(context)->HandleTouchSample(sample);
}

bool BearOverlayUi::HandleTouchSample(const device::TouchSample& sample) {
    if (!capsule_visible_.load(std::memory_order_acquire)) {
        return false;
    }
    bool consumed = false;
    bool tapped = false;
    portENTER_CRITICAL(&touch_lock_);
    const bool was_active = layout_.IsPointerActive();
    const auto before = layout_.Position();
    const float x = static_cast<float>(sample.x);
    const float y = static_cast<float>(sample.y);
    if (sample.phase == device::TouchPhase::kDown) {
        if (!was_active && x >= before.x && x < before.x + kCapsuleSize && y >= before.y &&
            y < before.y + kCapsuleSize) {
            layout_.BeginPointer(x, y, sample.timestamp_us);
            pointer_down_us_ = esp_timer_get_time();
            hold_fired_ = false;
            consumed = true;
        }
    } else if (was_active && sample.phase == device::TouchPhase::kMove) {
        (void)layout_.MovePointer(x, y, sample.timestamp_us);
        if (layout_.IsDragging()) {
            pointer_down_us_ = 0;
        }
        consumed = true;
    } else if (was_active && sample.phase == device::TouchPhase::kUp) {
        const auto action = layout_.EndPointer(x, y, sample.timestamp_us);
        tapped = action == bear::BearCapsuleLayout::Action::kTap && !hold_fired_;
        pointer_released_us_ = esp_timer_get_time();
        pointer_down_us_ = 0;
        hold_fired_ = false;
        consumed = true;
    } else if (was_active && sample.phase == device::TouchPhase::kCancel) {
        layout_.CancelPointer();
        pointer_released_us_ = esp_timer_get_time();
        pointer_down_us_ = 0;
        hold_fired_ = false;
        consumed = true;
    }
    const auto after = layout_.Position();
    const bool changed = was_active != layout_.IsPointerActive() || before.x != after.x || before.y != after.y;
    portEXIT_CRITICAL(&touch_lock_);

    if (tapped) {
        pending_tap_.store(true, std::memory_order_release);
    }
    if (consumed && changed) {
        wake_timer_pending_.store(true, std::memory_order_release);
        // Only try-lock on the initial Down transition when the timer may still
        // be at its 33 ms idle period; subsequent Move/Up frames are already
        // paced at 12 ms without colliding on esp_lv_adapter_lock(0).
        if (!was_active && esp_lv_adapter_lock(0) == ESP_OK) {
            if (capsule_visible_.load(std::memory_order_acquire) && capsule_timer_ != nullptr) {
                lv_timer_resume(capsule_timer_);
                lv_timer_set_period(capsule_timer_, kCapsuleActivePeriodMs);
                active_period_ = true;
                lv_timer_ready(capsule_timer_);
            }
            esp_lv_adapter_unlock();
        }
        (void)esp_lv_adapter_request_wake();
    }
    return consumed;
}

void BearOverlayUi::CapsuleTimerCallback(lv_timer_t* timer) {
    auto* self = static_cast<BearOverlayUi*>(lv_timer_get_user_data(timer));
    if (self == nullptr || !self->capsule_visible_.load(std::memory_order_acquire) || self->state_.display == nullptr) {
        return;
    }
    const int64_t now_us = esp_timer_get_time();

    const bool input_changed = self->wake_timer_pending_.exchange(false, std::memory_order_acq_rel);
    portENTER_CRITICAL(&self->touch_lock_);
    // An immediately readied timer may run only microseconds after release.
    const int64_t step_start_us = std::max(self->last_frame_us_, self->pointer_released_us_);
    const float dt = static_cast<float>(now_us - step_start_us) * 1e-6F;
    self->layout_.Step(std::clamp(dt, 0.0F, 0.1F));
    const bear::CapsulePosition pos = self->layout_.Position();
    if (self->layout_.IsPointerActive() && !self->layout_.IsDragging() && !self->hold_fired_ &&
        self->pointer_down_us_ > 0 && (now_us - self->pointer_down_us_) >= kCapsuleHoldUs) {
        self->hold_fired_ = true;
        self->pending_hold_.store(true, std::memory_order_release);
    }
    const bool dragging = self->layout_.IsDragging();
    const bool want_fast = self->layout_.IsPointerActive() || self->layout_.IsSnapping();
    portEXIT_CRITICAL(&self->touch_lock_);

    const bool use_presenter = self->WantsPresenterOverlayLocked();
    bool moved = false;
    bool visibility_changed = false;
    if (use_presenter) {
        const int32_t ox = static_cast<int32_t>(std::lround(pos.x)) - kShadowPad;
        const int32_t oy = static_cast<int32_t>(std::lround(pos.y)) - kShadowPad;
        moved = !self->presenter_overlay_published_ || ox != self->published_overlay_x_ ||
                oy != self->published_overlay_y_;
        if (self->capsule_root_ != nullptr && lv_obj_is_valid(self->capsule_root_) &&
            !lv_obj_is_hidden(self->capsule_root_)) {
            lv_obj_set_hidden(self->capsule_root_, true);
            visibility_changed = true;
        }
    } else {
        if (self->presenter_overlay_published_) {
            self->ClearPresenterOverlayLocked();
        }
        if (self->capsule_root_ != nullptr && lv_obj_is_valid(self->capsule_root_)) {
            if (lv_obj_is_hidden(self->capsule_root_)) {
                lv_obj_set_hidden(self->capsule_root_, false);
                lv_obj_move_foreground(self->capsule_root_);
                visibility_changed = true;
            }
            moved = self->PositionCapsuleLocked(pos);
        }
    }

    if (!input_changed && !want_fast && !moved && !visibility_changed &&
        !self->pending_tap_.load(std::memory_order_acquire) &&
        !self->pending_hold_.load(std::memory_order_acquire) &&
        !platform::lvgl::ReportDisplayActivity(self->state_.display, platform::lvgl::DisplayActivityIntent::kPassive)) {
        self->last_frame_us_ = now_us;
        return;
    }

    if (want_fast != self->active_period_) {
        lv_timer_set_period(timer, want_fast ? kCapsuleActivePeriodMs : kCapsuleIdlePeriodMs);
        self->active_period_ = want_fast;
    }
    self->last_frame_us_ = now_us;

    const bool should_render_avatar =
        self->avatar_dirty_ ||
        (!dragging && (input_changed || !want_fast || now_us - self->last_avatar_render_us_ >= kAvatarRenderIntervalUs));
    if (should_render_avatar) {
        self->RenderAvatarLocked(now_us);
    }

    if (use_presenter) {
        if (should_render_avatar || moved) {
            (void)self->PublishPresenterOverlayLocked(pos);
        }
        if (visibility_changed) {
            platform::lvgl::RequestDisplayRefresh(self->state_.display);
        } else if (want_fast || input_changed || moved || self->voice_.active) {
            (void)esp_lv_adapter_request_wake();
        }
    } else if (input_changed || want_fast || moved || visibility_changed) {
        platform::lvgl::RequestDisplayRefresh(self->state_.display);
    } else {
        platform::lvgl::RequestPassiveDisplayRefresh(self->state_.display);
    }

    if (self->pending_hold_.exchange(false, std::memory_order_acq_rel) && self->action_sink_ != nullptr) {
        host_ui::SystemUiAction action{};
        action.type = host_ui::SystemUiActionType::kBearCapsuleHold;
        action.value = self->voice_.speaking ? 1U : (self->voice_.listening ? 2U : 0U);
        action.timestamp_us = static_cast<uint64_t>(now_us);
        self->action_sink_(self->action_context_, action);
    }
    if (self->pending_tap_.exchange(false, std::memory_order_acq_rel) && self->action_sink_ != nullptr) {
        host_ui::SystemUiAction action{};
        action.type = host_ui::SystemUiActionType::kReturnToBearHome;
        action.timestamp_us = static_cast<uint64_t>(now_us);
        self->action_sink_(self->action_context_, action);
    }
}

void BearOverlayUi::ToastTimerCallback(lv_timer_t* timer) {
    auto* self = static_cast<BearOverlayUi*>(lv_timer_get_user_data(timer));
    if (self == nullptr) {
        return;
    }
    self->toast_visible_ = false;
    if (self->toast_container_ != nullptr && lv_obj_is_valid(self->toast_container_)) {
        lv_obj_set_hidden(self->toast_container_, true);
        if (self->state_.display != nullptr) {
            platform::lvgl::RequestDisplayRefresh(self->state_.display);
        }
    }
    self->SyncPresentationLocked();
    lv_timer_pause(timer);
}

}  // namespace micropixel::host_ui::lvgl::square_common
