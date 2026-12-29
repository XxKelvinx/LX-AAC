/* SPDX-License-Identifier: MIT */
/* Self test, no other program needed: every CPU variant, thread count and block size of the input must give a correct
 * and repeatable stream; odd input must be survived; errors must be reported. Runs a few seconds.
 *   selftest [variant [part]]      variant: C SSE2 AVX2 NEON; part: 0 or 1 = main test standard or slow, 2 = odd input */
#include "../include/lxaac.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failed, checks;
#define CHECK(x, ...) do { ++checks; if (!(x)) { ++failed; printf("FAILED line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t seed = 1;
static double rnd(void) { seed = seed * 1664525u + 1013904223u; return (double)(int32_t)seed / 2147483648.0; }

/* Something like music: tones, noise, attacks, a quiet passage */
static float* test_signal(int rate, int ch, size_t n) {
    float* x = malloc(sizeof *x * (n * (size_t)ch + 1));
    double lp[8] = {0};
    if (!x) exit(2);
    for (size_t i = 0; i < n; ++i) {
        const double t = (double)i / rate, hit = exp(-fmod(t, 0.31) * 40), gain = fmod(t, 3.0) > 2.6 ? 0.003 : 1;
        for (int c = 0; c < ch; ++c) {
            const double z = rnd();
            lp[c] += 0.3 * (z - lp[c]);
            double v = 0.15 * sin(6.283185 * 220 * (c + 1) * t) + 0.08 * sin(6.283185 * 1870 * t) + 0.04 * sin(6.283185 * 5230 * t + c) + 0.05 * lp[c] + 0.5 * hit * z;
            x[i * (size_t)ch + (size_t)c] = (float)(gain * v);
        }
    }
    return x;
}

typedef struct { uint8_t* d; size_t n; size_t packets; } out;
static void add(out* o, const uint8_t* d, size_t n) { o->d = realloc(o->d, o->n + n + 1); if (!o->d) exit(2); memcpy(o->d + o->n, d, n); o->n += n; o->packets++; }

static out live(const lxaac_config* cfg, const float* x, size_t n, size_t step) {
    out o = {0};
    int e = 0;
    lxaac_packet p;
    lxaac_encoder* enc = lxaac_open(cfg, &e);
    CHECK(enc, "lxaac_open: %s", lxaac_strerror(e));
    if (!enc) return o;
    lxaac_info inf;
    lxaac_get_info(enc, &inf);
    for (size_t i = 0; ; i += step) {
        const size_t m = i < n ? (n - i < step ? n - i : step) : 0;
        CHECK(!lxaac_send(enc, m ? x + i * (size_t)cfg->channels : NULL, m), "lxaac_send");
        int r;
        while ((r = lxaac_receive(enc, &p)) > 0) {
            CHECK(p.pts == ((int64_t)o.packets - 1) * 1024, "time stamp");
            CHECK(p.size <= (size_t)inf.max_packet_size && p.size > 0, "packet of %zu bytes", p.size);
            add(&o, p.data, p.size);
        }
        CHECK(r == 0, "lxaac_receive: %d", r);
        if (!m) break;
    }
    CHECK(lxaac_send(enc, x, 1) == LXAAC_ERR_STATE, "input after the end");
    lxaac_close(enc);
    return o;
}

/* Walks through an ADTS stream; returns the number of packets, -1 if damaged */
static long adts_packets(const uint8_t* d, size_t n) {
    long k = 0;
    for (size_t p = 0; p < n; ++k) {
        if (n - p < 7 || d[p] != 0xFF || (d[p + 1] & 0xF6) != 0xF0) return -1;
        const size_t len = (size_t)(d[p + 3] & 3) << 11 | (size_t)d[p + 4] << 3 | d[p + 5] >> 5;
        if (len < 7 || len > n - p) return -1;
        p += len;
    }
    return k;
}

