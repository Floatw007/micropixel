#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "host/controller/control_dispatcher.hpp"
#include "host/controller/local/chunked_secret_transfer.hpp"
#include "host/controller/local/local_install_session.hpp"
#include "host/controller/local/mpx1_protocol.hpp"
#include "mbedtls/base64.h"
#include "psa/crypto.h"
#include "runtime/bundle/bundle_format.h"

namespace {

using micropixel::device::KeyCode;
using micropixel::device::KeyPhase;
using micropixel::device::LocalControl;
using micropixel::device::LocalControlCommandSink;
using micropixel::device::LocalControlResponseSource;
using micropixel::device::TouchPhase;
using micropixel::firmware::control::ControlDispatcher;
using micropixel::firmware::control::ControlSource;
using micropixel::firmware::control::HostCommand;
using micropixel::firmware::control::HostCommandType;
using micropixel::firmware::control::InstallActivity;
using micropixel::firmware::control::InstallPreflight;
using micropixel::firmware::local_control::ChunkedSecretTransfer;
using micropixel::firmware::local_control::DecodeLaunchArguments;
using micropixel::firmware::local_control::kTerminalSecretTransferConfig;
using micropixel::firmware::local_control::kVoiceSecretTransferConfig;
using micropixel::firmware::local_control::LocalCommandWorkspace;
using micropixel::firmware::local_control::LocalInstallSession;
using micropixel::firmware::local_control::Mpx1ResponseSink;
using micropixel::firmware::local_control::ParseFrameHeader;
using micropixel::firmware::local_control::ParseKeyCode;
using micropixel::firmware::local_control::ParseKeyPhase;
using micropixel::firmware::local_control::ParseSha256;
using micropixel::firmware::local_control::ParseTouchPhase;
using micropixel::firmware::local_control::ValidAppId;

void Require(bool condition) {
    if (!condition) std::abort();
}

std::string EncodeBase64(const std::vector<uint8_t>& bytes) {
    if (bytes.empty()) return "";
    size_t needed = ((bytes.size() + 2U) / 3U) * 4U + 1U;
    std::string out(needed, '\0');
    size_t written = 0U;
    Require(mbedtls_base64_encode(reinterpret_cast<unsigned char*>(out.data()), out.size(), &written, bytes.data(),
                                  bytes.size()) == 0);
    out.resize(written);
    return out;
}

std::string ComputeDigestHex(const std::vector<uint8_t>& bytes) {
    std::array<uint8_t, 32U> digest{};
    size_t len = 0U;
    Require(psa_crypto_init() == PSA_SUCCESS);
    Require(psa_hash_compute(PSA_ALG_SHA_256, bytes.data(), bytes.size(), digest.data(), digest.size(), &len) ==
            PSA_SUCCESS);
    std::array<char, 65U> hex{};
    micropixel::firmware::control::FormatSha256Hex(digest, hex);
    return std::string(hex.data());
}

struct RecordedResponse final {
    uint32_t request_id{};
    std::string status;
    std::string detail;
};

struct ResponseRecorder final {
    std::vector<RecordedResponse> entries;
    Mpx1ResponseSink Sink() {
        return {.queue_response =
                    [](void* ctx, uint32_t req_id, const char* status, const char* detail) {
                        static_cast<ResponseRecorder*>(ctx)->entries.push_back({req_id, status, detail});
                        return true;
                    },
                .context = this};
    }
};

class FakeLocalControl final : public LocalControl {
   public:
    void Bind(LocalControlCommandSink, LocalControlResponseSource, void*) override {}
    void Unbind(void*) override {}
    void NotifyResponseReady() override { ready_notifications.fetch_add(1U, std::memory_order_relaxed); }

