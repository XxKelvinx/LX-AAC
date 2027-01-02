/* SPDX-License-Identifier: MIT */
/* Types shared by the driver (lxaac.c) and the encoder core (core/, compiled once per instruction set). */
#ifndef LXAAC_INTERNAL_H
#define LXAAC_INTERNAL_H
#include <stddef.h>
#include <stdint.h>

#include "bits.h"
#include "compat.h"
#include "tables.h"

#define FRAME 1024
#define MAXB 120          /* bands per channel: 8 groups x 15 */
#define MAXQ 8191         /* largest quantised value */
#define MAXS 24           /* scalefactor candidates per band */
#define NC 16             /* codebooks 0..13, padded */
#define TORD 12           /* highest TNS order */
#define FEAR_BANDS 48
#define FEAR_CELLS 427
#define FEAR_PAD 448      /* cells rounded up, so vectors may run past the end */

enum { ONLY_LONG = 0, LONG_START = 1, EIGHT_SHORT = 2, LONG_STOP = 3 };
enum { NOISE_HCB = 13 };

typedef struct { int order, len, idx[TORD], cmp; } tnsf;    /* order 0: no filter; cmp: all coefficients in -4..3, 3 bits each */

typedef struct {
    int seq, ngroups, glen[8];
    int maxsfb, nb;
    LXA_ALIGN(32) float coef[FRAME + 8];  /* bitstream order (short: per group, per band, per window) */
    LXA_ALIGN(32) float a[FRAME + 8];     /* |coef|^0.75 */
    int boff[MAXB + 1], blen[MAXB];
    float e[MAXB], thr[MAXB];             /* energy, allowed noise */
    short sfmin[MAXB], sfmax[MAXB];       /* no value above 8191 .. band stays representable */
    float amax[MAXB], s05[MAXB];          /* largest a; sum of sqrt|coef| (start of the scalefactor search) */
    float ltf[MAXB];                      /* log2 of the temporal flatness, <= 0 (short blocks: 0) */
    float ton[MAXB];                      /* tonality 0 (noise) .. 1 (tone) */
    float e0[MAXB], thr0[MAXB];           /* the channel itself (L or R), before mid/side */
    float pns[MAXB];                      /* left to the decoder as noise when energy * pns <= allowed noise; 0: never */
    float pns_db[MAXB];                   /* level of that noise */
    float least[MAXB];                    /* least precision at high bitrates: noise / energy */
    float tfl[64];                        /* flatness relative to the TNS noise envelope */
    unsigned char intns[64];              /* band is inside the TNS filter */
    float nul[MAXB];                      /* left out below nul * allowed noise */
    float wr[MAXB], add[MAXB];            /* slow mode: weight of distortion, extra bits */
    int tns_on;
    tnsf tns;                             /* long blocks only */
} chframe;

typedef struct {
    chframe ch[2];
    int ms_present;                       /* 0 none, 1 per band, 2 all */
    unsigned char ms[MAXB];
    unsigned char ms0[MAXB];              /* the first choice, from the analysis: bands with noise keep it */
    double ms_off;                        /* slow mode: offset for which ms[] was chosen (1e9: not yet) */
    chframe alt[2];                       /* slow mode: the other representation of each band */
} frame;

typedef struct { int cb, start, len; } section;

typedef struct {
    int sf[MAXB], cb[MAXB];
    LXA_ALIGN(32) int q[FRAME + 8];
    int wsfb, msp;                        /* written max_sfb and ms_mask_present (in r[0]) */
    int noise[MAXB], nrg[MAXB];           /* PNS: noise band and its energy 2^(nrg/2) */
    section sec[8][MAXB];
    int nsec[8];
    int global_gain;
    int bits;                             /* channel stream without ics_info */
    double J;                             /* weighted distortion + energy error of the chosen path, in bits */
} qres;

