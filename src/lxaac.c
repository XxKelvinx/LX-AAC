/* SPDX-License-Identifier: MIT */
/* The library around the encoder core: configuration, choice of the CPU variant, rate control, whole recordings on all
 * cores, and the live encoder.
 *
 * Rate control has one control: an offset in dB on all allowed noise levels. For a whole recording it is searched on a
 * sample of the blocks; then the recording is encoded in chunks of 32 blocks, any chunk on any thread, because only FEAR
 * has a memory (two blocks). The live encoder starts from the usual offset for the bitrate and follows what the
 * material needs. */
#include "../include/lxaac.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"
#include "threads.h"

#define CHUNK 32
#define MAX_ELEMENTS 4
#define MAX_CH 6

/* 48 bands of about one critical bandwidth, in cells of two lines */
const int lxa_fear_edges[FEAR_BANDS + 1] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14, 16, 18, 20, 22, 24, 27, 30, 33, 36, 40, 44, 49, 54,
                                            59, 65, 72, 79, 87, 96, 105, 115, 126, 138, 152, 167, 183, 201, 221, 243, 267, 293, 322, 354, 389, 427};

/* ------------------------------------------------------------------ CPU variants */

#if (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)) && !defined(LXAAC_C_ONLY)
#define HAVE_X86 1
#if defined(_MSC_VER) && !defined(__clang__)
#include <immintrin.h>
static void cpuid(int leaf, int r[4]) { __cpuidex(r, leaf, 0); }
static unsigned long long xcr0(void) { return _xgetbv(0); }
#else
#include <cpuid.h>
static void cpuid(int leaf, int r[4]) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (__get_cpuid_max(0, NULL) >= (unsigned)leaf) __cpuid_count(leaf, 0, a, b, c, d);
    r[0] = (int)a; r[1] = (int)b; r[2] = (int)c; r[3] = (int)d;
}
static unsigned long long xcr0(void) { unsigned a, d; __asm__ volatile("xgetbv" : "=a"(a), "=d"(d) : "c"(0)); return a | (unsigned long long)d << 32; }
#endif
#endif

static const lxa_core* cores[3];         /* usable here, best first */
static int ncores;
static const lxa_core* forced;

static void setup_once(void) {
#if defined(HAVE_X86)
    int r[4], f[4];
    cpuid(1, f); cpuid(7, r);
    const int c1 = f[2], d1 = f[3], os = (c1 >> 27 & 1) && (xcr0() & 6) == 6;
    (void)os; (void)d1;                                      /* a build may leave variants out */
#if !defined(LXAAC_NO_AVX2)
    if (os && (c1 >> 28 & 1) && (c1 >> 12 & 1) && (r[1] >> 5 & 1) && (r[1] >> 3 & 1) && (r[1] >> 8 & 1)) cores[ncores++] = &lxa_core_avx2;   /* AVX, FMA, AVX2, BMI1, BMI2 */
#endif
#if !defined(LXAAC_NO_SSE2)
    if (d1 >> 26 & 1) cores[ncores++] = &lxa_core_sse2;
#endif
#elif (defined(__aarch64__) || defined(_M_ARM64)) && !defined(LXAAC_C_ONLY)
    cores[ncores++] = &lxa_core_neon;
#endif
    cores[ncores++] = &lxa_core_c;
    for (int i = 0; i < ncores; ++i) cores[i]->init();
}
static const lxa_core* pick_core(void) { lxa_once(setup_once); return forced ? forced : cores[0]; }

int lxaac_set_cpu(const char* name) {
    lxa_once(setup_once);
    forced = NULL;
    if (!name) return 1;
    for (int i = 0; i < ncores; ++i) if (!strcmp(cores[i]->name, name)) { forced = cores[i]; return 1; }
    return 0;
}

/* ------------------------------------------------------------------ configuration */

const char* lxaac_version(void) { return LXAAC_VERSION; }

const char* lxaac_strerror(int err) {
    switch (err) {
    case LXAAC_OK: return "no error";
    case LXAAC_ERR_MEMORY: return "out of memory";
    case LXAAC_ERR_SAMPLE_RATE: return "AAC does not have this sample rate";
    case LXAAC_ERR_CHANNELS: return "unsupported number of channels (1 to 6 are possible)";
    case LXAAC_ERR_CONFIG: return "invalid setting";
    case LXAAC_ERR_STATE: return "input after the end of input";
    default: return "unknown error";
    }
}

void lxaac_config_init(lxaac_config* c, int sample_rate, int channels) {
    memset(c, 0, sizeof *c);
    c->sample_rate = sample_rate; c->channels = channels;
    c->format = LXAAC_S16;
    c->bitrate = 64000 * (channels == 6 ? 5 : channels);
}

typedef struct { int id, tag, nch, chan[2]; } element;       /* id: 0 single channel, 1 pair, 3 LFE */

static const element layouts[7][MAX_ELEMENTS + 1] = {        /* input order L R C LFE Ls Rs */
    {{-1, 0, 0, {0, 0}}},
    {{0, 0, 1, {0, 0}}, {-1, 0, 0, {0, 0}}},
    {{1, 0, 2, {0, 1}}, {-1, 0, 0, {0, 0}}},
    {{0, 0, 1, {2, 0}}, {1, 0, 2, {0, 1}}, {-1, 0, 0, {0, 0}}},
    {{0, 0, 1, {2, 0}}, {1, 0, 2, {0, 1}}, {0, 1, 1, {3, 0}}, {-1, 0, 0, {0, 0}}},
    {{0, 0, 1, {2, 0}}, {1, 0, 2, {0, 1}}, {1, 1, 2, {3, 4}}, {-1, 0, 0, {0, 0}}},
    {{0, 0, 1, {2, 0}}, {1, 0, 2, {0, 1}}, {1, 1, 2, {4, 5}}, {3, 0, 1, {3, 0}}, {-1, 0, 0, {0, 0}}},
};

/* What all elements share */
typedef struct {
    const lxa_core* core;
    lxaac_config cfg;
    element el[MAX_ELEMENTS];
    ectx* e[MAX_ELEMENTS];
    int nel, sri, header_bits, maxbits, lowpass, search;    /* maxbits: per block; search: 0 = fixed offset */
    double off;                                             /* start value of the offset */
} setup;

static double table(const double t[][2], int n, double x) {
    if (x <= t[0][0]) return t[0][1];
    for (int i = 1; i < n; ++i) if (x <= t[i][0]) return t[i - 1][1] + (t[i][1] - t[i - 1][1]) * (x - t[i - 1][0]) / (t[i][0] - t[i - 1][0]);
    return t[n - 1][1];
}
static int lowpass_auto(double kbps) {                      /* per channel */
    static const double t[][2] = {{16, 8050}, {24, 10925}, {32, 13800}, {48, 17250}, {64, 19550}, {128, 19550}, {192, 23000}};
    return (int)table(t, 7, kbps);
}
static double offset_guess(double kbps) {                   /* per channel, at 48 kHz */
    static const double t[][2] = {{24, 20.8}, {32, 0.8}, {48, -5.3}, {64, -9.6}, {80, -11.7}, {96, -15.7}, {128, -20.8}, {192, -32}};
    return table(t, 8, kbps);
}

static double bark(double f) { return 13.0 * atan(0.00076 * f) + 3.5 * atan((f / 7500.0) * (f / 7500.0)); }
static double ath_db(double f) {                            /* threshold in quiet (Terhardt), dB SPL */
    const double k = (f < 20.0 ? 20.0 : f) / 1000.0;
    return 3.64 * pow(k, -0.8) - 6.5 * exp(-0.6 * (k - 3.3) * (k - 3.3)) + 1e-3 * k * k * k * k;
}

static void band_table(bandtab* t, const int16_t* edge, int nb, double hz, double line0dB, double tilt, int cells4) {
    const int* fe = lxa_fear_edges;
    t->nb = nb;
    for (int b = 0; b < nb; ++b) {
        const double f = 0.5 * (edge[b] + edge[b + 1]) * hz;
        t->fc[b] = f; t->z[b] = (float)bark(f); t->ath[b] = (float)(line0dB * pow(10.0, ath_db(f) / 10.0));
        /* long blocks: 3 dB more precision below 1 kHz, fading out up to 4 kHz; up to 6 dB more for tones, less above 5 kHz */
        const double dB = 1 / 3.0102999566, low = cells4 || f > 4000 ? 0 : f < 1000 ? 3 : (4000 - f) / 1000;
        t->tilt[b] = (float)(dB * (tilt * log2(f / 1000.0) - low));          /* log2 of the factor */
        t->guard[b] = (float)(dB * 6 * (f < 5000 ? 1 : 5000 / f));
        int lo = edge[b], hi = edge[b + 1];
        if ((hi - lo) % 8) hi += 4;
        while (hi - lo < 32) { if (lo > 0) lo -= 4; hi += 4; }
        t->tone0[b] = lo; t->tone1[b] = hi < edge[nb] ? hi : edge[nb];
        /* cells of FEAR: half a line in long blocks, four per line in short ones */
        const int c0 = cells4 ? 4 * edge[b] : edge[b] / 2, c1 = cells4 ? 4 * edge[b + 1] : (edge[b + 1] + 1) / 2;
        float w[FEAR_BANDS] = {0};
        int first = FEAR_BANDS, last = 0;
        for (int c = c0; c < c1; ++c) {
            const int cl = c < FEAR_CELLS ? c : FEAR_CELLS - 1;
            int e = 0;
            while (cl >= fe[e + 1]) ++e;
            w[e] += 1.0f / (float)(c1 - c0);
            if (e < first) first = e;
            if (e > last) last = e;
        }
        t->erb0[b] = first; t->nerb[b] = last - first + 1;
        for (int e = first; e <= last; ++e) t->werb[b][e - first] = w[e];
    }
    for (int b = 0; b < nb; ++b)
        for (int j = 0; j < nb; ++j) {
            const double dz = bark(t->fc[j]) - bark(t->fc[b]), db = dz >= 0 ? -10.0 * dz : 20.0 * dz;    /* spreading, dB per Bark */
            t->spread[b][j] = db > -60.0 ? (float)pow(10.0, db / 10.0) : 0.0f;
        }
    t->nlow = 0;
    if (!cells4) return;
    while (t->nlow < nb && t->fc[t->nlow] < 3000 && edge[t->nlow + 1] <= 32) { t->low1[t->nlow] = edge[t->nlow + 1]; ++t->nlow; }
    for (int i = 0; i < 32; ++i)
        for (int j = 0; j < 32; ++j) {
            const double dz = bark((i + 0.5) * hz) - bark((j + 0.5) * hz);
            t->spread1[i][j] = (float)pow(10.0, dz >= 0 ? -dz : 2.5 * dz);
        }
}

static void make_windows(ectx* e) {
    double wl[2048];
    const double PI = 3.14159265358979323846;
    for (int i = 0; i < 2048; ++i) wl[i] = sin(PI * (i + 0.5) / 2048.0);
    for (int i = 0; i < 256; ++i) e->ws[i] = (float)sin(PI * (i + 0.5) / 256.0);
    for (int n = 0; n < 2048; ++n) {
        const double start = n < 1024 ? wl[n] : n < 1472 ? 1.0 : n < 1600 ? sin(PI * (128 + n - 1472 + 0.5) / 256.0) : 0.0;
        const double stop = n < 448 ? 0.0 : n < 576 ? sin(PI * (n - 448 + 0.5) / 256.0) : n < 1024 ? 1.0 : wl[n];
        e->win[ONLY_LONG][n] = (float)(2.0 * wl[n]); e->win[LONG_START][n] = (float)(2.0 * start); e->win[LONG_STOP][n] = (float)(2.0 * stop);
    }
    for (int q = 0; q < 4; ++q) {
        double s = 0;
        for (int w = 0; w < 14; ++w) { const double v = e->win[q][192 + 128 * w]; e->fw[q][w] = (float)(v * v); s += v * v; }
        for (int w = 0; w < 14; ++w) e->fw[q][w] = s > 0 ? (float)(e->fw[q][w] / s) : 0;
    }
    for (int b = 0; b < e->maxL; ++b) {      /* at least 6 short lines per band, fewer would only measure chance */
        int lo = e->sfb.lon[b] / 8, hi = (e->sfb.lon[b + 1] + 7) / 8;
        while (hi - lo < 6) { if (lo > 0) --lo; if (hi < 128) ++hi; }
        e->flo[b] = lo; e->fhi[b] = hi;
    }
}

/* kbps: per full channel. Below 64 kbit/s smoothness goes before detail (from listening tests at 48): u = 0 from 64 on,
 * 1 up to 50. */
