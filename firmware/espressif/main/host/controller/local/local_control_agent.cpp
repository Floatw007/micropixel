#include "host/controller/local/local_control_agent.hpp"

#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <memory>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

namespace micropixel::firmware::local_control {
namespace {

constexpr char kTag[] = "local_control";
constexpr TickType_t kHostCommandTimeout = pdMS_TO_TICKS(5U * 60U * 1000U);

bool JsonUnsigned(const cJSON* object, const char* name, uint32_t maximum, uint32_t& value, uint32_t fallback = 0U) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, name);
    if (item == nullptr) {
        value = fallback;
        return true;
    }
    if (!cJSON_IsNumber(item) || item->valuedouble < 0.0 || item->valuedouble > maximum ||
        item->valuedouble != static_cast<double>(static_cast<uint32_t>(item->valuedouble))) {
        return false;
    }
    value = static_cast<uint32_t>(item->valuedouble);
    return true;
}

const char* JsonText(const cJSON* object, const char* name) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, name);
    return cJSON_IsString(item) ? cJSON_GetStringValue(item) : nullptr;
}

}  // namespace

LocalControlAgent::LocalControlAgent(device::LocalControl& transport, control::ControlDispatcher& controls,
                                     logging::SystemLogBuffer& system_logs, const device::BoardInfo& board_info,
                                     host::network::Network& network,
                                     platform::network::ManagedHttpClient& managed_network,
                                     host::voice::VoiceEngine& voice)
    : transport_(transport),
      controls_(controls),
      managed_network_(managed_network),
      voice_(voice),
      install_session_(controls, transport),
      terminal_transfer_(kTerminalSecretTransferConfig),
      voice_transfer_(kVoiceSecretTransferConfig),
      queries_(controls, system_logs, board_info, network) {
    response_queue_bytes_ = static_cast<uint8_t*>(
        heap_caps_calloc(kResponseQueueCapacity, sizeof(LocalResponseBuffer), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    void* command_workspace_storage =
        heap_caps_calloc(1U, sizeof(LocalCommandWorkspace), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (command_workspace_storage != nullptr) {
        command_workspace_ = std::construct_at(static_cast<LocalCommandWorkspace*>(command_workspace_storage));
    }
    void* snapshot_storage = heap_caps_calloc(1U, sizeof(control::HostSnapshot), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (snapshot_storage != nullptr) {
        snapshot_workspace_ = std::construct_at(static_cast<control::HostSnapshot*>(snapshot_storage));
    }
    response_workspace_mutex_ = xSemaphoreCreateMutexStatic(&response_workspace_mutex_storage_);
    if (response_queue_bytes_ != nullptr && command_workspace_ != nullptr && snapshot_workspace_ != nullptr &&
        response_workspace_mutex_ != nullptr) {
        response_queue_ = xQueueCreateStatic(kResponseQueueCapacity, sizeof(LocalResponseBuffer), response_queue_bytes_,
                                             &response_queue_storage_);
        ESP_LOGI(kTag, "local control workspaces allocated in PSRAM: queue=%zu command=%zu snapshot=%zu bytes",
                 sizeof(LocalResponseBuffer) * kResponseQueueCapacity, sizeof(*command_workspace_),
                 sizeof(*snapshot_workspace_));
    } else {
        ESP_LOGE(kTag, "local control requires %zu bytes of PSRAM workspaces",
                 sizeof(LocalResponseBuffer) * kResponseQueueCapacity + sizeof(LocalCommandWorkspace) +
                     sizeof(control::HostSnapshot));
    }
}

LocalControlAgent::~LocalControlAgent() {
    Stop();
    terminal_transfer_.Abort();
    voice_transfer_.Abort();
    if (snapshot_workspace_ != nullptr) {
        std::destroy_at(snapshot_workspace_);
        heap_caps_free(snapshot_workspace_);
        snapshot_workspace_ = nullptr;
    }
    if (command_workspace_ != nullptr) {
        std::destroy_at(command_workspace_);
        heap_caps_free(command_workspace_);
        command_workspace_ = nullptr;
    }
    heap_caps_free(response_queue_bytes_);
    response_queue_bytes_ = nullptr;
}

bool LocalControlAgent::Start() {
    if (started_ || response_queue_ == nullptr) return started_;
    if (!install_session_.EnsureTimerCreated()) return false;
    controls_.SetLocalResultSink(ReceiveHostResult, this);
    transport_.Bind(ReceiveCommand, ProvideResponse, this);
    started_ = true;
    ESP_LOGI(kTag, "local control ready; protocol=MPX1");
    return true;
}

void LocalControlAgent::Stop() {
    if (!started_) return;
    transport_.Unbind(this);
    controls_.SetLocalResultSink(nullptr, nullptr);
    install_session_.Abort();
    terminal_transfer_.Abort();
    voice_transfer_.Abort();
    started_ = false;
}

void LocalControlAgent::ReceiveCommand(void* context, const char* command) {
    static_cast<LocalControlAgent*>(context)->HandleCommand(command);
}

bool LocalControlAgent::ProvideResponse(void* context, char* response, size_t capacity) {
    return static_cast<LocalControlAgent*>(context)->PollResponse(response, capacity);
}

bool LocalControlAgent::ReceiveHostResult(void* context, const control::HostResult& result) {
    return static_cast<LocalControlAgent*>(context)->HandleHostResult(result);
}

bool LocalControlAgent::QueueResponseCallback(void* context, uint32_t request_id, const char* status,
                                              const char* detail) {
    return static_cast<LocalControlAgent*>(context)->QueueResponse(request_id, status, detail);
}

int32_t LocalControlAgent::CommitTerminalProfile(void* context, std::span<const uint8_t> bytes) {
    return static_cast<LocalControlAgent*>(context)->managed_network_.Configure(bytes);
}

int32_t LocalControlAgent::CommitVoiceProfile(void* context, std::span<const uint8_t> bytes) {
    return static_cast<LocalControlAgent*>(context)->voice_.Configure(bytes);
}

Mpx1ResponseSink LocalControlAgent::ResponseSink() {
    return {.queue_response = QueueResponseCallback, .context = this};
}

bool LocalControlAgent::QueueResponse(uint32_t request_id, const char* status, const char* detail) {
    if (response_queue_ == nullptr || response_workspace_mutex_ == nullptr || command_workspace_ == nullptr ||
        status == nullptr || detail == nullptr || xSemaphoreTake(response_workspace_mutex_, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    LocalResponseBuffer& response = command_workspace_->response;
    std::memset(response.text.data(), 0, response.text.size());
    const int length =
        std::snprintf(response.text.data(), response.text.size(), "MPX1 %" PRIu32 " %s %s", request_id, status, detail);
    if (length <= 0 || static_cast<size_t>(length) >= response.text.size()) {
        (void)xSemaphoreGive(response_workspace_mutex_);
        return false;
    }
    const bool queued = xQueueSend(response_queue_, &response, 0U) == pdTRUE;
    (void)xSemaphoreGive(response_workspace_mutex_);
    if (!queued) return false;
    transport_.NotifyResponseReady();
    return true;
}

bool LocalControlAgent::PollResponse(char* response, size_t capacity) {
    install_session_.ExpireIfNeeded(ResponseSink());
    if (response == nullptr || capacity == 0U || response_queue_ == nullptr || command_workspace_ == nullptr) {
        return false;
    }
    LocalResponseBuffer& queued = command_workspace_->poll_response;
    if (xQueueReceive(response_queue_, &queued, 0U) != pdTRUE) return false;
    std::snprintf(response, capacity, "%s", queued.text.data());
    return true;
}

bool LocalControlAgent::HandleHostResult(const control::HostResult& result) {
    if (result.source != control::ControlSource::kLocal) return false;
    uint32_t request_id = 0U;
    const std::string_view command_id(result.command_id.data());
    if (!command_id.starts_with("usb:") || !ParseUnsigned(command_id.substr(4U), request_id)) return false;
    if (!result.ok) return QueueResponse(request_id, "ERROR", result.message.data());
    std::array<char, 160U> detail{};
    std::snprintf(detail.data(), detail.size(), "RESULT %s", result.message.data());
    return QueueResponse(request_id, "OK", detail.data());
}

bool LocalControlAgent::QueueHostCommand(uint32_t request_id, control::HostCommandType type, std::string_view app_id,
                                         const micropixel_system_launch_arguments_response_t* launch_arguments) {
    if (command_workspace_ == nullptr) {
        (void)QueueResponse(request_id, "ERROR", "out_of_memory");
        return false;
    }
    control::HostCommand& command = command_workspace_->host_command;
    ResetHostCommand(command);
    std::snprintf(command.command_id.data(), command.command_id.size(), "usb:%" PRIu32, request_id);
    command.source = control::ControlSource::kLocal;
    command.type = type;
    command.deadline_ticks = xTaskGetTickCount() + kHostCommandTimeout;
    if (!app_id.empty()) {
        std::snprintf(command.app_id.data(), command.app_id.size(), "%.*s", static_cast<int>(app_id.size()),
                      app_id.data());
    }
    if (launch_arguments != nullptr) command.launch_arguments = *launch_arguments;
    if (!controls_.QueueLocalCommand(command)) {
        (void)QueueResponse(request_id, "ERROR", "device_busy");
        return false;
    }
    return true;
}

void LocalControlAgent::HandleInputSequence(uint32_t request_id, std::string_view arguments) {
    const std::string_view encoded = TakeToken(arguments);
    if (encoded.empty() || encoded.size() > 4096U || !TrimLeft(arguments).empty()) {
        (void)QueueResponse(request_id, "ERROR", "invalid_input_sequence");
        return;
    }
    if (command_workspace_ == nullptr) {
        (void)QueueResponse(request_id, "ERROR", "out_of_memory");
        return;
    }
    constexpr size_t kDecodedCapacity = 3072U;
    auto* decoded =
        static_cast<unsigned char*>(heap_caps_malloc(kDecodedCapacity + 1U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (decoded == nullptr) {
        (void)QueueResponse(request_id, "ERROR", "out_of_memory");
        return;
    }
    size_t decoded_size = 0U;
    const int decode_status =
        mbedtls_base64_decode(decoded, kDecodedCapacity, &decoded_size,
                              reinterpret_cast<const unsigned char*>(encoded.data()), encoded.size());
    if (decode_status != 0 || decoded_size == 0U || decoded_size > kDecodedCapacity) {
        heap_caps_free(decoded);
        (void)QueueResponse(request_id, "ERROR", "invalid_input_sequence");
        return;
    }
    decoded[decoded_size] = '\0';
    cJSON* root = cJSON_ParseWithLength(reinterpret_cast<const char*>(decoded), decoded_size);
    heap_caps_free(decoded);
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        (void)QueueResponse(request_id, "ERROR", "invalid_input_sequence");
        return;
    }
    const int count = cJSON_GetArraySize(root);
    control::HostCommand& command = command_workspace_->host_command;
    ResetHostCommand(command);
    std::snprintf(command.command_id.data(), command.command_id.size(), "usb:%" PRIu32, request_id);
    command.source = control::ControlSource::kLocal;
    command.type = control::HostCommandType::kInputSequence;
    command.deadline_ticks = xTaskGetTickCount() + kHostCommandTimeout;
    bool valid = count > 0 && count <= static_cast<int>(command.operations.size());
    uint32_t total_delay_ms = 0U;
    for (int index = 0; valid && index < count; ++index) {
        const cJSON* source = cJSON_GetArrayItem(root, index);
        auto& operation = command.operations[static_cast<size_t>(index)];
        uint32_t delay_ms = 0U;
        const char* type = cJSON_IsObject(source) ? JsonText(source, "type") : nullptr;
        valid =
            type != nullptr && JsonUnsigned(source, "delayMs", 5000U, delay_ms) && total_delay_ms <= 60000U - delay_ms;
        total_delay_ms += delay_ms;
        operation.delay_ms = delay_ms;
        if (!valid) break;
        if (std::strcmp(type, "touch") == 0) {
            uint32_t id = 0U;
            uint32_t x = 0U;
            uint32_t y = 0U;
            uint32_t pressure = 0U;
            valid = ParseTouchPhase(JsonText(source, "phase"), operation.touch.phase) &&
                    JsonUnsigned(source, "id", UINT32_MAX, id) && JsonUnsigned(source, "x", INT32_MAX, x) &&
                    JsonUnsigned(source, "y", INT32_MAX, y) &&
                    JsonUnsigned(source, "pressurePerMille", 1000U, pressure);
            operation.type = control::SequenceOperationType::kTouch;
            operation.touch.id = id;
            operation.touch.x = static_cast<int32_t>(x);
            operation.touch.y = static_cast<int32_t>(y);
            operation.touch.pressure_per_mille = static_cast<uint16_t>(pressure);
        } else if (std::strcmp(type, "key") == 0) {
            uint32_t repeat_count = 0U;
            valid = ParseKeyCode(JsonText(source, "code"), operation.key.code) &&
                    ParseKeyPhase(JsonText(source, "phase"), operation.key.phase) &&
                    JsonUnsigned(source, "repeatCount", 1000U, repeat_count) &&
                    ((operation.key.phase == device::KeyPhase::kRepeat) == (repeat_count != 0U));
            operation.type = control::SequenceOperationType::kKey;
            operation.key.repeat_count = repeat_count;
        } else {
            valid = false;
        }
    }
    cJSON_Delete(root);
    if (!valid) {
        (void)QueueResponse(request_id, "ERROR", "invalid_input_sequence");
        return;
    }
    command.operation_count = static_cast<uint32_t>(count);
    if (!controls_.QueueLocalCommand(command)) (void)QueueResponse(request_id, "ERROR", "device_busy");
}

void LocalControlAgent::HandleTerminalStatus(uint32_t request_id, std::string_view arguments) {
    if (!TrimLeft(arguments).empty()) {
        (void)QueueResponse(request_id, "ERROR", "invalid_arguments");
        return;
    }
    const auto status = managed_network_.ProfileStatus();
    std::array<unsigned char, 348U> encoded_origin{};
    std::array<unsigned char, 92U> encoded_app_id{};
    size_t origin_size = 0U;
    size_t app_id_size = 0U;
    const size_t origin_length = std::strlen(status.origin.data());
    const size_t app_id_length = std::strlen(status.allowed_app_id.data());
    if ((origin_length != 0U &&
         mbedtls_base64_encode(encoded_origin.data(), encoded_origin.size() - 1U, &origin_size,
                               reinterpret_cast<const unsigned char*>(status.origin.data()), origin_length) != 0) ||
        (app_id_length != 0U &&
         mbedtls_base64_encode(encoded_app_id.data(), encoded_app_id.size() - 1U, &app_id_size,
                               reinterpret_cast<const unsigned char*>(status.allowed_app_id.data()),
                               app_id_length) != 0)) {
        (void)QueueResponse(request_id, "ERROR", "response_encoding_failed");
        return;
    }
    encoded_origin[origin_size] = '\0';
    encoded_app_id[app_id_size] = '\0';
    auto& detail = command_workspace_->detail;
    std::memset(detail.data(), 0, detail.size());
    const int written =
        std::snprintf(detail.data(), detail.size(), "TERMINAL_STATUS %u %" PRIu32 " %" PRIu64 " %s %s %s %s",
                      status.configured ? 1U : 0U, status.revision, status.store_id,
                      origin_size == 0U ? "-" : reinterpret_cast<const char*>(encoded_origin.data()),
                      app_id_size == 0U ? "-" : reinterpret_cast<const char*>(encoded_app_id.data()),
                      status.certificate_fingerprint[0] == '\0' ? "-" : status.certificate_fingerprint.data(),
                      status.token_suffix[0] == '\0' ? "-" : status.token_suffix.data());
    if (written <= 0 || static_cast<size_t>(written) >= detail.size()) {
        (void)QueueResponse(request_id, "ERROR", "response_encoding_failed");
        return;
    }
    (void)QueueResponse(request_id, "OK", detail.data());
}

void LocalControlAgent::HandleTerminalClear(uint32_t request_id, std::string_view arguments) {
    if (!TrimLeft(arguments).empty()) {
        (void)QueueResponse(request_id, "ERROR", "invalid_arguments");
        return;
    }
    const int32_t status = managed_network_.ClearProfile();
    (void)QueueResponse(request_id, status == MICROPIXEL_STATUS_OK ? "OK" : "ERROR",
                        status == MICROPIXEL_STATUS_OK ? "TERMINAL_CLEARED" : "terminal_busy");
}

void LocalControlAgent::HandleVoiceStatus(uint32_t request_id, std::string_view arguments) {
    if (!TrimLeft(arguments).empty()) {
        (void)QueueResponse(request_id, "ERROR", "invalid_arguments");
        return;
    }
    const auto status = voice_.ProfileStatus();
    auto& detail = command_workspace_->detail;
    std::memset(detail.data(), 0, detail.size());
    const int written =
        std::snprintf(detail.data(), detail.size(), "VOICE_STATUS %u %u %" PRIu32 " %s %s", status.configured ? 1U : 0U,
                      status.allow_insecure ? 1U : 0U, status.revision,
                      status.certificate_fingerprint[0] == '\0' ? "-" : status.certificate_fingerprint.data(),
                      status.token_suffix[0] == '\0' ? "-" : status.token_suffix.data());
    if (written <= 0 || static_cast<size_t>(written) >= detail.size()) {
        (void)QueueResponse(request_id, "ERROR", "response_encoding_failed");
        return;
    }
    (void)QueueResponse(request_id, "OK", detail.data());
}

void LocalControlAgent::HandleVoiceClear(uint32_t request_id, std::string_view arguments) {
    if (!TrimLeft(arguments).empty()) {
        (void)QueueResponse(request_id, "ERROR", "invalid_arguments");
        return;
    }
    const int32_t status = voice_.ClearProfile();
    (void)QueueResponse(request_id, status == MICROPIXEL_STATUS_OK ? "OK" : "ERROR",
                        status == MICROPIXEL_STATUS_OK ? "VOICE_CLEARED" : "voice_busy");
}

void LocalControlAgent::HandleCommand(const char* command) {
    if (command == nullptr || command_workspace_ == nullptr) return;
    uint32_t request_id = 0U;
    std::string_view operation{};
    std::string_view remaining{};
    if (!ParseFrameHeader(command, request_id, operation, remaining)) return;
    const Mpx1ResponseSink sink = ResponseSink();

    if (operation == "HELLO" && TrimLeft(remaining).empty()) {
        (void)QueueResponse(request_id, "OK", "HELLO 1 3072 8388608");
    } else if (operation == "APP_LIST") {
        queries_.HandleAppList(request_id, remaining, snapshot_workspace_, *command_workspace_, sink);
    } else if (operation == "APP_LAST_ERROR") {
        queries_.HandleAppLastError(request_id, remaining, snapshot_workspace_, *command_workspace_, sink);
    } else if (operation == "LOG_READ") {
        queries_.HandleLogRead(request_id, remaining, *command_workspace_, sink);
    } else if (operation == "INPUT_SEQUENCE") {
        HandleInputSequence(request_id, remaining);
    } else if (operation == "FIRMWARE_STATUS" && TrimLeft(remaining).empty()) {
        (void)QueueHostCommand(request_id, control::HostCommandType::kFirmwareStatus);
    } else if (operation == "FIRMWARE_UPDATE" && TrimLeft(remaining).empty()) {
        (void)QueueHostCommand(request_id, control::HostCommandType::kFirmwareUpdate);
    } else if (operation == "DEVICE_STATUS") {
        queries_.HandleDeviceStatus(request_id, remaining, snapshot_workspace_, *command_workspace_, sink);
    } else if (operation == "DEVICE_TASKS") {
        queries_.HandleTaskDiagnostics(request_id, remaining, *command_workspace_, sink);
    } else if (operation == "DEVICE_REBOOT") {
        queries_.HandleDeviceReboot(request_id, remaining, sink);
    } else if (operation == "APP_START") {
        const std::string_view app_id = TakeToken(remaining);
        const std::string_view encoded_arguments = TakeToken(remaining);
        auto& launch_arguments = command_workspace_->launch_arguments;
        if (!ValidAppId(app_id)) {
            (void)QueueResponse(request_id, "ERROR", "invalid_app_id");
        } else if (!TrimLeft(remaining).empty() || !DecodeLaunchArguments(encoded_arguments, launch_arguments)) {
            (void)QueueResponse(request_id, "ERROR", "invalid_launch_arguments");
        } else {
            (void)QueueHostCommand(request_id, control::HostCommandType::kStartApp, app_id, &launch_arguments);
        }
    } else if (operation == "APP_STOP") {
        const std::string_view app_id = TakeToken(remaining);
        if ((!app_id.empty() && !ValidAppId(app_id)) || !TrimLeft(remaining).empty()) {
            (void)QueueResponse(request_id, "ERROR", "invalid_app_id");
        } else {
            (void)QueueHostCommand(request_id, control::HostCommandType::kStopApp, app_id);
        }
    } else if (operation == "APP_UNINSTALL") {
        const std::string_view app_id = TakeToken(remaining);
        if (!ValidAppId(app_id) || !TrimLeft(remaining).empty()) {
            (void)QueueResponse(request_id, "ERROR", "invalid_app_id");
        } else {
            (void)QueueHostCommand(request_id, control::HostCommandType::kUninstallApp, app_id);
        }
    } else if (operation == "APP_INSTALL_BEGIN") {
        install_session_.HandleBegin(request_id, remaining, sink);
    } else if (operation == "APP_INSTALL_CHUNK") {
        install_session_.HandleChunk(request_id, remaining, sink);
    } else if (operation == "APP_INSTALL_COMMIT") {
        install_session_.HandleCommit(request_id, remaining, *command_workspace_, sink);
    } else if (operation == "APP_INSTALL_ABORT") {
        install_session_.HandleAbort(request_id, remaining, sink);
    } else if (operation == "TERMINAL_CONFIGURE_BEGIN") {
        terminal_transfer_.HandleBegin(request_id, remaining, sink);
    } else if (operation == "TERMINAL_CONFIGURE_CHUNK") {
        terminal_transfer_.HandleChunk(request_id, remaining, sink);
    } else if (operation == "TERMINAL_CONFIGURE_COMMIT") {
        terminal_transfer_.HandleCommit(request_id, remaining, CommitTerminalProfile, this, sink);
    } else if (operation == "TERMINAL_CONFIGURE_ABORT") {
        terminal_transfer_.HandleAbort(request_id, remaining, sink);
    } else if (operation == "TERMINAL_STATUS") {
        HandleTerminalStatus(request_id, remaining);
    } else if (operation == "TERMINAL_CLEAR") {
        HandleTerminalClear(request_id, remaining);
    } else if (operation == "VOICE_CONFIGURE_BEGIN") {
        voice_transfer_.HandleBegin(request_id, remaining, sink);
    } else if (operation == "VOICE_CONFIGURE_CHUNK") {
        voice_transfer_.HandleChunk(request_id, remaining, sink);
    } else if (operation == "VOICE_CONFIGURE_COMMIT") {
        voice_transfer_.HandleCommit(request_id, remaining, CommitVoiceProfile, this, sink);
    } else if (operation == "VOICE_CONFIGURE_ABORT") {
        voice_transfer_.HandleAbort(request_id, remaining, sink);
    } else if (operation == "VOICE_STATUS") {
        HandleVoiceStatus(request_id, remaining);
    } else if (operation == "VOICE_CLEAR") {
        HandleVoiceClear(request_id, remaining);
    } else {
        (void)QueueResponse(request_id, "ERROR", "unsupported_command");
    }
}

}  // namespace micropixel::firmware::local_control
