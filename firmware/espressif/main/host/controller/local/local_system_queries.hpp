#ifndef MICROPIXEL_HOST_CONTROLLER_LOCAL_LOCAL_SYSTEM_QUERIES_HPP
#define MICROPIXEL_HOST_CONTROLLER_LOCAL_LOCAL_SYSTEM_QUERIES_HPP

#include <cstdint>
#include <string_view>

#include "device/contracts/board_info.hpp"
#include "esp_timer.h"
#include "host/controller/control_dispatcher.hpp"
#include "host/controller/local/mpx1_protocol.hpp"
#include "host/logging/system_log_buffer.hpp"
#include "host/network/network.hpp"

namespace micropixel::firmware::local_control {

class LocalSystemQueries final {
   public:
    LocalSystemQueries(control::ControlDispatcher& controls, logging::SystemLogBuffer& system_logs,
                       const device::BoardInfo& board_info, host::network::Network& network);
    LocalSystemQueries(const LocalSystemQueries&) = delete;
    LocalSystemQueries& operator=(const LocalSystemQueries&) = delete;
    ~LocalSystemQueries();

    void HandleAppList(uint32_t request_id, std::string_view arguments, control::HostSnapshot* snapshot_workspace,
                       LocalCommandWorkspace& workspace, const Mpx1ResponseSink& responses);
    void HandleAppLastError(uint32_t request_id, std::string_view arguments, control::HostSnapshot* snapshot_workspace,
                            LocalCommandWorkspace& workspace, const Mpx1ResponseSink& responses);
    void HandleLogRead(uint32_t request_id, std::string_view arguments, LocalCommandWorkspace& workspace,
                       const Mpx1ResponseSink& responses);
    void HandleDeviceStatus(uint32_t request_id, std::string_view arguments,
                            control::HostSnapshot* snapshot_workspace, LocalCommandWorkspace& workspace,
                            const Mpx1ResponseSink& responses);
    void HandleTaskDiagnostics(uint32_t request_id, std::string_view arguments, LocalCommandWorkspace& workspace,
                               const Mpx1ResponseSink& responses);
    void HandleDeviceReboot(uint32_t request_id, std::string_view arguments, const Mpx1ResponseSink& responses);

   private:
    static void RestartTimerElapsed(void* context);

    control::ControlDispatcher& controls_;
    logging::SystemLogBuffer& system_logs_;
    const device::BoardInfo& board_info_;
    host::network::Network& network_;
    host::network::NetworkSnapshot network_workspace_{};
    esp_timer_handle_t restart_timer_{};
};

}  // namespace micropixel::firmware::local_control

#endif