static params make_params(double kbps, int slow, int nch) {
    params p;
    double u = (64.0 - kbps) / 14.0;
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    p.slow = slow; p.ms_search = slow && nch == 2;
    p.planning = 0;
    /* With many bits every band is fine anyway: the finer points of the model and of the search no longer pay */
    p.fear = kbps < 75; p.tries = kbps < 75 ? 7 : kbps < 120 ? 5 : 4;
    p.calm = (float)(0.5 + 0.5 * u); p.tilt = (float)(2.5 - 0.5 * u);
    p.pns_hz = (float)(10000.0 + 2000.0 * u); p.pns_db = (float)(1.5 + 0.5 * u);
    p.noise = (float)(kbps < 32 ? 3 : kbps < 48 ? (48 - kbps) * 3 / 16 : 0);
    p.dens = (float)(0.05 + 0.03 * u);
    p.ms_thr = p.ms_search ? 0.45f : 0.5f;
    p.tr_w = slow ? 0.9f : 1.0f; p.xpen = slow ? 4.0f : 1.0f;
    p.short_thr = slow ? 0.7f : 0.6f;
    p.silence[0] = 2.82e4f;                                 /* -10 dB SPL per line, full scale 96 dB */
    p.silence[1] = p.silence[0] / 64;
    return p;
}

static ectx* make_element(const element* el, const lxaac_config* cfg, int sri, int lowpass, double kbps) {
    ectx* e = calloc(1, sizeof *e);
    if (!e) return NULL;
    const int fs = cfg->sample_rate;
    e->chan[0] = el->chan[0]; e->chan[1] = el->chan[1];
    e->nch = el->nch; e->lfe = el->id == 3; e->fs = fs; e->sri = sri;
    e->sfb = lxa_sfb(sri);
    e->p = make_params(kbps, cfg->slow, el->nch);
    while (e->maxL < e->sfb.nlong && e->sfb.lon[e->maxL] < (int)((double)lowpass * 2048 / fs)) ++e->maxL;
    while (e->maxS < e->sfb.nshort && e->sfb.sh[e->maxS] < (int)((double)lowpass * 256 / fs + 0.5)) ++e->maxS;
    if (e->maxS < 1) e->maxS = 1;
    if (e->lfe) { e->maxL = 1; while (e->sfb.lon[e->maxL + 1] <= 12) ++e->maxL; }      /* the standard allows 12 lines */
    e->coded_bins = (int)((double)lowpass * 2048 / fs);
    if (cfg->lowpass > 0 && !e->lfe) {                      /* a chosen limit: nearest band of the long blocks, short blocks (bands 3 kHz wide up there) end at the same frequency */
        if (e->maxL > 1 && e->coded_bins - e->sfb.lon[e->maxL - 1] < e->sfb.lon[e->maxL] - e->coded_bins) --e->maxL;
        e->coded_bins = e->sfb.lon[e->maxL];
        const int s = (e->coded_bins + 4) / 8 > 1 ? (e->coded_bins + 4) / 8 : 1;
        for (e->maxS = 1; e->maxS < e->sfb.nshort && e->sfb.sh[e->maxS] < s; ) ++e->maxS;
        if (s < e->sfb.sh[e->maxS]) e->cut = s - e->sfb.sh[e->maxS - 1];
    }
    if (e->coded_bins > 2 * FEAR_CELLS) e->coded_bins = 2 * FEAR_CELLS;
    if (e->coded_bins > FRAME) e->coded_bins = FRAME;
    make_windows(e);
    const double line0 = 2.82e5;                            /* energy of a line at 0 dB SPL, long block (full scale about 96 dB) */
    band_table(&e->bt[0], e->sfb.lon, e->maxL, fs / 2048.0, line0, e->p.tilt, 0);
    band_table(&e->bt[1], e->sfb.sh, e->maxS, fs / 256.0, line0 * (128.0 / 1024.0) * (128.0 / 1024.0), e->p.tilt, 1);
    while (e->tns0 < e->sfb.nlong && e->sfb.lon[e->tns0] < (int)(1400 * 2048.0 / fs)) ++e->tns0;
    e->tns1 = lxa_tns_max_bands[sri] < e->maxL ? lxa_tns_max_bands[sri] : e->maxL;
    for (int g = 0; g < 2; ++g) {
        int b = e->tns0;
        while (b < e->tns1 - 4 && (e->sfb.lon[b] + e->sfb.lon[b + 1]) * 0.5 * fs / 2048 < 4000 * (g + 1)) ++b;
        e->tnsm[g] = b;
    }
    return e;
}

static void setup_free(setup* s) { for (int i = 0; i < MAX_ELEMENTS; ++i) free(s->e[i]); }

static int setup_make(setup* s, const lxaac_config* cfg) {
    static const double vbr[][2] = {{1, 64}, {2, 96}, {3, 128}, {4, 192}, {5, 256}};
    memset(s, 0, sizeof *s);
    s->cfg = *cfg;
    if (cfg->channels < 1 || cfg->channels > MAX_CH) return LXAAC_ERR_CHANNELS;
    s->sri = lxa_rate_index(cfg->sample_rate);
    if (s->sri < 0) return LXAAC_ERR_SAMPLE_RATE;
    if (cfg->format < LXAAC_S16 || cfg->format > LXAAC_F32 || cfg->lowpass < 0 || cfg->threads < 0) return LXAAC_ERR_CONFIG;
    if (cfg->quality != 0 ? !(cfg->quality >= 1 && cfg->quality <= 5) : cfg->bitrate < 1) return LXAAC_ERR_CONFIG;
    const double full = cfg->channels == 6 ? 5.1 : cfg->channels;            /* the LFE channel needs little */
    double rate = cfg->quality > 0 ? table(vbr, 5, cfg->quality) * 500.0 * full * (cfg->sample_rate < 44100 ? cfg->sample_rate / 44100.0 : 1.0) : cfg->bitrate;
    const double lo = 8000.0 * full * cfg->sample_rate / 48000.0, hi = 0.96 * 6144.0 * full * cfg->sample_rate / FRAME;
    rate = rate < lo ? lo : rate > hi ? hi : rate;
    s->cfg.bitrate = (int)(rate + 0.5);
    s->cfg.slow = cfg->slow != 0; s->cfg.adts = cfg->adts != 0;
    s->search = !(cfg->quality > 0);
    const double kbps = s->cfg.bitrate / 1000.0 / full;
    s->off = offset_guess(kbps * 48000 / cfg->sample_rate);
    s->lowpass = cfg->lowpass > 0 ? cfg->lowpass : lowpass_auto(kbps);
    if (s->lowpass > cfg->sample_rate / 2) s->lowpass = cfg->sample_rate / 2;
    if (s->lowpass < 500) s->lowpass = 500;
    s->header_bits = s->cfg.adts ? 56 : 0;
    s->maxbits = 6144 * cfg->channels;
    s->core = pick_core();
    for (const element* l = layouts[cfg->channels]; l->id >= 0; ++l) {
        s->el[s->nel] = *l;
        s->e[s->nel] = make_element(l, &s->cfg, s->sri, s->lowpass, kbps);
        if (!s->e[s->nel++]) { setup_free(s); return LXAAC_ERR_MEMORY; }
    }
    return LXAAC_OK;
}

