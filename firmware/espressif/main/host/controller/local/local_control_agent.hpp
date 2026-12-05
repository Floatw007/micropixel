#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "device/contracts/board_info.hpp"
#include "device/contracts/local_control.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "host/controller/control_dispatcher.hpp"
#include "host/controller/local/chunked_secret_transfer.hpp"
#include "host/controller/local/local_install_session.hpp"
#include "host/controller/local/local_system_queries.hpp"
#include "host/controller/local/mpx1_protocol.hpp"
#include "host/logging/system_log_buffer.hpp"
#include "host/network/network.hpp"
#include "host/voice/voice_engine.hpp"
#include "platform/network/managed_http_client.hpp"

namespace micropixel::firmware::local_control {

// Transport-independent MPX1 protocol handler. Boards supply the byte/line
// transport through the LocalControl device contract.
class LocalControlAgent final {
   public:
    LocalControlAgent(device::LocalControl& transport, control::ControlDispatcher& controls,
                      logging::SystemLogBuffer& system_logs, const device::BoardInfo& board_info,
                      host::network::Network& network, platform::network::ManagedHttpClient& managed_network,
                      host::voice::VoiceEngine& voice);
    ~LocalControlAgent();
    LocalControlAgent(const LocalControlAgent&) = delete;
    LocalControlAgent& operator=(const LocalControlAgent&) = delete;

    [[nodiscard]] bool Start();
    void Stop();

   private:
    static constexpr UBaseType_t kResponseQueueCapacity = 8U;

    static void ReceiveCommand(void* context, const char* command);
    static bool ProvideResponse(void* context, char* response, size_t capacity);
    static bool ReceiveHostResult(void* context, const control::HostResult& result);
    static bool QueueResponseCallback(void* context, uint32_t request_id, const char* status, const char* detail);
    static int32_t CommitTerminalProfile(void* context, std::span<const uint8_t> bytes);
    static int32_t CommitVoiceProfile(void* context, std::span<const uint8_t> bytes);

    void HandleCommand(const char* command);
    [[nodiscard]] bool PollResponse(char* response, size_t capacity);
    [[nodiscard]] bool HandleHostResult(const control::HostResult& result);
    [[nodiscard]] bool QueueResponse(uint32_t request_id, const char* status, const char* detail);
    [[nodiscard]] bool QueueHostCommand(
        uint32_t request_id, control::HostCommandType type, std::string_view app_id = {},
        const micropixel_system_launch_arguments_response_t* launch_arguments = nullptr);
    void HandleInputSequence(uint32_t request_id, std::string_view arguments);
    void HandleTerminalStatus(uint32_t request_id, std::string_view arguments);
    void HandleTerminalClear(uint32_t request_id, std::string_view arguments);
    void HandleVoiceStatus(uint32_t request_id, std::string_view arguments);
    void HandleVoiceClear(uint32_t request_id, std::string_view arguments);
    [[nodiscard]] Mpx1ResponseSink ResponseSink();

    device::LocalControl& transport_;
    control::ControlDispatcher& controls_;
    platform::network::ManagedHttpClient& managed_network_;
    host::voice::VoiceEngine& voice_;
    StaticQueue_t response_queue_storage_{};
    uint8_t* response_queue_bytes_{};
    QueueHandle_t response_queue_{};
    StaticSemaphore_t response_workspace_mutex_storage_{};
    SemaphoreHandle_t response_workspace_mutex_{};
    LocalCommandWorkspace* command_workspace_{};
    control::HostSnapshot* snapshot_workspace_{};
    LocalInstallSession install_session_;
    ChunkedSecretTransfer terminal_transfer_;
    ChunkedSecretTransfer voice_transfer_;
    LocalSystemQueries queries_;
    bool started_{};
};

}  // namespace micropixel::firmware::local_control
