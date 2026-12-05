#ifndef MICROPIXEL_TEST_STUB_OPUS_H
#define MICROPIXEL_TEST_STUB_OPUS_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPUS_OK 0
#define OPUS_BAD_ARG -1
#define OPUS_APPLICATION_VOIP 2048
#define OPUS_SET_BITRATE_REQUEST 4002
#define OPUS_SET_COMPLEXITY_REQUEST 4010
#define OPUS_SET_BITRATE(x) OPUS_SET_BITRATE_REQUEST, (x)
#define OPUS_SET_COMPLEXITY(x) OPUS_SET_COMPLEXITY_REQUEST, (x)

typedef int32_t opus_int32;
typedef int16_t opus_int16;

typedef struct OpusEncoder {
    int sample_rate;
    int channels;
    int bitrate;
    int complexity;
} OpusEncoder;

typedef struct OpusDecoder {
    int sample_rate;
    int channels;
} OpusDecoder;

typedef struct MicropixelTestOpusState {
    int fail_encoder_create;
    int fail_decoder_create;
    int fail_ctl;
    int encode_calls;
    int decode_calls;
    int decode_plc_calls;
    int encoder_destroy_calls;
    int decoder_destroy_calls;
} MicropixelTestOpusState;

static inline MicropixelTestOpusState* micropixel_test_opus_state(void) {
    static MicropixelTestOpusState state;
    return &state;
}

static inline OpusEncoder* opus_encoder_create(opus_int32 Fs, int channels, int application, int* error) {
    (void)application;
    static OpusEncoder encoder;
    MicropixelTestOpusState* state = micropixel_test_opus_state();
    if (state->fail_encoder_create) {
        if (error != NULL) *error = OPUS_BAD_ARG;
        return NULL;
    }
    encoder.sample_rate = Fs;
    encoder.channels = channels;
    if (error != NULL) *error = OPUS_OK;
    return &encoder;
}

static inline void opus_encoder_destroy(OpusEncoder* st) {
    if (st != NULL) ++micropixel_test_opus_state()->encoder_destroy_calls;
}

static inline int opus_encoder_ctl(OpusEncoder* st, int request, ...) {
    MicropixelTestOpusState* state = micropixel_test_opus_state();
    if (st == NULL || state->fail_ctl) return OPUS_BAD_ARG;
    va_list args;
    va_start(args, request);
    int value = va_arg(args, int);
    va_end(args);
    if (request == OPUS_SET_BITRATE_REQUEST) st->bitrate = value;
    if (request == OPUS_SET_COMPLEXITY_REQUEST) st->complexity = value;
    return OPUS_OK;
}

static inline opus_int32 opus_encode(OpusEncoder* st, const opus_int16* pcm, int frame_size, unsigned char* data,
                                     opus_int32 max_data_bytes) {
    (void)st;
    if (pcm == NULL || data == NULL || frame_size <= 0 || max_data_bytes < 4) return OPUS_BAD_ARG;
    ++micropixel_test_opus_state()->encode_calls;
    data[0] = (unsigned char)(pcm[0] & 0xFF);
    data[1] = (unsigned char)((pcm[0] >> 8) & 0xFF);
    data[2] = 0xAAU;
    data[3] = 0x55U;
    return 4;
}

static inline OpusDecoder* opus_decoder_create(opus_int32 Fs, int channels, int* error) {
    static OpusDecoder decoder;
    MicropixelTestOpusState* state = micropixel_test_opus_state();
    if (state->fail_decoder_create) {
        if (error != NULL) *error = OPUS_BAD_ARG;
        return NULL;
    }
    decoder.sample_rate = Fs;
    decoder.channels = channels;
    if (error != NULL) *error = OPUS_OK;
    return &decoder;
}

static inline void opus_decoder_destroy(OpusDecoder* st) {
    if (st != NULL) ++micropixel_test_opus_state()->decoder_destroy_calls;
}

static inline int opus_decode(OpusDecoder* st, const unsigned char* data, opus_int32 len, opus_int16* pcm,
                              int frame_size, int decode_fec) {
    (void)st;
    (void)decode_fec;
    if (pcm == NULL || frame_size <= 0) return OPUS_BAD_ARG;
    MicropixelTestOpusState* state = micropixel_test_opus_state();
    if (data == NULL || len == 0) {
        ++state->decode_plc_calls;
        for (int index = 0; index < frame_size; ++index) pcm[index] = 0;
        return frame_size;
    }
    ++state->decode_calls;
    const opus_int16 sample = (opus_int16)((uint16_t)data[0] | ((uint16_t)(len > 1 ? data[1] : 0) << 8U));
    for (int index = 0; index < frame_size; ++index) pcm[index] = sample;
    return frame_size;
}

#ifdef __cplusplus
}
#endif

#endif
