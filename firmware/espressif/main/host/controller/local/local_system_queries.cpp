#include "host/controller/local/local_system_queries.hpp"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

namespace micropixel::firmware::local_control {
namespace {

constexpr char kTag[] = "local_control";

}  // namespace

LocalSystemQueries::LocalSystemQueries(control::ControlDispatcher& controls, logging::SystemLogBuffer& system_logs,
                                       const device::BoardInfo& board_info, host::network::Network& network)
    : controls_(controls), system_logs_(system_logs), board_info_(board_info), network_(network) {}

LocalSystemQueries::~LocalSystemQueries() {
    if (restart_timer_ != nullptr) {
        (void)esp_timer_stop_blocking(restart_timer_, portMAX_DELAY);
        (void)esp_timer_delete(restart_timer_);
        restart_timer_ = nullptr;
    }
}

void LocalSystemQueries::RestartTimerElapsed(void* context) {
    (void)context;
    esp_restart();
}

void LocalSystemQueries::HandleAppList(uint32_t request_id, std::string_view arguments,
                                       control::HostSnapshot* snapshot_workspace, LocalCommandWorkspace& workspace,
                                       const Mpx1ResponseSink& responses) {
    uint32_t offset = 0U;
    arguments = TrimLeft(arguments);
    if ((!arguments.empty() && !ParseUnsigned(TakeToken(arguments), offset)) || !TrimLeft(arguments).empty()) {
        (void)responses.Send(request_id, "ERROR", "invalid_offset");
        return;
    }
    if (snapshot_workspace == nullptr) {
        (void)responses.Send(request_id, "ERROR", "out_of_memory");
        return;
    }
    controls_.CopySnapshot(*snapshot_workspace);
    const control::CatalogSnapshot& catalog = snapshot_workspace->catalog;
    if (offset > catalog.count) {
        (void)responses.Send(request_id, "ERROR", "invalid_offset");
        return;
    }
    const uint32_t end = std::min(catalog.count, offset + kAppsPerPage);
    auto& detail = workspace.detail;
    std::memset(detail.data(), 0, detail.size());
    const int prefix_length =
        std::snprintf(detail.data(), detail.size(), "APP_LIST %" PRIu32 " %" PRIu32 " %" PRIu64 " %" PRIu64 " %" PRIu32,
                      end, catalog.count, catalog.store_used_bytes, catalog.store_total_bytes, end - offset);
    if (prefix_length <= 0 || static_cast<size_t>(prefix_length) >= detail.size()) {
        (void)responses.Send(request_id, "ERROR", "response_too_large");
        return;
    }
    size_t used = static_cast<size_t>(prefix_length);
    for (uint32_t index = offset; index < end; ++index) {
        const auto& app = catalog.apps[index];
        auto& encoded_name = workspace.encoded;
        std::memset(encoded_name.data(), 0, encoded_name.size());
        size_t encoded_size = 0U;
        const size_t name_size = ::strnlen(app.display_name.data(), app.display_name.size());
        if (mbedtls_base64_encode(encoded_name.data(), encoded_name.size(), &encoded_size,
                                  reinterpret_cast<const unsigned char*>(app.display_name.data()), name_size) != 0) {
            (void)responses.Send(request_id, "ERROR", "response_encoding_failed");
            return;
        }
        const bool active = std::strcmp(app.app_id.data(), snapshot_workspace->active_app_id.data()) == 0;
        const char* lifecycle =
            active && snapshot_workspace->lifecycle[0] != '\0' ? snapshot_workspace->lifecycle.data() : "not_running";
        std::array<char, 65U> sha256{};
        control::FormatSha256Hex(app.sha256, sha256);
        const int entry_length =
            std::snprintf(detail.data() + used, detail.size() - used, " %s,%" PRIu32 ",%.*s,%u,%s,%s,%s",
                          app.app_id.data(), app.bundle_size, static_cast<int>(encoded_size), encoded_name.data(),
                          active ? 1U : 0U, lifecycle, sha256.data(), app.version.data());
        if (entry_length <= 0 || static_cast<size_t>(entry_length) >= detail.size() - used) {
            (void)responses.Send(request_id, "ERROR", "response_too_large");
            return;
        }
        used += static_cast<size_t>(entry_length);
    }
    (void)responses.Send(request_id, "OK", detail.data());
}

void LocalSystemQueries::HandleAppLastError(uint32_t request_id, std::string_view arguments,
                                            control::HostSnapshot* snapshot_workspace, LocalCommandWorkspace& workspace,
                                            const Mpx1ResponseSink& responses) {
    if (!TrimLeft(arguments).empty()) {
        (void)responses.Send(request_id, "ERROR", "invalid_arguments");
        return;
    }
    if (snapshot_workspace == nullptr) {
        (void)responses.Send(request_id, "ERROR", "out_of_memory");
        return;
    }
    controls_.CopySnapshot(*snapshot_workspace);
    if (!snapshot_workspace->has_last_app_diagnostic) {
        (void)responses.Send(request_id, "OK", "APP_ERROR NONE");
        return;
    }
    const control::AppDiagnostic& diagnostic = snapshot_workspace->last_app_diagnostic;
    auto& encoded_detail = workspace.encoded;
    std::memset(encoded_detail.data(), 0, encoded_detail.size());
    size_t encoded_size = 0U;
    const size_t detail_size = ::strnlen(diagnostic.detail.data(), diagnostic.detail.size());
    if (mbedtls_base64_encode(encoded_detail.data(), encoded_detail.size(), &encoded_size,
                              reinterpret_cast<const unsigned char*>(diagnostic.detail.data()), detail_size) != 0) {
        (void)responses.Send(request_id, "ERROR", "response_encoding_failed");
        return;
    }
    auto& detail = workspace.detail;
    std::memset(detail.data(), 0, detail.size());
    const int length =
        std::snprintf(detail.data(), detail.size(), "APP_ERROR %s %s %s %u %" PRId32 " %.*s", diagnostic.app_id.data(),
                      diagnostic.phase.data(), diagnostic.code.data(), diagnostic.has_exit_code ? 1U : 0U,
                      diagnostic.exit_code, static_cast<int>(encoded_size), encoded_detail.data());
    if (length <= 0 || static_cast<size_t>(length) >= detail.size()) {
        (void)responses.Send(request_id, "ERROR", "response_too_large");
        return;
    }
    (void)responses.Send(request_id, "OK", detail.data());
}

void LocalSystemQueries::HandleLogRead(uint32_t request_id, std::string_view arguments,
                                       LocalCommandWorkspace& workspace, const Mpx1ResponseSink& responses) {
    const std::string_view session = TakeToken(arguments);
    const std::string_view sequence_text = TakeToken(arguments);
    const std::string_view source_text = TakeToken(arguments);
    uint64_t after_sequence = 0U;
    logging::LogSourceFilter source_filter{};
    if (session.empty() || !ParseUnsigned(sequence_text, after_sequence) ||
        !logging::ParseLogSourceFilter(source_text, source_filter) || !TrimLeft(arguments).empty()) {
        (void)responses.Send(request_id, "ERROR", "invalid_cursor");
        return;
    }
    std::array<char, control::kCommandIdCapacity> session_text{};
    if (session != "-") {
        if (session.size() >= session_text.size()) {
            (void)responses.Send(request_id, "ERROR", "invalid_cursor");
            return;
        }
        std::snprintf(session_text.data(), session_text.size(), "%.*s", static_cast<int>(session.size()),
                      session.data());
    }
    const logging::SystemLogBuffer::Page page =
        system_logs_.ReadOne(session == "-" ? nullptr : session_text.data(), after_sequence, source_filter);
    const char* current_session = page.session_id[0] != '\0' ? page.session_id.data() : "-";
    auto& detail = workspace.detail;
    std::memset(detail.data(), 0, detail.size());
    if (!page.has_entry) {
        std::snprintf(detail.data(), detail.size(), "LOG_PAGE %s %" PRIu64 " %u %u 0", current_session,
                      page.next_sequence, page.truncated ? 1U : 0U, page.has_more ? 1U : 0U);
        (void)responses.Send(request_id, "OK", detail.data());
        return;
    }
    auto& encoded_message = workspace.encoded;
    std::memset(encoded_message.data(), 0, encoded_message.size());
    size_t encoded_size = 0U;
    const size_t message_size = ::strnlen(page.entry.message.data(), page.entry.message.size());
    if (mbedtls_base64_encode(encoded_message.data(), encoded_message.size(), &encoded_size,
                              reinterpret_cast<const unsigned char*>(page.entry.message.data()), message_size) != 0) {
        (void)responses.Send(request_id, "ERROR", "response_encoding_failed");
        return;
    }
    const char* app_id = page.entry.app_id[0] != '\0' ? page.entry.app_id.data() : "-";
    const int length = std::snprintf(
        detail.data(), detail.size(), "LOG_PAGE %s %" PRIu64 " %u %u 1 %" PRIu64 " %" PRIu64 " %" PRIu32 " %s %s %.*s",
        current_session, page.next_sequence, page.truncated ? 1U : 0U, page.has_more ? 1U : 0U, page.entry.sequence,
        page.entry.timestamp_us, page.entry.level, logging::LogSourceText(page.entry.source), app_id,
        static_cast<int>(encoded_size), encoded_message.data());
    if (length <= 0 || static_cast<size_t>(length) >= detail.size()) {
        (void)responses.Send(request_id, "ERROR", "response_too_large");
        return;
    }
    (void)responses.Send(request_id, "OK", detail.data());
}

void LocalSystemQueries::HandleDeviceStatus(uint32_t request_id, std::string_view arguments,
                                            control::HostSnapshot* snapshot_workspace, LocalCommandWorkspace& workspace,
                                            const Mpx1ResponseSink& responses) {
    if (!TrimLeft(arguments).empty() || snapshot_workspace == nullptr) {
        (void)responses.Send(request_id, "ERROR",
                             snapshot_workspace == nullptr ? "out_of_memory" : "invalid_arguments");
        return;
    }
    controls_.CopySnapshot(*snapshot_workspace);
    const esp_app_desc_t* firmware = esp_app_get_description();
    network_.CopySnapshot(network_workspace_);
    const auto& network = network_workspace_;
    auto encode = [](const char* source, auto& output, size_t& encoded_size) {
        const char* text = source != nullptr ? source : "";
        return mbedtls_base64_encode(output.data(), output.size(), &encoded_size,
                                     reinterpret_cast<const unsigned char*>(text), std::strlen(text)) == 0;
    };
    std::array<unsigned char, 96U> version{};
    std::array<unsigned char, 96U> board{};
    std::array<unsigned char, 96U> chip{};
    size_t version_size = 0U;
    size_t board_size = 0U;
    size_t chip_size = 0U;
    if (!encode(firmware != nullptr ? firmware->version : "unknown", version, version_size) ||
        !encode(board_info_.board, board, board_size) || !encode(board_info_.host_chip, chip, chip_size)) {
        (void)responses.Send(request_id, "ERROR", "response_encoding_failed");
        return;
    }
    auto& detail = workspace.detail;
    std::memset(detail.data(), 0, detail.size());
    const char* active_app =
        snapshot_workspace->active_app_id[0] != '\0' ? snapshot_workspace->active_app_id.data() : "-";
    const int length =
        std::snprintf(detail.data(), detail.size(),
                      "DEVICE_STATUS %.*s %.*s %.*s %" PRIu64 " %s %s %" PRIu32 " %" PRIu64 " %" PRIu64
                      " %zu %zu %" PRIu32 " %" PRIu32 " %u %u %u",
                      static_cast<int>(version_size), version.data(), static_cast<int>(board_size), board.data(),
                      static_cast<int>(chip_size), chip.data(), static_cast<uint64_t>(esp_timer_get_time() / 1000),
                      active_app, snapshot_workspace->lifecycle.data(), snapshot_workspace->catalog.count,
                      snapshot_workspace->catalog.store_used_bytes, snapshot_workspace->catalog.store_total_bytes,
                      heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                      heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT), board_info_.display.width_pixels,
                      board_info_.display.height_pixels, network.available ? 1U : 0U, network.enabled ? 1U : 0U,
                      network.connected ? 1U : 0U);
    if (length <= 0 || static_cast<size_t>(length) >= detail.size()) {
        (void)responses.Send(request_id, "ERROR", "response_too_large");
        return;
    }
    (void)responses.Send(request_id, "OK", detail.data());
}

void LocalSystemQueries::HandleTaskDiagnostics(uint32_t request_id, std::string_view arguments,
                                               LocalCommandWorkspace& workspace, const Mpx1ResponseSink& responses) {
    uint32_t offset = 0U;
    arguments = TrimLeft(arguments);
    if ((!arguments.empty() && !ParseUnsigned(TakeToken(arguments), offset)) || !TrimLeft(arguments).empty()) {
        (void)responses.Send(request_id, "ERROR", "invalid_offset");
        return;
    }
#if configUSE_TRACE_FACILITY == 1
    constexpr UBaseType_t kTaskCapacity = 48U;
    auto* tasks = static_cast<TaskStatus_t*>(
        heap_caps_calloc(kTaskCapacity, sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (tasks == nullptr) {
        (void)responses.Send(request_id, "ERROR", "out_of_memory");
        return;
    }
    configRUN_TIME_COUNTER_TYPE total_runtime{};
    const UBaseType_t total_count = uxTaskGetNumberOfTasks();
    const UBaseType_t count = uxTaskGetSystemState(tasks, kTaskCapacity, &total_runtime);
    if (offset > count) {
        heap_caps_free(tasks);
        (void)responses.Send(request_id, "ERROR", "invalid_offset");
        return;
    }
    const uint32_t next_offset = offset < count ? offset + 1U : offset;
    auto& detail = workspace.detail;
    std::memset(detail.data(), 0, detail.size());
    int length =
        std::snprintf(detail.data(), detail.size(), "TASK_PAGE 1 %" PRIu32 " %u %u %u %" PRIu64 " %u", next_offset,
                      static_cast<unsigned>(count), static_cast<unsigned>(total_count), total_count > count ? 1U : 0U,
                      static_cast<uint64_t>(total_runtime), offset < count ? 1U : 0U);
    if (length > 0 && offset < count) {
        const TaskStatus_t& task = tasks[offset];
        std::array<unsigned char, 40U> encoded_name{};
        size_t encoded_size = 0U;
        const char* name = task.pcTaskName != nullptr ? task.pcTaskName : "unknown";
        if (mbedtls_base64_encode(encoded_name.data(), encoded_name.size(), &encoded_size,
                                  reinterpret_cast<const unsigned char*>(name), std::strlen(name)) != 0) {
            length = -1;
        } else {
            length +=
                std::snprintf(detail.data() + length, detail.size() - static_cast<size_t>(length),
                              " %.*s,%u,%u,%u,%u,%" PRIu64 ",%" PRIu32, static_cast<int>(encoded_size),
                              encoded_name.data(), static_cast<unsigned>(task.xTaskNumber),
                              static_cast<unsigned>(task.eCurrentState), static_cast<unsigned>(task.uxCurrentPriority),
                              static_cast<unsigned>(task.uxBasePriority), static_cast<uint64_t>(task.ulRunTimeCounter),
                              static_cast<uint32_t>(task.usStackHighWaterMark) * sizeof(StackType_t));
        }
    }
    heap_caps_free(tasks);
    if (length <= 0 || static_cast<size_t>(length) >= detail.size()) {
        (void)responses.Send(request_id, "ERROR", "response_encoding_failed");
        return;
    }
    (void)responses.Send(request_id, "OK", detail.data());
#else
    (void)workspace;
    (void)offset;
    (void)responses.Send(request_id, "OK", "TASK_PAGE 0 0 0 0 0 0 0");
#endif
}

void LocalSystemQueries::HandleDeviceReboot(uint32_t request_id, std::string_view arguments,
                                            const Mpx1ResponseSink& responses) {
    if (!TrimLeft(arguments).empty()) {
        (void)responses.Send(request_id, "ERROR", "invalid_arguments");
        return;
    }
    if (restart_timer_ == nullptr) {
        esp_timer_create_args_t timer_arguments{};
        timer_arguments.callback = RestartTimerElapsed;
        timer_arguments.arg = this;
        timer_arguments.dispatch_method = ESP_TIMER_TASK;
        timer_arguments.name = "local_restart";
        timer_arguments.skip_unhandled_events = true;
        if (esp_timer_create(&timer_arguments, &restart_timer_) != ESP_OK) {
            (void)responses.Send(request_id, "ERROR", "restart_unavailable");
            return;
        }
    }
    if (!responses.Send(request_id, "OK", "RESULT rebooting")) return;
    if (esp_timer_start_once(restart_timer_, 500U * 1000U) != ESP_OK) {
        ESP_LOGE(kTag, "local reboot timer could not be armed");
    }
}

}  // namespace micropixel::firmware::local_control
