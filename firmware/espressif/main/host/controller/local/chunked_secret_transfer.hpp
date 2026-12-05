#ifndef MICROPIXEL_HOST_CONTROLLER_LOCAL_CHUNKED_SECRET_TRANSFER_HPP
#define MICROPIXEL_HOST_CONTROLLER_LOCAL_CHUNKED_SECRET_TRANSFER_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "host/controller/local/mpx1_protocol.hpp"

namespace micropixel::firmware::local_control {

struct ChunkedSecretTransferConfig final {
    size_t max_bytes{};
    const char* busy_error{};
    const char* invalid_begin_error{};
    const char* ready_response{};
    const char* no_session_error{};
    const char* invalid_chunk_error{};
    const char* chunk_response_prefix{};
    const char* incomplete_error{};
    const char* sha256_mismatch_error{};
    const char* commit_busy_error{};
    const char* commit_invalid_error{};
    const char* configured_response{};
    const char* aborted_response{};
};

inline constexpr ChunkedSecretTransferConfig kTerminalSecretTransferConfig{
    .max_bytes = kMaximumTerminalProfileBytes,
    .busy_error = "terminal_config_busy",
    .invalid_begin_error = "invalid_terminal_config",
    .ready_response = "TERMINAL_CONFIG_READY 3072",
    .no_session_error = "no_terminal_config_session",
    .invalid_chunk_error = "invalid_terminal_config_chunk",
    .chunk_response_prefix = "TERMINAL_CONFIG_CHUNK",
    .incomplete_error = "terminal_config_incomplete",
    .sha256_mismatch_error = "terminal_config_sha256_mismatch",
    .commit_busy_error = "terminal_busy",
    .commit_invalid_error = "invalid_terminal_config",
    .configured_response = "TERMINAL_CONFIGURED",
    .aborted_response = "TERMINAL_CONFIG_ABORTED",
};

inline constexpr ChunkedSecretTransferConfig kVoiceSecretTransferConfig{
    .max_bytes = kMaximumVoiceProfileBytes,
    .busy_error = "voice_config_busy",
    .invalid_begin_error = "invalid_voice_config",
    .ready_response = "VOICE_CONFIG_READY 3072",
    .no_session_error = "no_voice_config_session",
    .invalid_chunk_error = "invalid_voice_config_chunk",
    .chunk_response_prefix = "VOICE_CONFIG_CHUNK",
    .incomplete_error = "voice_config_incomplete",
    .sha256_mismatch_error = "voice_config_sha256_mismatch",
    .commit_busy_error = "voice_busy",
    .commit_invalid_error = "invalid_voice_config",
    .configured_response = "VOICE_CONFIGURED",
    .aborted_response = "VOICE_CONFIG_ABORTED",
};

using SecretCommitCallback = int32_t (*)(void* context, std::span<const uint8_t> bytes);

class ChunkedSecretTransfer final {
   public:
    explicit ChunkedSecretTransfer(const ChunkedSecretTransferConfig& config) : config_(config) {}
    ChunkedSecretTransfer(const ChunkedSecretTransfer&) = delete;
    ChunkedSecretTransfer& operator=(const ChunkedSecretTransfer&) = delete;
    ~ChunkedSecretTransfer();

    void HandleBegin(uint32_t request_id, std::string_view arguments, const Mpx1ResponseSink& responses);
    void HandleChunk(uint32_t request_id, std::string_view arguments, const Mpx1ResponseSink& responses);
    void HandleCommit(uint32_t request_id, std::string_view arguments, SecretCommitCallback commit,
                      void* commit_context, const Mpx1ResponseSink& responses);
    void HandleAbort(uint32_t request_id, std::string_view arguments, const Mpx1ResponseSink& responses);
    void Abort();
    [[nodiscard]] bool Active() const { return data_ != nullptr; }

   private:
    const ChunkedSecretTransferConfig config_;
    uint8_t* data_{};
    size_t size_{};
    size_t received_{};
    uint32_t request_id_{};
    std::array<uint8_t, 32U> sha256_{};
};

}  // namespace micropixel::firmware::local_control

#endif
