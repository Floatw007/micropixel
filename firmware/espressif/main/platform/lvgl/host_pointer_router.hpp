#ifndef MICROPIXEL_PLATFORM_LVGL_HOST_POINTER_ROUTER_HPP
#define MICROPIXEL_PLATFORM_LVGL_HOST_POINTER_ROUTER_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "device/contracts/input.hpp"
#include "esp_err.h"
#include "esp_lv_adapter.h"
#include "freertos/FreeRTOS.h"
#include "lvgl.h"
#include "platform/lvgl/host_pointer_event_queue.hpp"
#include "platform/lvgl/lvgl_wakeup.hpp"

namespace micropixel::platform::lvgl {

template <size_t QueueCapacity>
class HostPointerRouter final {
   public:
    static_assert(QueueCapacity >= 2U);
    using PointerReleasedSink = void (*)(void* context);

    // Must be called while the caller owns the LVGL lock. The router object
    // must then remain alive for at least as long as the created indev.
    [[nodiscard]] esp_err_t InitializeLocked(lv_display_t* display, PointerReleasedSink released_sink,
                                             void* released_context) {
        if (display == nullptr) {
            return ESP_ERR_INVALID_ARG;
        }
        if (indev_ != nullptr) {
            return ESP_ERR_INVALID_STATE;
        }
        display_ = display;
        released_sink_ = released_sink;
        released_context_ = released_context;
        indev_ = lv_indev_create();
        if (indev_ == nullptr) {
            return ESP_ERR_NO_MEM;
        }
        lv_indev_set_type(indev_, LV_INDEV_TYPE_POINTER);
        lv_indev_set_mode(indev_, LV_INDEV_MODE_TIMER);
        lv_timer_t* timer = lv_indev_get_read_timer(indev_);
        lv_timer_set_cb(timer, ReadIfPending);
        lv_timer_set_period(timer, 12U);
        lv_indev_set_read_cb(indev_, Read);
        lv_indev_set_user_data(indev_, this);
        lv_indev_set_display(indev_, display_);
        SetEnabledLocked(false);
        return ESP_OK;
    }

    [[nodiscard]] bool Inject(const device::TouchSample& sample) {
        portENTER_CRITICAL(&lock_);
        if (!enabled_) {
            portEXIT_CRITICAL(&lock_);
            return true;
        }
        const bool starts_touch = sample.phase == device::TouchPhase::kDown && !touch_active_;
        if (!starts_touch && (!touch_active_ || sample.id != touch_id_ || sample.phase == device::TouchPhase::kDown)) {
            portEXIT_CRITICAL(&lock_);
            return true;
        }

        // Reserve space for the matching release. Under sustained overload reject a
        // whole new gesture before accepting Down. Move records are always evictable.
        const bool has_room = !starts_touch || queue_.size() < QueueCapacity - 1U;
        const bool accepted = has_room && queue_.Push(sample) != HostPointerPushResult::kFull;
        if (accepted && starts_touch) {
            touch_active_ = true;
            touch_id_ = sample.id;
        } else if (accepted &&
                   (sample.phase == device::TouchPhase::kUp || sample.phase == device::TouchPhase::kCancel)) {
            touch_active_ = false;
            release_queued_ = true;
        }
        portEXIT_CRITICAL(&lock_);
        WakeReader();
        return accepted;
    }

    void SetEnabledLocked(bool enabled) {
        portENTER_CRITICAL(&lock_);
        queue_.Clear();
        wake_pending_.store(false, std::memory_order_release);
        pointer_state_ = LV_INDEV_STATE_RELEASED;
        touch_active_ = false;
        release_queued_ = false;
        enabled_ = enabled;
        portEXIT_CRITICAL(&lock_);
        if (indev_ != nullptr) {
            if (enabled) {
                lv_timer_resume(lv_indev_get_read_timer(indev_));
            } else {
                lv_timer_pause(lv_indev_get_read_timer(indev_));
            }
            lv_indev_enable(indev_, enabled);
            lv_indev_reset(indev_, nullptr);
        }
    }

    [[nodiscard]] bool Busy() {
        portENTER_CRITICAL(&lock_);
        const bool busy = touch_active_ || release_queued_ || !queue_.empty();
        portEXIT_CRITICAL(&lock_);
        return busy;
    }

    [[nodiscard]] lv_indev_t* indev() const { return indev_; }

   private:
    // The adapter notification only runs due timers. Keep the enabled indev timer
    // scheduled even between gestures so a failed try-lock cannot strand a Down.
    static void ReadIfPending(lv_timer_t* timer) {
        auto* indev = static_cast<lv_indev_t*>(lv_timer_get_user_data(timer));
        auto* self = static_cast<HostPointerRouter*>(lv_indev_get_user_data(indev));
        if (self->wake_pending_.load(std::memory_order_acquire) || self->pointer_state_ == LV_INDEV_STATE_PRESSED) {
            lv_indev_read(indev);
        }
    }

    static void Read(lv_indev_t* indev, lv_indev_data_t* data) {
        auto* router = static_cast<HostPointerRouter*>(lv_indev_get_user_data(indev));
        if (router == nullptr || data == nullptr) {
            return;
        }
        bool sample_read = false;
        bool pointer_released = false;
        portENTER_CRITICAL(&router->lock_);
        device::TouchSample sample{};
        if (router->queue_.Pop(sample)) {
            router->point_ = {.x = sample.x, .y = sample.y};
            router->pointer_state_ =
                sample.phase == device::TouchPhase::kDown || sample.phase == device::TouchPhase::kMove
                    ? LV_INDEV_STATE_PRESSED
                    : LV_INDEV_STATE_RELEASED;
            if (sample.phase == device::TouchPhase::kUp || sample.phase == device::TouchPhase::kCancel) {
                router->release_queued_ = false;
                pointer_released = true;
            }
            sample_read = true;
        }
        data->point = router->point_;
        data->state = router->enabled_ ? router->pointer_state_ : LV_INDEV_STATE_RELEASED;
        data->continue_reading = !router->queue_.empty();
        if (!data->continue_reading) router->wake_pending_.store(false, std::memory_order_release);
        portEXIT_CRITICAL(&router->lock_);
        if (sample_read && router->display_ != nullptr) {
            RequestDisplayRefresh(router->display_);
        }
        if (pointer_released && router->released_sink_ != nullptr) {
            router->released_sink_(router->released_context_);
        }
    }

    void WakeReader() {
        wake_pending_.store(true, std::memory_order_release);
        // The 12 ms ReadIfPending timer is resumed whenever Host pointer input
        // is enabled, so waking the adapter drains queue_ without calling
        // esp_lv_adapter_lock(0) (which logs ESP_LOGE whenever LVGL is busy).
        (void)esp_lv_adapter_request_wake();
    }

    std::atomic<bool> wake_pending_{};
    lv_display_t* display_{};
    lv_indev_t* indev_{};
    PointerReleasedSink released_sink_{};
    void* released_context_{};
    portMUX_TYPE lock_ = portMUX_INITIALIZER_UNLOCKED;
    HostPointerEventQueue<QueueCapacity> queue_{};
    lv_point_t point_{};
    lv_indev_state_t pointer_state_{LV_INDEV_STATE_RELEASED};
    uint32_t touch_id_{};
    bool enabled_{};
    bool touch_active_{};
    bool release_queued_{};
};

}  // namespace micropixel::platform::lvgl

#endif