static void fill_info(const setup* s, lxaac_info* i) {
    memset(i, 0, sizeof *i);
    i->bitrate = s->cfg.bitrate; i->lowpass = s->lowpass;
    i->max_packet_size = s->maxbits / 8;
    const int a = 2 << 11 | s->sri << 7 | s->cfg.channels << 3;      /* AAC-LC, rate, channel configuration */
    i->asc[0] = (uint8_t)(a >> 8); i->asc[1] = (uint8_t)a; i->asc_size = 2;
    i->cpu = s->core->name;
}

/* ------------------------------------------------------------------ one block with all its elements */

typedef struct {
    void* raw[MAX_ELEMENTS];
    wctx* w[MAX_ELEMENTS];
    frame* f;                /* one per element */
    qres (*r)[2];
    uint8_t* buf;
} worker;

static void* alloc64(size_t n, void** raw) {
    *raw = calloc(1, n + 64);
    return *raw ? (void*)(((uintptr_t)*raw + 63) & ~(uintptr_t)63) : NULL;
}
/* the big structs hold aligned arrays, so they need aligned memory */
typedef struct { frame f[MAX_ELEMENTS]; qres r[MAX_ELEMENTS][2]; } framebuf;

static void worker_free(worker* k) { for (int i = 0; i < MAX_ELEMENTS; ++i) free(k->raw[i]); free(k->buf); memset(k, 0, sizeof *k); }
static int worker_make(worker* k, const setup* s, size_t bufsize) {
    memset(k, 0, sizeof *k);
    for (int i = 0; i < s->nel; ++i) {
        k->w[i] = alloc64(sizeof(wctx) + (i ? 0 : sizeof(framebuf)), &k->raw[i]);
        if (!k->w[i]) { worker_free(k); return 0; }
        k->w[i]->fear_t = k->w[i]->noise.t = -1;
    }
    framebuf* b = (framebuf*)(k->w[0] + 1);
    k->f = b->f; k->r = b->r;
    k->buf = malloc(bufsize);
    if (!k->buf) { worker_free(k); return 0; }
    return 1;
}

/* Size of a block in bits, a multiple of 8 */
static int block_bits(const setup* s, worker* k, frame* f, double off, qres (*r)[2], int final) {
    int bits = s->header_bits + 3;                           /* END element */
    for (int i = 0; i < s->nel; ++i) bits += 7 + s->core->frame_bits(s->e[i], k->w[i], &f[i], off, r[i], final);
    return (bits + 7) & ~7;
}

/* Analyse and encode block t; returns bytes */
static size_t encode_block(const setup* s, worker* k, int t, double off, uint8_t* out) {
    for (int i = 0; i < s->nel; ++i) s->core->analyse(s->e[i], k->w[i], t, &k->f[i]);
    int bits = block_bits(s, k, k->f, off, k->r, 1);
    while (bits > s->maxbits) { off += 1.5; bits = block_bits(s, k, k->f, off, k->r, 1); }
    lxa_bw w;
    lxa_bw_init(&w, out, (size_t)s->maxbits / 8);
    if (s->header_bits) {                                    /* ADTS */
        lxa_bw_put(&w, 0xFFF, 12); lxa_bw_put(&w, 1, 4);     /* MPEG-4, no checksum */
        lxa_bw_put(&w, 1, 2); lxa_bw_put(&w, (uint32_t)s->sri, 4); lxa_bw_put(&w, 0, 1); lxa_bw_put(&w, (uint32_t)s->cfg.channels, 3);
        lxa_bw_put(&w, 0, 4); lxa_bw_put(&w, (uint32_t)bits / 8, 13); lxa_bw_put(&w, 0x7FF, 11); lxa_bw_put(&w, 0, 2);
    }
    for (int i = 0; i < s->nel; ++i) {
        lxa_bw_put(&w, (uint32_t)s->el[i].id, 3); lxa_bw_put(&w, (uint32_t)s->el[i].tag, 4);
        s->core->write_element(&w, s->e[i], &k->f[i], k->r[i]);
    }
    lxa_bw_put(&w, 7, 3);
    lxa_bw_align(&w);
    return w.bits / 8;
}

/* ------------------------------------------------------------------ samples */

typedef struct { const void* pcm; long long frames; int format, nch; const lxa_core* core; } pcm_src;

static const int sample_bytes[4] = {2, 3, 4, 4};

/* n interleaved samples of channel ch -> float, full scale 32768; infinities and NaN become 0. More than 30 times full
 * scale is clipped, because the energies would leave the range of float. */
static void convert(const lxa_core* core, int format, const uint8_t* q, int ch, int nch, int n, float* out) {
    const size_t step = (size_t)(sample_bytes[format] * nch);
    if (format == LXAAC_S16 && !((uintptr_t)q & 1)) { core->from_s16((const int16_t*)(const void*)q, ch, nch, n, out); return; }
    q += sample_bytes[format] * ch;
    switch (format) {
    case LXAAC_S16: for (int i = 0; i < n; ++i, q += step) { int16_t v; memcpy(&v, q, 2); out[i] = v; } break;
    case LXAAC_S24: for (int i = 0; i < n; ++i, q += step) out[i] = (float)((int32_t)((uint32_t)q[0] << 8 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 24) >> 8) * (1.0f / 256.0f); break;
    case LXAAC_S32: for (int i = 0; i < n; ++i, q += step) { int32_t v; memcpy(&v, q, 4); out[i] = (float)v * (1.0f / 65536.0f); } break;
    default: for (int i = 0; i < n; ++i, q += step) { float v; memcpy(&v, q, 4); v *= 32768.0f; out[i] = v > -1e7f && v < 1e7f ? (v < -1e6f ? -1e6f : v > 1e6f ? 1e6f : v) : 0.0f; } break;
    }
}

static void read_pcm(const void* src, int ch, long long start, int n, float* out) {
    const pcm_src* s = src;
    long long a = start < 0 ? -start : 0, b = s->frames - start;
    if (a > n) a = n;
    if (b > n) b = n;
    if (b < a) b = a;
    for (int i = 0; i < a; ++i) out[i] = 0;
    for (int i = (int)b; i < n; ++i) out[i] = 0;
    if (b > a) convert(s->core, s->format, (const uint8_t*)s->pcm + (start + a) * sample_bytes[s->format] * s->nch, ch, s->nch, (int)(b - a), out + a);
}

/* ------------------------------------------------------------------ block switching */

