#include "host/controller/local/chunked_secret_transfer.hpp"

#include <cstdio>

#include "abi/micropixel_abi.h"
#include "esp_heap_caps.h"
#include "mbedtls/base64.h"
#include "psa/crypto.h"

namespace micropixel::firmware::local_control {

ChunkedSecretTransfer::~ChunkedSecretTransfer() { Abort(); }

void ChunkedSecretTransfer::HandleBegin(uint32_t request_id, std::string_view arguments,
                                        const Mpx1ResponseSink& responses) {
    const std::string_view size_text = TakeToken(arguments);
    const std::string_view sha256_text = TakeToken(arguments);
    size_t size = 0U;
    std::array<uint8_t, 32U> sha256{};
    if (data_ != nullptr || !ParseUnsigned(size_text, size) || size == 0U || size > config_.max_bytes ||
        !ParseSha256(sha256_text, sha256) || !TrimLeft(arguments).empty()) {
        (void)responses.Send(request_id, "ERROR",
                             data_ != nullptr ? config_.busy_error : config_.invalid_begin_error);
        return;
    }
    uint8_t* data = static_cast<uint8_t*>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (data == nullptr) {
        (void)responses.Send(request_id, "ERROR", "out_of_memory");
        return;
    }
    data_ = data;
    size_ = size;
    received_ = 0U;
    request_id_ = request_id;
    sha256_ = sha256;
    (void)responses.Send(request_id, "OK", config_.ready_response);
}

void ChunkedSecretTransfer::HandleChunk(uint32_t request_id, std::string_view arguments,
                                        const Mpx1ResponseSink& responses) {
    const std::string_view offset_text = TakeToken(arguments);
    const std::string_view encoded = TakeToken(arguments);
    size_t offset = 0U;
    if (data_ == nullptr || request_id != request_id_) {
        (void)responses.Send(request_id, "ERROR", config_.no_session_error);
        return;
    }
    if (!ParseUnsigned(offset_text, offset) || offset != received_ || encoded.empty() || encoded.size() > 4096U ||
        !TrimLeft(arguments).empty()) {
        (void)responses.Send(request_id, "ERROR", config_.invalid_chunk_error);
        return;
    }
    size_t decoded_size = 0U;
    const size_t remaining = size_ - received_;
    const int status = mbedtls_base64_decode(data_ + received_, remaining, &decoded_size,
                                             reinterpret_cast<const unsigned char*>(encoded.data()), encoded.size());
    if (status != 0 || decoded_size == 0U || decoded_size > remaining) {
        (void)responses.Send(request_id, "ERROR", config_.invalid_chunk_error);
        return;
    }
    received_ += decoded_size;
    std::array<char, 64U> detail{};
    (void)std::snprintf(detail.data(), detail.size(), "%s %zu", config_.chunk_response_prefix, received_);
    (void)responses.Send(request_id, "OK", detail.data());
}

void ChunkedSecretTransfer::HandleCommit(uint32_t request_id, std::string_view arguments, SecretCommitCallback commit,
                                         void* commit_context, const Mpx1ResponseSink& responses) {
    if (!TrimLeft(arguments).empty() || data_ == nullptr || request_id != request_id_) {
        (void)responses.Send(request_id, "ERROR", config_.no_session_error);
        return;
    }
    if (received_ != size_) {
        (void)responses.Send(request_id, "ERROR", config_.incomplete_error);
        return;
    }
    std::array<uint8_t, 32U> digest{};
    size_t digest_size = 0U;
    if (psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_compute(PSA_ALG_SHA_256, data_, size_, digest.data(), digest.size(), &digest_size) != PSA_SUCCESS ||
        digest_size != digest.size() || digest != sha256_) {
        Abort();
        (void)responses.Send(request_id, "ERROR", config_.sha256_mismatch_error);
        return;
    }
    const int32_t status =
        commit != nullptr ? commit(commit_context, {data_, size_}) : MICROPIXEL_STATUS_INVALID_ARGUMENT;
    Abort();
    if (status != MICROPIXEL_STATUS_OK) {
        (void)responses.Send(request_id, "ERROR",
                             status == MICROPIXEL_STATUS_WOULD_BLOCK ? config_.commit_busy_error
                                                                     : config_.commit_invalid_error);
        return;
    }
    (void)responses.Send(request_id, "OK", config_.configured_response);
}

void ChunkedSecretTransfer::HandleAbort(uint32_t request_id, std::string_view arguments,
                                        const Mpx1ResponseSink& responses) {
    if (!TrimLeft(arguments).empty() || data_ == nullptr || request_id != request_id_) {
        (void)responses.Send(request_id, "ERROR", config_.no_session_error);
        return;
    }
    Abort();
    (void)responses.Send(request_id, "OK", config_.aborted_response);
}

void ChunkedSecretTransfer::Abort() {
    if (data_ != nullptr) {
        auto* secret = reinterpret_cast<volatile uint8_t*>(data_);
        for (size_t index = 0U; index < size_; ++index) secret[index] = 0U;
        heap_caps_free(data_);
    }
    data_ = nullptr;
    size_ = 0U;
    received_ = 0U;
    request_id_ = 0U;
    sha256_ = {};
}

}  // namespace micropixel::firmware::local_control