    std::atomic<uint32_t> ready_notifications{};
};

void TestMpx1Protocol() {
    uint32_t request_id = 0U;
    std::string_view operation{};
    std::string_view arguments{};
    Require(!ParseFrameHeader("NOPE 1 HELLO", request_id, operation, arguments));
    Require(!ParseFrameHeader("MPX1 0 HELLO", request_id, operation, arguments));
    Require(!ParseFrameHeader("MPX1 12", request_id, operation, arguments));
    Require(ParseFrameHeader("MPX1  42   APP_START   com.example.app ", request_id, operation, arguments));
    Require(request_id == 42U && operation == "APP_START" && arguments == "  com.example.app ");

    Require(ValidAppId("micropixel.bear_1-a"));
    Require(!ValidAppId(""));
    Require(!ValidAppId("bad/app"));

    std::array<uint8_t, 32U> sha{};
    Require(ParseSha256(std::string(64U, 'a'), sha) && sha[0] == 0xAAU);
    Require(!ParseSha256(std::string(63U, 'a'), sha));
    Require(!ParseSha256(std::string(64U, 'g'), sha));

    micropixel_system_launch_arguments_response_t launch{};
    Require(DecodeLaunchArguments("", launch) && launch.count == 0U);

    const std::string valid_args = std::string("alpha\0", 6U) + std::string("beta\0", 5U);
    const std::string valid_b64 =
        EncodeBase64(std::vector<uint8_t>(valid_args.begin(), valid_args.end()));
    Require(DecodeLaunchArguments(valid_b64, launch));
    Require(launch.count == 2U && std::strcmp(launch.bytes + launch.offsets[0], "alpha") == 0);
    Require(std::strcmp(launch.bytes + launch.offsets[1], "beta") == 0);

    // Missing trailing NUL and invalid UTF-8 must be rejected.
    Require(!DecodeLaunchArguments(EncodeBase64({'a', 'b'}), launch));
    Require(!DecodeLaunchArguments(EncodeBase64({0xFFU, 0x00U}), launch));

    std::vector<uint8_t> seventeen_args;
    for (int i = 0; i < 17; ++i) {
        seventeen_args.push_back('x');
        seventeen_args.push_back(0U);
    }
    Require(!DecodeLaunchArguments(EncodeBase64(seventeen_args), launch));

    TouchPhase touch_phase{};
    KeyPhase key_phase{};
    KeyCode key_code{};
    Require(ParseTouchPhase("down", touch_phase) && touch_phase == TouchPhase::kDown);
    Require(!ParseTouchPhase("hover", touch_phase));
    Require(ParseKeyPhase("repeat", key_phase) && key_phase == KeyPhase::kRepeat);
    Require(!ParseKeyPhase("hold", key_phase));
    Require(ParseKeyCode("confirm", key_code) && key_code == KeyCode::kConfirm);
    Require(!ParseKeyCode("escape", key_code));
}

void TestChunkedSecretTransfer() {
    ResponseRecorder recorder;
    const Mpx1ResponseSink sink = recorder.Sink();

    // Terminal preset: invalid begin, busy, chunk bounds, sha mismatch, commit busy/ok.
    {
        ChunkedSecretTransfer transfer(kTerminalSecretTransferConfig);
        std::vector<uint8_t> payload{'s', 'e', 'c', 'r', 'e', 't'};
        const std::string hex = ComputeDigestHex(payload);

        transfer.HandleBegin(1U, "0 " + hex, sink);
        Require(recorder.entries.back().status == "ERROR" &&
                recorder.entries.back().detail == "invalid_terminal_config");

        transfer.HandleBegin(2U, "6 " + hex, sink);
        Require(recorder.entries.back().status == "OK" &&
                recorder.entries.back().detail == "TERMINAL_CONFIG_READY 3072");

        transfer.HandleBegin(3U, "6 " + hex, sink);
        Require(recorder.entries.back().status == "ERROR" &&
                recorder.entries.back().detail == "terminal_config_busy");

        // Commit before full chunks -> incomplete.
        transfer.HandleCommit(2U, "", nullptr, nullptr, sink);
        Require(recorder.entries.back().detail == "terminal_config_incomplete");

        // Wrong offset -> invalid chunk.
        transfer.HandleChunk(2U, "1 " + EncodeBase64(payload), sink);
        Require(recorder.entries.back().detail == "invalid_terminal_config_chunk");

        // Valid chunk.
        transfer.HandleChunk(2U, "0 " + EncodeBase64(payload), sink);
        Require(recorder.entries.back().status == "OK" &&
                recorder.entries.back().detail == "TERMINAL_CONFIG_CHUNK 6");

        struct CommitCapture final {
            int32_t return_status{MICROPIXEL_STATUS_OK};
            std::vector<uint8_t> seen;
        } capture;
        capture.return_status = MICROPIXEL_STATUS_WOULD_BLOCK;
        auto commit_cb = [](void* ctx, std::span<const uint8_t> bytes) -> int32_t {
            auto* c = static_cast<CommitCapture*>(ctx);
            c->seen.assign(bytes.begin(), bytes.end());
            return c->return_status;
        };
        transfer.HandleCommit(2U, "", commit_cb, &capture, sink);
        Require(capture.seen == payload && !transfer.Active());
        Require(recorder.entries.back().status == "ERROR" && recorder.entries.back().detail == "terminal_busy");

        // SHA-256 mismatch aborts and clears session.
        const std::string wrong_hex = ComputeDigestHex({'o', 't', 'h', 'e', 'r'});
        transfer.HandleBegin(4U, "6 " + wrong_hex, sink);
        transfer.HandleChunk(4U, "0 " + EncodeBase64(payload), sink);
        transfer.HandleCommit(4U, "", commit_cb, &capture, sink);
        Require(!transfer.Active() && recorder.entries.back().detail == "terminal_config_sha256_mismatch");
    }

    // Voice preset: happy commit and explicit abort.
    {
        ChunkedSecretTransfer transfer(kVoiceSecretTransferConfig);
        std::vector<uint8_t> payload(16U, 0x5AU);
        const std::string hex = ComputeDigestHex(payload);
        transfer.HandleBegin(10U, "16 " + hex, sink);
        Require(recorder.entries.back().detail == "VOICE_CONFIG_READY 3072");
        transfer.HandleChunk(10U, "0 " + EncodeBase64(payload), sink);
        Require(recorder.entries.back().detail == "VOICE_CONFIG_CHUNK 16");
        auto ok_cb = [](void*, std::span<const uint8_t> bytes) -> int32_t {
            Require(bytes.size() == 16U);
            return MICROPIXEL_STATUS_OK;
        };
        transfer.HandleCommit(10U, "", ok_cb, nullptr, sink);
        Require(recorder.entries.back().status == "OK" && recorder.entries.back().detail == "VOICE_CONFIGURED");
        Require(!transfer.Active());

        transfer.HandleBegin(11U, "16 " + hex, sink);
        transfer.HandleAbort(11U, "", sink);
        Require(!transfer.Active() && recorder.entries.back().detail == "VOICE_CONFIG_ABORTED");
    }
}

void TestLocalInstallSession() {
    ControlDispatcher controls;
    Require(controls.valid());
    FakeLocalControl transport;
    LocalInstallSession session(controls, transport);
    Require(session.EnsureTimerCreated());
    auto workspace = std::make_unique<LocalCommandWorkspace>();
    ResponseRecorder recorder;
    const Mpx1ResponseSink sink = recorder.Sink();

    const size_t package_size = MICROPIXEL_BUNDLE_EXTENT_ALIGNMENT;
    static_assert(sizeof(micropixel_bundle_header_t) <= MICROPIXEL_BUNDLE_EXTENT_ALIGNMENT);
    std::vector<uint8_t> package(package_size, 0x22U);
    const std::string hex = ComputeDigestHex(package);

    // Unaligned size rejected.
    session.HandleBegin(1U, "com.test.app 512 " + hex, sink);
    Require(recorder.entries.back().detail == "invalid_install_request");

    // Background supervisor handles preflight + chunk completion.
    std::atomic<bool> stop_supervisor{false};
    std::thread supervisor([&]() {
        while (!stop_supervisor.load(std::memory_order_acquire)) {
            InstallActivity activity{};
            controls.CopyInstallActivity(activity);
            if (activity.active && activity.preflight == InstallPreflight::kPending) {
                controls.CompleteInstallPreflight(ControlSource::kLocal, activity.command_id.data(),
                                                  activity.package_size, activity.package_size * 2U, nullptr);
            }
            uint32_t token = 0U;
            size_t offset = 0U;
            std::span<const uint8_t> chunk{};
            if (controls.PollInstallChunk(token, offset, chunk)) {
                controls.CompleteInstallChunk(token, offset + chunk.size(), nullptr);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    // Begin -> Chunk (incomplete commit rejected) -> remaining Chunks -> Commit.
    session.HandleBegin(2U, "com.test.app " + std::to_string(package_size) + " " + hex, sink);
    Require(session.Active() && recorder.entries.back().detail == "INSTALL_READY 3072");

    for (size_t offset = 0U; offset < package_size; offset += 2048U) {
        const size_t len = std::min<size_t>(2048U, package_size - offset);
        std::vector<uint8_t> slice(package.begin() + static_cast<std::ptrdiff_t>(offset),
                                   package.begin() + static_cast<std::ptrdiff_t>(offset + len));
        session.HandleChunk(2U, std::to_string(offset) + " " + EncodeBase64(slice), sink);
        Require(recorder.entries.back().status == "OK");
        if (offset == 0U && package_size > 2048U) {
            session.HandleCommit(2U, "", *workspace, sink);
            Require(recorder.entries.back().detail == "install_incomplete");
        }
    }

    session.HandleCommit(2U, "", *workspace, sink);
    Require(!session.Active());
    HostCommand queued{};
    Require(controls.PollHostCommand(queued, 0U));
    Require(queued.type == HostCommandType::kInstallApp && queued.package_size == package_size);
    Require(std::strcmp(queued.app_id.data(), "com.test.app") == 0);
    controls.EndInstallActivity(ControlSource::kLocal, queued.command_id.data());

    // Abort path cleans up active session and EndInstallActivity.
    session.HandleBegin(3U, "com.test.app " + std::to_string(package_size) + " " + hex, sink);
    Require(session.Active());
    session.HandleAbort(3U, "", sink);
    Require(!session.Active() && recorder.entries.back().detail == "INSTALL_ABORTED");

    stop_supervisor.store(true, std::memory_order_release);
    supervisor.join();
}

}  // namespace

int main() {
    TestMpx1Protocol();
    TestChunkedSecretTransfer();
    TestLocalInstallSession();
    return 0;
}