/* Window sequences from the attacks */
static void sequences(const int* attack, int* seq, int prev, int t0, int t1, int T) {
    for (int t = t0; t < t1; ++t) {
        const int sh = attack[t] >= 0, nsh = t + 1 < T && attack[t + 1] >= 0, psh = (t > t0 ? seq[t - 1] : prev) == EIGHT_SHORT;
        seq[t] = sh || (psh && nsh) ? EIGHT_SHORT : nsh ? LONG_START : psh ? LONG_STOP : ONLY_LONG;
    }
}
static int near_attack(const int* attack, int t, int T) { return attack[t] >= 0 || (t > 0 && attack[t - 1] >= 0) || (t + 1 < T && attack[t + 1] >= 0); }

/* Slow mode: the cheapest allowed path through the costs of t0..t1-1, coming from sequence prev. Blocks that are not next
 * to an attack stay long. */
static int cheapest_path(const float (*cost)[4], const int* attack, int* seq, int prev, int t0, int t1, int T) {
    unsigned char (*from)[4] = malloc(4 * (size_t)(t1 - t0 + 1));
    float j[4] = {1e30f, 1e30f, 1e30f, 1e30f};
    if (!from) return 0;
    j[prev] = 0;
    for (int t = t0; t < t1; ++t) {
        float n[4], m = 1e30f;
        const int near = near_attack(attack, t, T);
        for (int q = 0; q < 4; ++q) {
            /* long and start follow long or stop; short and stop follow start or short */
            const int l = q == ONLY_LONG || q == LONG_START, p0 = l ? ONLY_LONG : LONG_START, p1 = l ? LONG_STOP : EIGHT_SHORT;
            from[t - t0][q] = (unsigned char)(j[p1] < j[p0] ? p1 : p0);
            n[q] = (j[p1] < j[p0] ? j[p1] : j[p0]) + cost[t][q] + (!near && q != ONLY_LONG ? 1e20f : 0);
            if (n[q] > 1e29f) n[q] = 1e30f;
            if (n[q] < m) m = n[q];
        }
        /* coming from an open start or short sequence into quiet blocks: the way back must stay possible */
        const int only = m > 1e19f;
        for (int q = 0; q < 4; ++q) j[q] = !only && n[q] > 1e19f ? 1e30f : n[q] > 1e29f ? 1e30f : n[q] - m;
    }
    int q = ONLY_LONG;
    for (int k = 1; k < 4; ++k) if (j[k] < j[q] && k != LONG_START) q = k;
    for (int t = t1 - 1; t >= t0; --t) { seq[t] = q; q = from[t - t0][q]; }
    free(from);
    return 1;
}

static ectx plan_view(const ectx* e) { ectx p = *e; p.p.ms_search = 0; p.p.planning = 1; return p; }

/* ------------------------------------------------------------------ a whole recording */

typedef struct { uint8_t* data; size_t len; uint32_t size[CHUNK]; } chunk;

typedef struct {
    setup s;
    int T, nchunk, step;
    worker* k;
    float* be[MAX_ELEMENTS];
    float (*cost[MAX_ELEMENTS])[4];
    ectx* plan[MAX_ELEMENTS];
    frame* F;                /* sample: nel per block */
    int *sbits, sub;
    double off, plan_off;
    chunk* K;
    int* todo;
} job;

static void t_energy(void* v, int w, int i) {
    job* j = v;
    const int t = i / j->s.nel, q = i % j->s.nel;
    (void)w;
    j->s.core->attack_energy(j->s.e[q], t, j->be[q] + 8 * t);
}
static void t_attack(void* v, int w, int i) {
    job* j = v;
    const int t = i / j->s.nel, q = i % j->s.nel;
    (void)w;
    j->s.e[q]->attack[t] = j->s.e[q]->lfe ? -1 : j->s.core->attack_window(j->s.e[q], j->be[q], t);
}
static void t_plan(void* v, int w, int i) {
    job* j = v;
    const int t = i / j->s.nel, q = i % j->s.nel;
    if (near_attack(j->s.e[q]->attack, t, j->T)) j->s.core->plan_costs(j->plan[q], j->k[w].w[q], t, j->plan_off, j->cost[q][t]);
}
static void t_groups(void* v, int w, int i) {
    job* j = v;
    const int t = i / j->s.nel, q = i % j->s.nel;
    if (j->s.e[q]->seq[t] == EIGHT_SHORT) j->s.e[q]->grp[t] = j->s.core->plan_groups(j->plan[q], j->k[w].w[q], t, j->plan_off);
}
static void t_sample(void* v, int w, int i) {
    job* j = v;
    for (int q = 0; q < j->s.nel; ++q) j->s.core->analyse(j->s.e[q], j->k[w].w[q], i * j->step, &j->F[i * j->s.nel + q]);
}
static void t_bits(void* v, int w, int i) {
    job* j = v;
    i *= j->sub;
    j->sbits[i] = block_bits(&j->s, &j->k[w], j->F + i * j->s.nel, j->off, j->k[w].r, 0);
}
static void t_chunk(void* v, int w, int i) {
    job* j = v;
    const int c = j->todo[i], t0 = c * CHUNK, t1 = t0 + CHUNK < j->T ? t0 + CHUNK : j->T;
    chunk* K = &j->K[c];
    size_t len = 0;
    for (int t = t0; t < t1; ++t) { const size_t n = encode_block(&j->s, &j->k[w], t, j->off, j->k[w].buf + len); K->size[t - t0] = (uint32_t)n; len += n; }
    K->data = malloc(len ? len : 1);
    if (!K->data) return;                                    /* seen after the stage */
    memcpy(K->data, j->k[w].buf, len);
    K->len = len;
}

