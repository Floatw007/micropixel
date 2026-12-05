#ifndef MICROPIXEL_TEST_STUB_MBEDTLS_BASE64_H
#define MICROPIXEL_TEST_STUB_MBEDTLS_BASE64_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL -0x002A
#define MBEDTLS_ERR_BASE64_INVALID_CHARACTER -0x002C

static inline int mbedtls_base64_encode(unsigned char* dst, size_t dlen, size_t* olen, const unsigned char* src,
                                        size_t slen) {
    static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (olen == NULL) return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
    if (slen == 0U) {
        *olen = 0U;
        if (dst == NULL || dlen < 1U) return MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL;
        dst[0] = '\0';
        return 0;
    }
    if (src == NULL) return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
    const size_t encoded_len = ((slen + 2U) / 3U) * 4U;
    if (dst == NULL || dlen < encoded_len + 1U) {
        *olen = encoded_len + 1U;
        return MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL;
    }
    size_t out = 0U;
    for (size_t index = 0U; index < slen; index += 3U) {
        const uint32_t b0 = src[index];
        const uint32_t b1 = index + 1U < slen ? src[index + 1U] : 0U;
        const uint32_t b2 = index + 2U < slen ? src[index + 2U] : 0U;
        const uint32_t triple = (b0 << 16U) | (b1 << 8U) | b2;
        dst[out++] = (unsigned char)kAlphabet[(triple >> 18U) & 0x3FU];
        dst[out++] = (unsigned char)kAlphabet[(triple >> 12U) & 0x3FU];
        dst[out++] = (unsigned char)(index + 1U < slen ? kAlphabet[(triple >> 6U) & 0x3FU] : '=');
        dst[out++] = (unsigned char)(index + 2U < slen ? kAlphabet[triple & 0x3FU] : '=');
    }
    dst[out] = '\0';
    *olen = out;
    return 0;
}

static inline int micropixel_test_b64_val(unsigned char ch) {
    if (ch >= 'A' && ch <= 'Z') return (int)(ch - 'A');
    if (ch >= 'a' && ch <= 'z') return (int)(ch - 'a' + 26);
    if (ch >= '0' && ch <= '9') return (int)(ch - '0' + 52);
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

static inline int mbedtls_base64_decode(unsigned char* dst, size_t dlen, size_t* olen, const unsigned char* src,
                                        size_t slen) {
    if (olen == NULL) return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
    if (slen == 0U) {
        *olen = 0U;
        return 0;
    }
    if (src == NULL || (slen % 4U) != 0U) return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
    size_t pad = 0U;
    if (src[slen - 1U] == '=') ++pad;
    if (slen >= 2U && src[slen - 2U] == '=') ++pad;
    if (pad == 1U && src[slen - 1U] != '=') return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
    const size_t decoded_len = (slen / 4U) * 3U - pad;
    for (size_t index = 0U; index < slen; ++index) {
        if (src[index] == '=') {
            if (index < slen - pad) return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
            continue;
        }
        if (micropixel_test_b64_val(src[index]) < 0) return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
    }
    if (dst == NULL || dlen < decoded_len) {
        *olen = decoded_len;
        return MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL;
    }
    size_t out = 0U;
    for (size_t index = 0U; index < slen; index += 4U) {
        const int v0 = micropixel_test_b64_val(src[index]);
        const int v1 = micropixel_test_b64_val(src[index + 1U]);
        const int v2 = src[index + 2U] == '=' ? 0 : micropixel_test_b64_val(src[index + 2U]);
        const int v3 = src[index + 3U] == '=' ? 0 : micropixel_test_b64_val(src[index + 3U]);
        if (v0 < 0 || v1 < 0 || v2 < 0 || v3 < 0) return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
        const uint32_t triple = ((uint32_t)v0 << 18U) | ((uint32_t)v1 << 12U) | ((uint32_t)v2 << 6U) | (uint32_t)v3;
        dst[out++] = (unsigned char)((triple >> 16U) & 0xFFU);
        if (src[index + 2U] != '=') dst[out++] = (unsigned char)((triple >> 8U) & 0xFFU);
        if (src[index + 3U] != '=') dst[out++] = (unsigned char)(triple & 0xFFU);
    }
    *olen = out;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif
