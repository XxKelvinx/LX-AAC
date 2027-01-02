/* SPDX-License-Identifier: MIT */
/* LX-AAC - AAC-LC encoder library.
 *
 * Live, or whenever the input comes piece by piece:
 *
 *     lxaac_config cfg;
 *     lxaac_config_init(&cfg, 48000, 2);
 *     cfg.bitrate = 128000;
 *     lxaac_encoder* enc = lxaac_open(&cfg, NULL);
 *     while (there is input) {
 *         lxaac_send(enc, pcm, frames);                      any number of samples
 *         while (lxaac_receive(enc, &pkt) > 0) write(pkt.data, pkt.size);
 *     }
 *     lxaac_send(enc, NULL, 0);                              end of input
 *     while (lxaac_receive(enc, &pkt) > 0) write(pkt.data, pkt.size);
 *     lxaac_close(enc);
 *
 * A whole recording at once hits the bitrate exactly and uses all CPU cores: lxaac_encode_all().
 *
 * There is no global state; encoders are independent of each other and may run in different threads. The output does not
 * depend on the number of threads. (Built with LXAAC_NO_THREADS: open the first encoder before other threads do.) */
#ifndef LXAAC_H
#define LXAAC_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LXAAC_VERSION "1.1.2"
#define LXAAC_VERSION_INT 0x010001      /* major << 16 | minor << 8 | patch */

#if defined(_WIN32) && defined(LXAAC_BUILD_DLL)
#define LXAAC_API __declspec(dllexport)
#elif defined(_WIN32) && defined(LXAAC_DLL)
#define LXAAC_API __declspec(dllimport)
#elif defined(__GNUC__)
#define LXAAC_API __attribute__((visibility("default")))
#else
#define LXAAC_API
#endif

#define LXAAC_FRAME_SIZE 1024           /* samples per channel in a packet */
#define LXAAC_DELAY 1024                /* samples at the start of the decoded stream that precede the input */

enum lxaac_format {                     /* interleaved samples */
    LXAAC_S16 = 0,                      /* int16_t */
    LXAAC_S24 = 1,                      /* 3 bytes, little endian */
    LXAAC_S32 = 2,                      /* int32_t */
    LXAAC_F32 = 3                       /* float, full scale 1.0 */
};

enum lxaac_error {
    LXAAC_OK = 0,
    LXAAC_ERR_MEMORY = -1,
    LXAAC_ERR_SAMPLE_RATE = -2,         /* not one of 96000 88200 64000 48000 44100 32000 24000 22050 16000 12000 11025 8000 7350 */
    LXAAC_ERR_CHANNELS = -3,            /* not 1 to 6 */
    LXAAC_ERR_CONFIG = -4,              /* another value out of range */
    LXAAC_ERR_STATE = -5                /* input after the end of input */
};

typedef struct lxaac_config {
    int sample_rate;
    int channels;       /* 1 mono, 2 stereo, 3 L R C, 4 L R C Cs, 5 L R C Ls Rs, 6 L R C LFE Ls Rs (order of WAV files) */
    int format;         /* enum lxaac_format, default LXAAC_S16 */
    int bitrate;        /* average bit/s of all channels together; default 64000 per channel, 5.1: 320000 */
    float quality;      /* 0: use bitrate. 1 to 5, also in between: constant quality, variable bitrate; stereo at 1 about 64, 2 96, 3 128,
                           4 192, 5 256 kbit/s */
    int slow;           /* 1: higher quality at the same bitrate, about three times slower */
    int lowpass;        /* highest frequency in Hz, 0: from the bitrate */
    int adts;           /* 1: packets carry an ADTS header (.aac files, streaming); 0: raw, for MP4 and other containers */
    int threads;        /* lxaac_encode_all only; 0: all cores but one */
    int reserved[7];    /* keep 0 */
} lxaac_config;

typedef struct lxaac_info {
    int bitrate;                /* in use after limiting to what AAC allows; estimate if quality is set */
    int lowpass;
    int max_packet_size;        /* bytes */
    int asc_size;
    uint8_t asc[8];             /* AudioSpecificConfig for MP4 and other containers ("extradata") */
    const char* cpu;            /* instruction set in use */
} lxaac_info;

typedef struct lxaac_packet {
    const uint8_t* data;        /* valid until the next call with this encoder */
    size_t size;
    int64_t pts;                /* first sample, relative to the input: -1024, 0, 1024 .. */
} lxaac_packet;

typedef struct lxaac_stream {
    uint8_t* data;              /* all packets one after the other */
    size_t size;
    uint32_t* packet_size;
    size_t packets;
} lxaac_stream;

typedef struct lxaac_encoder lxaac_encoder;

LXAAC_API const char* lxaac_version(void);
LXAAC_API const char* lxaac_strerror(int err);
LXAAC_API void lxaac_config_init(lxaac_config* cfg, int sample_rate, int channels);

/* NULL on error; the reason goes to *err if err is not NULL */
LXAAC_API lxaac_encoder* lxaac_open(const lxaac_config* cfg, int* err);
LXAAC_API void lxaac_close(lxaac_encoder* enc);
LXAAC_API void lxaac_get_info(const lxaac_encoder* enc, lxaac_info* info);
/* frames = samples per channel, any number. pcm == NULL: end of input. */
LXAAC_API int lxaac_send(lxaac_encoder* enc, const void* pcm, size_t frames);
/* 1: *pkt is the next packet, 0: more input needed (or all packets delivered), < 0: error */
LXAAC_API int lxaac_receive(lxaac_encoder* enc, lxaac_packet* pkt);

/* A whole recording. Free the result with lxaac_stream_free(). info may be NULL. */
LXAAC_API int lxaac_encode_all(const lxaac_config* cfg, const void* pcm, size_t frames, lxaac_stream* out, lxaac_info* info);
LXAAC_API void lxaac_stream_free(lxaac_stream* s);

/* For tests: "C", "SSE2", "AVX2", "NEON" instead of the best one, NULL: automatic. Affects encoders opened later.
 * 0 if this CPU or build does not have it. */
LXAAC_API int lxaac_set_cpu(const char* name);

#ifdef __cplusplus
}
#endif
#endif