int lxaac_encode_all(const lxaac_config* cfg, const void* pcm, size_t frames, lxaac_stream* out, lxaac_info* info) {
    job J, *j = &J;
    memset(out, 0, sizeof *out);
    memset(j, 0, sizeof *j);
    int err = setup_make(&j->s, cfg);
    if (err) return err;
    const setup* s = &j->s;
    if (info) fill_info(s, info);
    if (frames > (size_t)0x7fffffff / 16 * FRAME) { setup_free(&j->s); return LXAAC_ERR_CONFIG; }
    const pcm_src src = {pcm, (long long)frames, cfg->format, cfg->channels, s->core};
    const int nel = s->nel, fs = cfg->sample_rate, T = j->T = (int)((frames + FRAME - 1) / FRAME) + 1, nchunk = j->nchunk = (T + CHUNK - 1) / CHUNK;
    int threads = cfg->threads > 0 ? cfg->threads : lxa_cpu_count() - 1;
    threads = threads < 1 ? 1 : threads > nchunk ? nchunk : threads > 256 ? 256 : threads;

    /* sample for the rate search: short recordings completely, otherwise every step-th block */
    const int step = j->step = T <= 1200 ? 1 : T / 600 < 16 ? T / 600 : 16, ns = s->search ? (T + step - 1) / step : 0;
    lxa_pool* pool = lxa_pool_new(threads);
    void* Fraw = NULL;
    int ok = pool != NULL;
    threads = ok ? lxa_pool_size(pool) : 1;
    j->k = calloc((size_t)threads, sizeof(worker));
    for (int i = 0; ok && i < threads; ++i) ok = j->k && worker_make(&j->k[i], s, (size_t)CHUNK * (size_t)(s->maxbits / 8 + 16));
    for (int q = 0; q < nel; ++q) {
        ectx* e = s->e[q];
        e->read = read_pcm; e->src = &src; e->T = T;
        e->attack = malloc(sizeof(int) * (size_t)T); e->seq = malloc(sizeof(int) * (size_t)T); e->grp = calloc((size_t)T, 1);
        j->be[q] = malloc(sizeof(float) * 8 * (size_t)(T + 1));
        ok = ok && e->attack && e->seq && e->grp && j->be[q];
    }
    if (ns && (SIZE_MAX - 64) / sizeof(frame) / (size_t)nel >= (size_t)ns) j->F = alloc64(sizeof(frame) * (size_t)ns * (size_t)nel, &Fraw);
    j->sbits = calloc((size_t)ns + 1, sizeof(int));
    j->K = calloc((size_t)nchunk, sizeof(chunk));
    j->todo = malloc(sizeof(int) * (size_t)nchunk);
    unsigned char* got = calloc((size_t)nchunk, 1);
    double* pred = calloc((size_t)nchunk, sizeof(double));       /* expected share of each chunk, from the sample */
    ok = ok && (!ns || j->F) && j->sbits && j->K && j->todo && got && pred;

    if (ok) {
        lxa_parallel(pool, T * nel, 32, t_energy, j);
        lxa_parallel(pool, T * nel, 32, t_attack, j);
        for (int q = 0; q < nel; ++q) sequences(s->e[q]->attack, s->e[q]->seq, ONLY_LONG, 0, T, T);
        if (s->cfg.slow) {
            j->plan_off = s->off;
            for (int q = 0; ok && q < nel; ++q) {
                j->cost[q] = calloc((size_t)T, sizeof *j->cost[q]);
                j->plan[q] = malloc(sizeof(ectx));
                ok = j->cost[q] && j->plan[q];
                if (ok) *j->plan[q] = plan_view(s->e[q]);
            }
            if (ok) lxa_parallel(pool, T * nel, 8, t_plan, j);
            for (int q = 0; ok && q < nel; ++q) ok = cheapest_path((const float (*)[4])j->cost[q], s->e[q]->attack, s->e[q]->seq, ONLY_LONG, 0, T, T);
            if (ok) lxa_parallel(pool, T * nel, 8, t_groups, j);
        }
    }
    const double target = (double)s->cfg.bitrate * T * FRAME / fs, lt = log(target);
    double slope = -0.045;                                       /* d ln(bits) / d offset: start value */
    j->off = s->off;
    if (ok && ns) {
        lxa_parallel(pool, ns, 4, t_sample, j);
        double off = s->off, po = 0, pl = 0, bo = off, be = 1e9, lo = -60, hi = 60;
        const double tol = step > 1 ? 0.06 : 6e-4;               /* the rest is calculated, and long recordings are corrected on the way */
        for (int it = 0; it < 14; ++it) {
            const int sub = j->sub = step > 1 && it == 0 ? 3 : 1, m = (ns + sub - 1) / sub;     /* first only every third block */
            double sum = 0;
            j->off = off;
            lxa_parallel(pool, m, 8, t_bits, j);
            for (int i = 0; i < m; ++i) sum += j->sbits[i * sub];
            const double l = log(sum * T / m), d = l - lt;
            if (sub == 1 && fabs(d) < fabs(be)) { be = d; bo = off; }
            if (d > 0) lo = off; else hi = off;
            if (it > 0 && fabs(off - po) > 1e-4) {
                const double sl = (l - pl) / (off - po);
                if (sl < -0.005 && sl > -0.4) slope = sl;
                else if (fabs(sl) < 5e-4 && fabs(d) > 0.02 && sub == 1) break;       /* the target cannot be reached */
            }
            po = off; pl = l;
            if (sub == 1 && fabs(d) < tol) break;
            double n1 = off - d / slope;
            n1 = n1 > off + 15 ? off + 15 : n1 < off - 15 ? off - 15 : n1;
            if (it > 3 && (n1 <= lo || n1 >= hi)) n1 = 0.5 * (lo + hi);
            n1 = n1 < -60 ? -60 : n1 > 60 ? 60 : n1;
            if (n1 == off) break;
            off = n1;
        }
        j->off = bo;
        if (step > 1 && fabs(be) < 0.1) j->off -= be / slope;
    }
    if (ok) {
        double sum = 0;
        for (int i = 0; i < ns; ++i) { pred[i * step / CHUNK] += j->sbits[i]; sum += j->sbits[i]; }
        const double mean = ns ? sum / ns : 1;
        for (int c = 0; c < nchunk; ++c) {                       /* few blocks per chunk: pull towards the mean */
            const int t1 = (c + 1) * CHUNK < T ? (c + 1) * CHUNK : T;
            int n0 = 0;
            for (int t = c * CHUNK; t < t1; ++t) n0 += ns && t % step == 0;
            pred[c] = (pred[c] + mean) / (n0 + 1) * (t1 - c * CHUNK);
        }
        sum = 0;
        for (int c = 0; c < nchunk; ++c) sum += pred[c];
        for (int c = 0; c < nchunk; ++c) pred[c] /= sum;
    }
    /* Encode in stages: half of the chunks (spread evenly), half of the rest and so on. After each stage it is better known
     * what the recording needs; the rest gets a slightly different offset (at most 0.5 dB, inaudible) to meet the bitrate. */
    const double off = j->off;
    double done = 0, ref = 0, est = 0;                           /* bits so far; the same at offset off; expected share */
    for (int left = nchunk, stage = 0; ok && left > 0; ++stage) {
        const int all = step == 1 || !ns || left <= 4;
        int m = 0;
        for (int c = 0, k = 0; c < nchunk; ++c) if (!got[c]) { if (all || (k & 1) == 0) j->todo[m++] = c; ++k; }
        if (stage > 0 && ns && step > 1 && est < 1) {
            const double need = ref / est * (1 - est), have = target - done;
            double d = have > 0 ? log(have / need) / slope : 0.5;
            d = d > 0.5 ? 0.5 : d < -0.5 ? -0.5 : d;
            j->off = off + d;
        }
        lxa_parallel(pool, m, 1, t_chunk, j);
        for (int i = 0; i < m; ++i) ok &= j->K[j->todo[i]].data != NULL;
        double add = 0;
        for (int i = 0; i < m; ++i) { got[j->todo[i]] = 1; est += pred[j->todo[i]]; add += 8.0 * (double)j->K[j->todo[i]].len; }
        done += add; ref += add * exp(slope * (off - j->off));
        left -= m;
    }
    if (ok) {
        size_t len = 0;
        for (int c = 0; c < nchunk; ++c) len += j->K[c].len;
        out->data = malloc(len ? len : 1); out->packet_size = malloc(sizeof(uint32_t) * (size_t)T);
        ok = out->data && out->packet_size;
        for (int c = 0; ok && c < nchunk; ++c) {
            memcpy(out->data + out->size, j->K[c].data, j->K[c].len); out->size += j->K[c].len;
            for (int t = c * CHUNK; t < T && t < (c + 1) * CHUNK; ++t) out->packet_size[out->packets++] = j->K[c].size[t % CHUNK];
        }
        if (!ok) lxaac_stream_free(out);
    }
    lxa_pool_free(pool);
    for (int i = 0; j->k && i < threads; ++i) worker_free(&j->k[i]);
    for (int c = 0; j->K && c < nchunk; ++c) free(j->K[c].data);
    for (int q = 0; q < nel; ++q) { free(s->e[q]->attack); free(s->e[q]->seq); free(s->e[q]->grp); free(j->be[q]); free(j->cost[q]); free(j->plan[q]); }
    free(j->k); free(j->K); free(j->todo); free(got); free(pred); free(j->sbits); free(Fraw);
    setup_free(&j->s);
    return ok ? LXAAC_OK : LXAAC_ERR_MEMORY;
}