int main(int argc, char** argv) {
    const int part = argc > 2 ? atoi(argv[2]) : -1;
    static const char* const cpus[] = {"C", "SSE2", "AVX2", "NEON"};
    static const int rates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
    printf("LX-AAC %s self test\n", lxaac_version());

    for (int k = 0; k < 4; ++k) {
        if ((argc > 1 && strcmp(argv[1], cpus[k])) || !lxaac_set_cpu(cpus[k])) continue;
        printf("  %s\n", cpus[k]);
        fflush(stdout);
        static double size_c[2];
        const size_t n = 48000 * 6;
        seed = 1;
        float* x = test_signal(48000, 2, n);
        for (int slow = 0; slow < 2; ++slow) {
            if (part >= 0 && part != slow) continue;
            lxaac_config c;
            lxaac_stream a, b;
            lxaac_info i;
            lxaac_config_init(&c, 48000, 2);
            c.format = LXAAC_F32; c.slow = slow; c.adts = 1; c.threads = 1;
            CHECK(!lxaac_encode_all(&c, x, n, &a, &i), "encode");
            CHECK(!strcmp(i.cpu, cpus[k]), "variant in use: %s", i.cpu);
            CHECK(a.packets == (n + 1023) / 1024 + 1 && adts_packets(a.data, a.size) == (long)a.packets, "ADTS stream");
            const double kbps = (double)a.size * 8 * 48 / 1024 / (double)a.packets;
            CHECK(fabs(kbps - 128) < 1.5, "bitrate %.1f instead of 128", kbps);
            if (!k) size_c[slow] = kbps; else if (size_c[slow] > 0) CHECK(fabs(kbps - size_c[slow]) < 0.5, "bitrate differs from the C variant");
            c.threads = 5;
            CHECK(!lxaac_encode_all(&c, x, n, &b, NULL), "encode");
            CHECK(a.size == b.size && !memcmp(a.data, b.data, a.size), "output depends on the number of threads");
            lxaac_stream_free(&a); lxaac_stream_free(&b);

            out p = live(&c, x, n, 1024), q = live(&c, x, n, 777), r = live(&c, x, n, n);
            CHECK(p.packets == (n + 1023) / 1024 + 1 && adts_packets(p.d, p.n) == (long)p.packets, "live ADTS stream");
            CHECK(p.n == q.n && !memcmp(p.d, q.d, p.n) && p.n == r.n && !memcmp(p.d, r.d, p.n), "live output depends on the block size");
            const double lk = (double)p.n * 8 * 48 / 1024 / (double)p.packets;
            CHECK(fabs(lk - 128) < 13, "live bitrate %.1f instead of 128", lk);
            free(p.d); free(q.d); free(r.d);
            c.bitrate = 96000;                              /* attacks where the slow mode plans across several portions */
            for (uint32_t s = 3; s < 5; ++s) {
                seed = s;
                float* y = test_signal(48000, 2, n);
                p = live(&c, y, n, 1024); q = live(&c, y, n, 40000); r = live(&c, y, n, n);
                CHECK(p.n == q.n && !memcmp(p.d, q.d, p.n) && p.n == r.n && !memcmp(p.d, r.d, p.n), "live output depends on the block size");
                free(p.d); free(q.d); free(r.d); free(y);
            }
            float* y = malloc(sizeof *y * 2 * 48000);       /* far too loud, but finite */
            if (!y) return 2;
            for (int t = 0; t < 2 * 48000; ++t) y[t] = 250.0f * (float)sin(6.283185 * 1000 * (t / 2) / 48000.0);
            CHECK(!lxaac_encode_all(&c, y, 48000, &a, NULL) && fabs((double)a.size * 8 - 96000) < 6000, "far too loud: %zu bytes", a.size);
            lxaac_stream_free(&a); free(y);
        }
        free(x);

        if (part >= 0 && part != 2) continue;
        /* every sample rate, channel count, format and some bitrates; very short and strange input */
        for (int r = 0; r < 13; ++r)
            for (int ch = 1; ch <= 6; ++ch) {
                const size_t len = (size_t)(3000 + 1500 * r + 77 * ch);
                float* y = test_signal(rates[r], ch, len);
                if (r % 4 == 1) for (size_t i = 0; i < len * (size_t)ch; ++i) y[i] = i % 9 ? (y[i] > 0 ? 1.0f : -1.0f) : (i % 2 ? (float)NAN : (float)INFINITY);     /* full-scale square, broken values */
                if (r % 4 == 2) memset(y, 0, len * (size_t)ch * sizeof *y);
                lxaac_config c;
                lxaac_stream a;
                lxaac_config_init(&c, rates[r], ch);
                c.format = (r + ch) % 4; c.adts = 1; c.slow = r % 2; c.bitrate = (16000 << (r % 5)) * ch; c.threads = 2;
                if (ch == 3) c.quality = 1.0f + (float)(r % 5);
                CHECK(!lxaac_encode_all(&c, y, len, &a, NULL), "encode %d Hz, %d channels", rates[r], ch);      /* the floats read as any format */
                CHECK(adts_packets(a.data, a.size) == (long)(len + 1023) / 1024 + 1, "%d Hz, %d channels", rates[r], ch);
                lxaac_stream_free(&a);
                if (ch < 3) { c.format = LXAAC_F32; out o = live(&c, y, len, 1000); CHECK(adts_packets(o.d, o.n) == (long)(len + 1023) / 1024 + 1, "live %d Hz, %d channels", rates[r], ch); free(o.d); }
                free(y);
            }
        for (size_t len = 0; len < 3000; len += 499) {
            float* y = test_signal(44100, 2, len);
            lxaac_config c;
            lxaac_stream a;
            lxaac_config_init(&c, 44100, 2);
            c.format = LXAAC_F32; c.slow = (int)(len & 1);
            CHECK(!lxaac_encode_all(&c, y, len, &a, NULL) && a.packets == (len + 1023) / 1024 + 1, "%zu samples", len);
            lxaac_stream_free(&a);
            out o = live(&c, y, len, 1024);
            CHECK(o.packets == (len ? (len + 1023) / 1024 + 1 : 0), "live, %zu samples", len);
            free(o.d); free(y);
        }
    }
    lxaac_set_cpu(NULL);

    lxaac_config c;
    lxaac_info inf;
    int e = 0;
    lxaac_config_init(&c, 44100, 2);
    lxaac_encoder* enc = lxaac_open(&c, &e);
    CHECK(enc, "open");
    if (enc) { lxaac_get_info(enc, &inf); CHECK(inf.asc_size == 2 && inf.asc[0] == 0x12 && inf.asc[1] == 0x10, "AudioSpecificConfig"); lxaac_close(enc); }
    c.sample_rate = 44000; CHECK(!lxaac_open(&c, &e) && e == LXAAC_ERR_SAMPLE_RATE, "wrong sample rate");
    lxaac_config_init(&c, 44100, 7); CHECK(!lxaac_open(&c, &e) && e == LXAAC_ERR_CHANNELS, "wrong channel count");
    lxaac_config_init(&c, 44100, 2); c.quality = 9; CHECK(!lxaac_open(&c, NULL), "wrong quality");
    lxaac_config_init(&c, 44100, 2); c.bitrate = 0; CHECK(!lxaac_open(&c, &e) && e == LXAAC_ERR_CONFIG, "wrong bitrate");
    lxaac_close(NULL);

    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
