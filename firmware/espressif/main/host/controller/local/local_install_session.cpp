#include "host/controller/local/local_install_session.hpp"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "runtime/bundle/bundle_format.h"

namespace micropixel::firmware::local_control {
namespace {

constexpr char kTag[] = "local_control";
constexpr TickType_t kInstallTimeout = pdMS_TO_TICKS(120U * 1000U);
constexpr uint64_t kInstallTimeoutUs = 120ULL * 1000ULL * 1000ULL;
constexpr TickType_t kHostCommandTimeout = pdMS_TO_TICKS(5U * 60U * 1000U);

}  // namespace

LocalInstallSession::LocalInstallSession(control::ControlDispatcher& controls, device::LocalControl& transport)
    : controls_(controls), transport_(transport) {}

LocalInstallSession::~LocalInstallSession() {
    Abort();
    if (install_timer_ != nullptr) {
        (void)esp_timer_stop_blocking(install_timer_, portMAX_DELAY);
        (void)esp_timer_delete(install_timer_);
        install_timer_ = nullptr;
    }
}

bool LocalInstallSession::EnsureTimerCreated() {
    if (install_timer_ != nullptr) return true;
    esp_timer_create_args_t timer_arguments{};
    timer_arguments.callback = TimeoutElapsed;
    timer_arguments.arg = this;
    timer_arguments.dispatch_method = ESP_TIMER_TASK;
    timer_arguments.name = "local_install";
    timer_arguments.skip_unhandled_events = true;
    if (esp_timer_create(&timer_arguments, &install_timer_) != ESP_OK) {
        ESP_LOGE(kTag, "local install timeout timer is unavailable");
        return false;
    }
    return true;
}

void LocalInstallSession::TimeoutElapsed(void* context) {
    auto* session = static_cast<LocalInstallSession*>(context);
    session->timeout_due_.store(true, std::memory_order_release);
    session->transport_.NotifyResponseReady();
}

bool LocalInstallSession::ArmTimeout(uint64_t delay_us) {
    if (install_timer_ == nullptr || delay_us == 0U) return false;
    timeout_due_.store(false, std::memory_order_release);
    const esp_err_t stop_status = esp_timer_stop(install_timer_);
    if (stop_status != ESP_OK && stop_status != ESP_ERR_INVALID_STATE) return false;
    return esp_timer_start_once(install_timer_, delay_us) == ESP_OK;
}

void LocalInstallSession::DisarmTimeout() {
    timeout_due_.store(false, std::memory_order_release);
    if (install_timer_ != nullptr) (void)esp_timer_stop(install_timer_);
}

void LocalInstallSession::ResetState() {
    install_token_ = 0U;
    data_ = nullptr;
    size_ = 0U;
    received_ = 0U;
    request_id_ = 0U;
    last_activity_ = 0U;
    app_id_.fill('\0');
    sha256_.fill(0U);
}

void LocalInstallSession::HandleBegin(uint32_t request_id, std::string_view arguments,
                                      const Mpx1ResponseSink& responses) {
    if (data_ != nullptr) {
        (void)responses.Send(request_id, "ERROR", "install_busy");
        return;
    }
    const std::string_view app_id = TakeToken(arguments);
    const std::string_view size_text = TakeToken(arguments);
    const std::string_view sha256_text = TakeToken(arguments);
    size_t size = 0U;
    std::array<uint8_t, 32U> sha256{};
    if (!ValidAppId(app_id) || !ParseUnsigned(size_text, size) || size < sizeof(micropixel_bundle_header_t) ||
        size > kMaximumPackageBytes || (size % MICROPIXEL_BUNDLE_EXTENT_ALIGNMENT) != 0U ||
        !ParseSha256(sha256_text, sha256) || !TrimLeft(arguments).empty()) {
        (void)responses.Send(request_id, "ERROR", "invalid_install_request");
        return;
    }
    uint8_t* data = static_cast<uint8_t*>(heap_caps_malloc(kMaximumChunkBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (data == nullptr) {
        (void)responses.Send(request_id, "ERROR", "out_of_memory");
        return;
    }
    ResetState();
    data_ = data;
    size_ = size;
    request_id_ = request_id;
    last_activity_ = xTaskGetTickCount();
    sha256_ = sha256;
    std::snprintf(app_id_.data(), app_id_.size(), "%.*s", static_cast<int>(app_id.size()), app_id.data());
    if (!ArmTimeout(kInstallTimeoutUs)) {
        Abort();
        (void)responses.Send(request_id, "ERROR", "install_timer_failed");
        return;
    }
    std::array<char, control::kCommandIdCapacity> command_id{};
    std::snprintf(command_id.data(), command_id.size(), "usb:%" PRIu32, request_id);
    if (!controls_.BeginInstallActivity(control::ControlSource::kLocal, command_id.data(), app_id_.data(), size,
                                        sha256)) {
        Abort();
        (void)responses.Send(request_id, "ERROR", "install_busy");
        return;
    }
    control::InstallActivity activity{};
    const auto deadline = xTaskGetTickCount() + pdMS_TO_TICKS(60000U);
    for (;;) {
        controls_.CopyInstallActivity(activity);
        if (!activity.active || activity.source != control::ControlSource::kLocal ||
            activity.command_id != command_id || activity.preflight == control::InstallPreflight::kFailed ||
            static_cast<int32_t>(xTaskGetTickCount() - deadline) >= 0) {
            Abort();
            (void)responses.Send(request_id, "ERROR",
                                 activity.error[0] ? activity.error.data() : "install_preflight_failed");
            return;
        }
        if (activity.preflight == control::InstallPreflight::kReady) break;
        vTaskDelay(pdMS_TO_TICKS(10U));
    }
    install_token_ = activity.install_token;
    (void)responses.Send(request_id, "OK", "INSTALL_READY 3072");
}

void LocalInstallSession::HandleChunk(uint32_t request_id, std::string_view arguments,
                                      const Mpx1ResponseSink& responses) {
    const std::string_view offset_text = TakeToken(arguments);
    const std::string_view encoded = TakeToken(arguments);
    size_t offset = 0U;
    if (data_ == nullptr || request_id != request_id_) {
        (void)responses.Send(request_id, "ERROR", "no_install_session");
        return;
    }
    if (!ParseUnsigned(offset_text, offset) || offset != received_ || encoded.empty() || encoded.size() > 4096U ||
        !TrimLeft(arguments).empty()) {
        (void)responses.Send(request_id, "ERROR", "invalid_install_chunk");
        return;
    }
    size_t decoded_size = 0U;
    const size_t remaining = size_ - received_;
    const int status = mbedtls_base64_decode(data_, std::min(remaining, kMaximumChunkBytes), &decoded_size,
                                             reinterpret_cast<const unsigned char*>(encoded.data()), encoded.size());
    if (status != 0 || decoded_size == 0U || decoded_size > remaining) {
        (void)responses.Send(request_id, "ERROR", "invalid_install_chunk");
        return;
    }
    if (!controls_.WriteInstallChunk(install_token_, received_, {data_, decoded_size})) {
        Abort();
        (void)responses.Send(request_id, "ERROR", "install_write_failed");
        return;
    }
    received_ += decoded_size;
    last_activity_ = xTaskGetTickCount();
    std::array<char, control::kCommandIdCapacity> command_id{};
    std::snprintf(command_id.data(), command_id.size(), "usb:%" PRIu32, request_id);
    controls_.UpdateInstallProgress(control::ControlSource::kLocal, command_id.data(),
                                    static_cast<uint8_t>(std::min<size_t>(99U, received_ * 99U / size_)));
    if (!ArmTimeout(kInstallTimeoutUs)) {
        Abort();
        (void)responses.Send(request_id, "ERROR", "install_timer_failed");
        return;
    }
    std::array<char, 64U> detail{};
    std::snprintf(detail.data(), detail.size(), "INSTALL_CHUNK %zu", received_);
    (void)responses.Send(request_id, "OK", detail.data());
}

void LocalInstallSession::HandleCommit(uint32_t request_id, std::string_view arguments,
                                       LocalCommandWorkspace& workspace, const Mpx1ResponseSink& responses) {
    if (!TrimLeft(arguments).empty() || data_ == nullptr || request_id != request_id_) {
        (void)responses.Send(request_id, "ERROR", "no_install_session");
        return;
    }
    if (received_ != size_) {
        (void)responses.Send(request_id, "ERROR", "install_incomplete");
        return;
    }
    control::HostCommand& command = workspace.host_command;
    ResetHostCommand(command);
    std::snprintf(command.command_id.data(), command.command_id.size(), "usb:%" PRIu32, request_id);
    command.source = control::ControlSource::kLocal;
    command.type = control::HostCommandType::kInstallApp;
    command.deadline_ticks = xTaskGetTickCount() + kHostCommandTimeout;
    command.app_id = app_id_;
    command.install_token = install_token_;
    command.package_size = size_;
    command.package_sha256 = sha256_;
    if (!controls_.QueueLocalCommand(command)) {
        (void)responses.Send(request_id, "ERROR", "device_busy");
        return;
    }
    controls_.UpdateInstallProgress(control::ControlSource::kLocal, command.command_id.data(), 99U);
    DisarmTimeout();
    heap_caps_free(data_);
    ResetState();
}

void LocalInstallSession::HandleAbort(uint32_t request_id, std::string_view arguments,
                                      const Mpx1ResponseSink& responses) {
    if (!TrimLeft(arguments).empty() || data_ == nullptr || request_id != request_id_) {
        (void)responses.Send(request_id, "ERROR", "no_install_session");
        return;
    }
    Abort();
    (void)responses.Send(request_id, "OK", "INSTALL_ABORTED");
}

void LocalInstallSession::Abort() {
    DisarmTimeout();
    if (request_id_ != 0U) {
        std::array<char, control::kCommandIdCapacity> command_id{};
        std::snprintf(command_id.data(), command_id.size(), "usb:%" PRIu32, request_id_);
        controls_.EndInstallActivity(control::ControlSource::kLocal, command_id.data());
    }
    if (data_ != nullptr) heap_caps_free(data_);
    ResetState();
}

void LocalInstallSession::ExpireIfNeeded(const Mpx1ResponseSink& responses) {
    if (!timeout_due_.exchange(false, std::memory_order_acq_rel) || data_ == nullptr) return;
    const TickType_t elapsed = static_cast<TickType_t>(xTaskGetTickCount() - last_activity_);
    if (elapsed < kInstallTimeout) {
        const TickType_t remaining = kInstallTimeout - elapsed;
        const uint64_t remaining_us = static_cast<uint64_t>(remaining) * portTICK_PERIOD_MS * 1000ULL;
        if (ArmTimeout(remaining_us)) return;
        ESP_LOGE(kTag, "local install timeout timer could not be rearmed");
    }
    const uint32_t request_id = request_id_;
    Abort();
    (void)responses.Send(request_id, "ERROR", elapsed < kInstallTimeout ? "install_timer_failed" : "install_timeout");
}

}  // namespace micropixel::firmware::local_control