/* Everything that depends on bitrate and mode. */
typedef struct {
    int slow, ms_search;                  /* ms_search: choose L/R or M/S by real cost */
    int planning;                         /* block planning of the slow mode: smaller trellis */
    int fear, tries;                      /* use FEAR; scalefactors tried per band (standard mode) */
    float calm;                           /* fluctuating bands that can only be coded coarsely get quieter instead of smeared */
    float tilt;                           /* dB per octave more noise allowed towards high frequencies */
    float pns_hz, pns_db, noise;          /* noise substitution: from this frequency on, this much quieter; preference in music */
    float dens;                           /* at least dens * n lines of a coded band can be non-zero */
    float ms_thr;                         /* allowed noise of M and S = ms_thr * min(L, R) */
    float tr_w, xpen;                     /* trellis: weight of distortion, energy error */
    float short_thr;                      /* factor on the allowed noise in short blocks */
    float silence[2];                     /* bands below this energy per line are dropped (long, short) */
} params;

typedef struct {                          /* one band layout (long, short) */
    int nb;
    double fc[64];
    float z[64], ath[64], tilt[64];
    float spread[64][64];                 /* masking: from band, to band */
    float guard[64];                      /* a clear tone lowers the allowed noise by this much (log2) */
    int tone0[64], tone1[64];             /* lines in which to look for tones */
    int nlow, low1[32];                   /* short blocks: number of low bands, end of each */
    float spread1[32][32];                /* and the spreading between their lines */
    int erb0[64], nerb[64];
    float werb[64][FEAR_BANDS];
} bandtab;

/* One syntactic element (one or two channels): constant while encoding. */
typedef struct {
    void (*read)(const void* src, int ch, long long start, int n, float* out);   /* samples, full scale 32768; zeros outside */
    const void* src;
    int chan[2];
    params p;
    sfb_table sfb;
    int nch, lfe, fs, sri, T, maxL, maxS, coded_bins;
    int cut;                                    /* short blocks: lines used of the last band, 0 = all */
    int *attack, *seq;                    /* first window with an attack (-1 none), window sequence */
    unsigned char* grp;                   /* slow mode, short blocks: bit w = window w belongs to the group of w - 1 */
    float win[4][2048];                   /* 2 * window per sequence (X = 2 sum z cos(...)); EIGHT_SHORT stays empty */
    float ws[256];                        /* short sine window */
    bandtab bt[2];
    int tns0, tns1, tnsm[2];              /* TNS bands of long blocks; split points at 4 and 8 kHz */
    int flo[64], fhi[64];                 /* temporal flatness: short lines per long band */
    float fw[4][16];                      /* weight of the 14 short windows per sequence, sum 1 */
} ectx;

typedef struct {                          /* FEAR: state of two blocks and scratch */
    LXA_ALIGN(32) float prev[FEAR_PAD], prev2[FEAR_PAD];
    LXA_ALIGN(32) float a[FEAR_PAD], l2[FEAR_PAD], r2[FEAR_PAD], lr[FEAR_PAD];
    LXA_ALIGN(32) float gt[FEAR_PAD], jff[FEAR_PAD], jtt[FEAR_PAD], jft[FEAR_PAD];
    LXA_ALIGN(32) float fam[6][FEAR_PAD], prefix[FEAR_PAD];
} fear_state;

typedef struct {                          /* TNS, per channel and block */
    float lt[14][64], lam[64], ex0[64], bits[64];   /* log2 of the masking per window and on average; excess and bits without TNS */
    double ac[3][TORD + 1];               /* autocorrelation of the normalised spectrum from each split point on */
} tns_ch;
typedef struct {
    tnsf t;
    float lpc[TORD], ng;                  /* ng: noise gain of 1/A(z), weighted by the window */
    float en[64], ln[64], thr[64], gain[64];
    LXA_ALIGN(32) float y[FRAME + 8];     /* filtered spectrum */
    int sb;
} tns_cand;

