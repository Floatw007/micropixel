#ifndef MICROPIXEL_HOST_CONTROLLER_LOCAL_LOCAL_INSTALL_SESSION_HPP
#define MICROPIXEL_HOST_CONTROLLER_LOCAL_LOCAL_INSTALL_SESSION_HPP

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "device/contracts/local_control.hpp"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "host/controller/control_dispatcher.hpp"
#include "host/controller/local/mpx1_protocol.hpp"

namespace micropixel::firmware::local_control {

class LocalInstallSession final {
   public:
    LocalInstallSession(control::ControlDispatcher& controls, device::LocalControl& transport);
    LocalInstallSession(const LocalInstallSession&) = delete;
    LocalInstallSession& operator=(const LocalInstallSession&) = delete;
    ~LocalInstallSession();

    [[nodiscard]] bool EnsureTimerCreated();
    void HandleBegin(uint32_t request_id, std::string_view arguments, const Mpx1ResponseSink& responses);
    void HandleChunk(uint32_t request_id, std::string_view arguments, const Mpx1ResponseSink& responses);
    void HandleCommit(uint32_t request_id, std::string_view arguments, LocalCommandWorkspace& workspace,
                      const Mpx1ResponseSink& responses);
    void HandleAbort(uint32_t request_id, std::string_view arguments, const Mpx1ResponseSink& responses);
    void Abort();
    void ExpireIfNeeded(const Mpx1ResponseSink& responses);
    [[nodiscard]] bool Active() const { return data_ != nullptr; }

   private:
    static void TimeoutElapsed(void* context);
    [[nodiscard]] bool ArmTimeout(uint64_t delay_us);
    void DisarmTimeout();
    void ResetState();

    control::ControlDispatcher& controls_;
    device::LocalControl& transport_;
    esp_timer_handle_t install_timer_{};
    std::atomic<bool> timeout_due_{};

    uint32_t install_token_{};
    uint8_t* data_{};
    size_t size_{};
    size_t received_{};
    uint32_t request_id_{};
    TickType_t last_activity_{};
    std::array<char, control::kAppIdCapacity> app_id_{};
    std::array<uint8_t, 32U> sha256_{};
};

}  // namespace micropixel::firmware::local_control

#endif
