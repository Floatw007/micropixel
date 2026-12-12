#ifndef MICROPIXEL_HOST_VOICE_HOST_VOICE_COMMANDS_HPP
#define MICROPIXEL_HOST_VOICE_HOST_VOICE_COMMANDS_HPP

#include <atomic>
#include <cstdint>

#include "abi/micropixel_abi.h"
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

namespace micropixel::host::voice {

// Host-only MultiNet7 offline command IDs kept separate from Guest ABI 1..4.
inline constexpr uint8_t kHostLocalCommandBrightnessUp = 101U;
inline constexpr uint8_t kHostLocalCommandBrightnessDown = 102U;
inline constexpr uint8_t kHostLocalCommandGoHome = 103U;
inline constexpr uint8_t kHostLocalCommandExitApp = 104U;

[[nodiscard]] constexpr bool IsValidHostLocalCommand(int id) {
    return (id >= MICROPIXEL_VOICE_LOCAL_COMMAND_SLEEP && id <= MICROPIXEL_VOICE_LOCAL_COMMAND_VOLUME_DOWN) ||
           (id >= kHostLocalCommandBrightnessUp && id <= kHostLocalCommandExitApp);
}

namespace detail {
inline std::atomic<bool> g_host_continuous_listening_enabled{true};
#ifdef ESP_PLATFORM
inline std::atomic<uintptr_t> g_host_voice_call_task{0U};
#else
inline uint32_t& HostVoiceCallDepth() {
    static thread_local uint32_t depth = 0U;
    return depth;
}
#endif
}  // namespace detail

inline void SetHostContinuousListeningEnabled(bool enabled) {
    detail::g_host_continuous_listening_enabled.store(enabled, std::memory_order_release);
}

[[nodiscard]] inline bool HostContinuousListeningEnabled() {
    return detail::g_host_continuous_listening_enabled.load(std::memory_order_acquire);
}

[[nodiscard]] inline bool IsHostVoiceCallActive() {
#ifdef ESP_PLATFORM
    const uintptr_t self = reinterpret_cast<uintptr_t>(xTaskGetCurrentTaskHandle());
    return self != 0U && detail::g_host_voice_call_task.load(std::memory_order_acquire) == self;
#else
    return detail::HostVoiceCallDepth() > 0U;
#endif
}

// Binds Host voice ownership to the active Host task/thread call stack without
// destructive global consumption, preventing concurrent Guest calls from stealing it.
class ScopedHostVoiceCall final {
   public:
    ScopedHostVoiceCall() {
#ifdef ESP_PLATFORM
        const uintptr_t self = reinterpret_cast<uintptr_t>(xTaskGetCurrentTaskHandle());
        if (self == 0U) {
            return;
        }
        uintptr_t expected = 0U;
        if (detail::g_host_voice_call_task.compare_exchange_strong(expected, self, std::memory_order_acq_rel)) {
            acquired_ = true;
        }
#else
        ++detail::HostVoiceCallDepth();
        acquired_ = true;
#endif
    }

    ~ScopedHostVoiceCall() {
#ifdef ESP_PLATFORM
        if (acquired_) {
            detail::g_host_voice_call_task.store(0U, std::memory_order_release);
        }
#else
        if (acquired_) {
            --detail::HostVoiceCallDepth();
        }
#endif
    }

    ScopedHostVoiceCall(const ScopedHostVoiceCall&) = delete;
    ScopedHostVoiceCall& operator=(const ScopedHostVoiceCall&) = delete;

   private:
    bool acquired_{false};
};

}  // namespace micropixel::host::voice

#endif