void lxaac_stream_free(lxaac_stream* s) { free(s->data); free(s->packet_size); memset(s, 0, sizeof *s); }

/* ------------------------------------------------------------------ live encoder */

/* Blocks are numbered from the start of a sliding window. Sample 0 of the window sits at index PAST in the buffer. */
#define PAST (3 * FRAME)
#define WIN 96                /* blocks in the window */
#define AHEAD 4               /* slow mode: attacks known beyond the planned blocks */

struct lxaac_encoder {
    setup s;
    worker k;
    float* pcm[MAX_CH];
    long long have;           /* samples in the window */
    int64_t base;             /* number of the first block of the window */
    int eof;
    int T;                    /* blocks of the window that exist (after the end of input), else large */
    int next, known, planned; /* next block to encode; blocks with attack[]; blocks with seq[] */
    int prev;                 /* window sequence before the planned blocks */
    float* be[MAX_ELEMENTS];
    ectx* plan[MAX_ELEMENTS];
    float (*cost)[4];
    /* rate control */
    double off0, off, sum, weight, debt;
    const uint8_t* rest;      /* input not yet taken */
    size_t nrest;
    uint8_t* own;             /* copy of it */
    size_t own_cap;
};

static void read_live(const void* src, int ch, long long start, int n, float* out) {
    const lxaac_encoder* c = src;
    const float* p = c->pcm[ch];
    if (start + n <= c->have) { memcpy(out, p + PAST + start, sizeof(float) * (size_t)n); return; }
    for (int i = 0; i < n; ++i) out[i] = start + i < c->have ? p[PAST + start + i] : 0.0f;
}

lxaac_encoder* lxaac_open(const lxaac_config* cfg, int* err) {
    int e0, *e = err ? err : &e0;
    lxaac_encoder* c = calloc(1, sizeof *c);
    if (!c) { *e = LXAAC_ERR_MEMORY; return NULL; }
    *e = setup_make(&c->s, cfg);
    if (*e) { free(c); return NULL; }
    setup* s = &c->s;
    int ok = worker_make(&c->k, s, (size_t)s->maxbits / 8 + 16);
    for (int i = 0; i < cfg->channels; ++i) ok &= (c->pcm[i] = calloc(PAST + WIN * FRAME, sizeof(float))) != NULL;
    c->cost = calloc(WIN + 1, sizeof *c->cost);
    ok &= c->cost != NULL;
    for (int q = 0; q < s->nel; ++q) {
        ectx* x = s->e[q];
        x->read = read_live; x->src = c; x->T = 1 << 30;
        x->attack = calloc(WIN + 1, sizeof(int)); x->seq = calloc(WIN + 1, sizeof(int)); x->grp = calloc(WIN + 1, 1);
        c->be[q] = calloc(8 * (WIN + 1), sizeof(float));
        c->plan[q] = malloc(sizeof(ectx));
        ok &= x->attack && x->seq && x->grp && c->be[q] && c->plan[q];
        if (c->plan[q]) *c->plan[q] = plan_view(x);
    }
    c->T = 1 << 30; c->prev = ONLY_LONG;
    c->off0 = c->off = s->off;
    if (!ok) { lxaac_close(c); *e = LXAAC_ERR_MEMORY; return NULL; }
    return c;
}

void lxaac_close(lxaac_encoder* c) {
    if (!c) return;
    for (int q = 0; q < c->s.nel; ++q) { free(c->s.e[q]->attack); free(c->s.e[q]->seq); free(c->s.e[q]->grp); free(c->be[q]); free(c->plan[q]); }
    for (int i = 0; i < MAX_CH; ++i) free(c->pcm[i]);
    worker_free(&c->k); setup_free(&c->s);
    free(c->cost); free(c->own); free(c);
}

void lxaac_get_info(const lxaac_encoder* c, lxaac_info* info) { fill_info(&c->s, info); }

/* Move as much waiting input as fits into the window */
static void take(lxaac_encoder* c) {
    const int nch = c->s.cfg.channels, fmt = c->s.cfg.format;
    long long room = (long long)WIN * FRAME - c->have;
    const size_t n = (long long)c->nrest < room ? c->nrest : (size_t)room;
    if (!n) return;
    for (int i = 0; i < nch; ++i)
        for (size_t p = 0; p < n; ) {                         /* convert() counts in int */
            const int m = n - p < 65536 ? (int)(n - p) : 65536;
            convert(c->s.core, fmt, c->rest + p * (size_t)(sample_bytes[fmt] * nch), i, nch, m, c->pcm[i] + PAST + c->have + p);
            p += (size_t)m;
        }
    c->have += (long long)n; c->nrest -= n;
    c->rest += n * (size_t)(sample_bytes[fmt] * nch);
}