enum { MS_STATES = 8 };
typedef struct {                          /* quantised candidates of the mid/side search, used again for the final trellis */
    LXA_ALIGN(32) uint16_t bits[MAXB][MS_STATES][NC];
    LXA_ALIGN(32) int Q[MS_STATES][FRAME + 8];
    float base[MAXB][MS_STATES];          /* 1e30: too much noise */
    unsigned char cmin[MAXB][MS_STATES];  /* smallest codebook that holds the values */
    int sf[MAXB];                         /* scalefactor of candidate 0, -1: nothing kept */
} kept;
typedef struct {                          /* trellis over (scalefactor, codebook) */
    LXA_ALIGN(32) float dp[MAXB + 1][MAXS][NC];     /* cost before band b */
    LXA_ALIGN(32) uint16_t bits[MAXB][MAXS][NC];
    float mn[MAXB][MAXS], base[MAXB][MAXS];
    const float* tr[MAXB];                /* scalefactor cost tr[b][s - q]; NULL: band without scalefactor */
    LXA_ALIGN(32) int Q[MAXS][FRAME + 8]; /* magnitudes per candidate */
    const kept* K[2];                     /* slow mode: known candidates as L/R and M/S, or NULL */
    const unsigned char* ms;              /* which of the two per band */
} work;

typedef struct {
    LXA_ALIGN(32) float c[MS_STATES][NC]; /* values + distortion + energy error; huge = impossible */
    int sf, zero, noise;                  /* scalefactor of candidate 0 */
} bcost;

typedef struct {                          /* noise-likeness, over two long blocks */
    int t;                                /* block t - 1 is known */
    LXA_ALIGN(32) float power[2][FRAME + 8];
    float lr[64], ll[64], rr[64];         /* products of the channels in the block before */
    float like[64], coh[64], all;         /* 0..1: this band is noise; coherence of L and R; the whole sound is noise */
} noise_state;

typedef struct {                          /* per thread */
    LXA_ALIGN(32) float z[2056], vz[256][8], vX[2][128][8];
    LXA_ALIGN(32) float spec[2][FRAME + 8], fl[2][FRAME + 8];
    float tflat[2][64];
    LXA_ALIGN(32) float tenv[2][14][64];  /* band energy per short window after temporal masking */
    int c;                                /* channel for tenv */
    int fear_t;                           /* FEAR knows blocks fear_t - 1 and fear_t - 2 */
    int plan;                             /* block planning: no TNS, no PNS */
    int w0;                               /* block planning: first window of the only group */
    float cell[2][14][16];                /* block planning: masked energy per channel, window and short band */
    fear_state fear;
    noise_state noise;
    tns_ch tch[2];
    tns_cand tcand[3][4];
    work W;
    bcost B[MAXB][2][2];                  /* [band][M/S][channel] */
    LXA_ALIGN(32) float msdp[2][2][2][MS_STATES][NC];
    kept K[2][2];                         /* [M/S][channel] */
    frame f;                              /* block planning */
    qres r[2];
} wctx;

typedef struct lxa_core {
    const char* name;
    void (*init)(void);                                                            /* fill the constant tables, once */
    void (*attack_energy)(const ectx* e, int t, float be[8]);
    int (*attack_window)(const ectx* e, const float* be, int t);                   /* be: energies of all windows so far */
    void (*analyse)(const ectx* e, wctx* w, int t, frame* f);
    int (*frame_bits)(const ectx* e, wctx* w, frame* f, double off, qres* r, int final);   /* element without its header */
    void (*write_element)(lxa_bw* w, const ectx* e, const frame* f, const qres* r);
    void (*plan_costs)(const ectx* e, wctx* w, int t, double off, float cost[4]);
    unsigned char (*plan_groups)(const ectx* e, wctx* w, int t, double off);
    void (*from_s16)(const int16_t* in, int ch, int nch, int n, float* out);
} lxa_core;

extern const lxa_core lxa_core_c, lxa_core_sse2, lxa_core_avx2, lxa_core_neon;
extern const int lxa_fear_edges[FEAR_BANDS + 1];

#endif