int lxaac_send(lxaac_encoder* c, const void* pcm, size_t frames) {
    if (!pcm) { c->eof = 1; return LXAAC_OK; }
    if (c->eof) return LXAAC_ERR_STATE;
    if (!frames) return LXAAC_OK;
    const size_t fb = (size_t)(sample_bytes[c->s.cfg.format] * c->s.cfg.channels);
    if (!c->nrest) { c->rest = pcm; c->nrest = frames; take(c); pcm = c->rest; frames = c->nrest; c->nrest = 0; if (!frames) return LXAAC_OK; }
    /* the window is full: keep the rest */
    if (frames > ((size_t)-1) / fb / 2 - c->nrest) return LXAAC_ERR_MEMORY;
    if (c->nrest && c->rest != c->own) { memmove(c->own, c->rest, c->nrest * fb); c->rest = c->own; }
    if ((c->nrest + frames) * fb > c->own_cap) {
        const size_t cap = (c->nrest + frames) * fb * 2;
        uint8_t* t = realloc(c->own, cap);
        if (!t) return LXAAC_ERR_MEMORY;
        c->own = t; c->own_cap = cap;
    }
    memcpy(c->own + c->nrest * fb, pcm, frames * fb);
    c->rest = c->own; c->nrest += frames;
    return LXAAC_OK;
}

/* Drop the blocks before next - 2 (FEAR and the attack detection look back) */
static void slide(lxaac_encoder* c) {
    const int d = c->next - 2;
    if (d <= 0) return;
    const long long keep = c->have - (long long)d * FRAME + PAST;
    for (int i = 0; i < c->s.cfg.channels; ++i) if (keep > 0) memmove(c->pcm[i], c->pcm[i] + (size_t)d * FRAME, sizeof(float) * (size_t)keep);
    for (int q = 0; q < c->s.nel; ++q) {
        ectx* x = c->s.e[q];
        const size_t m = (size_t)(WIN + 1 - d);
        memmove(x->attack, x->attack + d, m * sizeof(int)); memmove(x->seq, x->seq + d, m * sizeof(int)); memmove(x->grp, x->grp + d, m);
        memmove(c->be[q], c->be[q] + 8 * d, 8 * m * sizeof(float));
        c->k.w[q]->fear_t -= d;
    }
    c->have -= (long long)d * FRAME; c->base += d;
    c->next -= d; c->known -= d; c->planned -= d;
    if (c->eof && c->T < 1 << 30) c->T -= d;
}

int lxaac_receive(lxaac_encoder* c, lxaac_packet* pkt) {
    setup* s = &c->s;
    const int slow = s->cfg.slow, nel = s->nel;
    for (;;) {
        if (c->nrest && c->have >= (long long)(WIN - 1) * FRAME && c->next > WIN / 2) slide(c);
        if (c->nrest) take(c);
        const int end = c->eof && !c->nrest;
        if (end && c->T == 1 << 30) c->T = c->base == 0 && c->have == 0 ? 0 : (int)((c->have + FRAME - 1) / FRAME) + 1;
        for (int q = 0; q < nel; ++q) s->e[q]->T = c->plan[q]->T = c->T;
        /* attacks of every block whose samples are there */
        while (c->known < c->T && (end || c->have >= (long long)(c->known + 1) * FRAME)) {
            for (int q = 0; q < nel; ++q) {
                s->core->attack_energy(s->e[q], c->known, c->be[q] + 8 * c->known);
                s->e[q]->attack[c->known] = s->e[q]->lfe ? -1 : s->core->attack_window(s->e[q], c->be[q], c->known);
            }
            c->known++;
        }
        if (c->next < c->planned) break;
        const int all = end && c->known == c->T;
        if (all && c->planned == c->T) return 0;
        /* window sequences: the fast mode needs the attack of the next block, the slow mode plans 32 at a time */
        /* always the same 32 with the same view ahead, so that it does not matter in which portions the input comes */
        const int t0 = c->planned, part = slow && c->have / FRAME >= t0 + CHUNK + AHEAD;
        const int t1 = part ? t0 + CHUNK : all ? c->T : c->known - 1, view = part ? t1 + AHEAD : c->known;
        if (t1 > t0 && (!slow || all || part)) {
            for (int q = 0; q < nel; ++q) {
                ectx* e = s->e[q];
                const int prev = t0 > 0 ? e->seq[t0 - 1] : ONLY_LONG;
                if (!slow) { sequences(e->attack, e->seq, prev, t0, t1, c->T); continue; }
                for (int t = t0; t < view; ++t) {
                    c->cost[t][0] = c->cost[t][1] = c->cost[t][2] = c->cost[t][3] = 0;
                    if (near_attack(e->attack, t, view)) s->core->plan_costs(c->plan[q], c->k.w[q], t, c->off, c->cost[t]);
                }
                if (!cheapest_path((const float (*)[4])c->cost, e->attack, e->seq, prev, t0, view, view)) return LXAAC_ERR_MEMORY;
                for (int t = t0; t < t1; ++t) if (e->seq[t] == EIGHT_SHORT) e->grp[t] = s->core->plan_groups(c->plan[q], c->k.w[q], t, c->off);
            }
            c->planned = t1;
            continue;
        }
        if (c->nrest && c->next > 2) { slide(c); continue; }
        return 0;
    }
    /* Rate control: the constant offset that would have met the target so far (slowly forgetting, and starting with half
     * a second of belief in the usual value), plus paying back what was spent too much or too little. */
    const double target = (double)s->cfg.bitrate * FRAME / s->cfg.sample_rate, slope = -0.045, sec = (double)s->cfg.sample_rate / FRAME;
    if (s->search) {
        const double avg = (c->sum + target * 0.5 * sec) / (c->weight + 0.5 * sec);
        double want = target - c->debt / (5 * sec);
        want = want < 0.7 * target ? 0.7 * target : want > 1.4 * target ? 1.4 * target : want;
        const double o = c->off0 + log(want / avg) / slope;
        c->off = o < -60 ? -60 : o > 60 ? 60 : o;
    }
    pkt->size = encode_block(s, &c->k, c->next, c->off, c->k.buf);
    pkt->data = c->k.buf;
    pkt->pts = (c->base + c->next - 1) * FRAME;
    if (s->search) {
        const double bits = 8.0 * (double)pkt->size, forget = 1 - 1 / (30 * sec);
        c->sum = c->sum * forget + bits * exp(-slope * (c->off - c->off0)); c->weight = c->weight * forget + 1;
        c->debt += bits - target;
        const double lim = 20 * sec * target;                  /* silence saves nothing for later beyond this */
        c->debt = c->debt < -lim ? -lim : c->debt > lim ? lim : c->debt;
    }
    c->next++;
    return 1;
}
