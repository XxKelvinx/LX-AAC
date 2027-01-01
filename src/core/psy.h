/* SPDX-License-Identifier: MIT */
/* Psychoacoustics: allowed noise per band, temporal flatness, attack detection. */
static LXA_ALIGN(32) float tns_cs[TORD][2][56];   /* cos, sin of (i + 1) theta at 4 points per short window */

INL float sum_log2(const float* x, int n) {
    v8 s = v8_zero();
    int i = 0;
    for (; i + 8 <= n; i += 8) s = v8_add(s, v8_log2(v8_load(x + i)));
    if (i < n) s = v8_add(s, v8_log2(v8_low4(v8_load4(x + i), v8_set1(1.0f))));       /* log2(1) = 0 */
    return v8_sum(s);
}
INL float sum_sq(const float* x, int n) {
    v8 s = v8_zero();
    int i = 0;
    for (; i + 8 <= n; i += 8) { const v8 v = v8_load(x + i); s = v8_fma(v, v, s); }
    if (i < n) { const v8 v = v8_load4(x + i); s = v8_fma(v, v, s); }
    return v8_sum(s);
}
INL void vec_log2(const float* x, float* y, int n) { for (int i = 0; i < n; i += 8) v8_store(y + i, v8_log2(v8_load(x + i))); }   /* n rounded up to 8 */

/* Masking per band from the energies of all bands (32-byte aligned, 64 each) */
INL void masking(const bandtab* t, const float* energy, float* mask) {
    for (int b = 0; b < 64; b += 8) v8_store(mask + b, v8_zero());
    for (int j = 0; j < t->nb; ++j) {
        const v8 e = v8_set1(energy[j]);
        for (int b = 0; b < t->nb; b += 8) v8_store(mask + b, v8_fma(e, v8_load(t->spread[j] + b), v8_load(mask + b)));
    }
}

/* Allowed noise of one group of bands. lfac: log2 of a factor per band. Tonality from the spectral flatness within the
 * band (Johnston), spreading on the Bark scale, threshold in quiet. */
static void psy_bands(chframe* c, int lo, const bandtab* t, const float* lfac) {
    const int nb = t->nb;
    LXA_ALIGN(32) float dens[64], mask[64], lg[64] = {0}, mean[64] = {0}, ton[64], thr[64];       /* lg: mean logarithm */
    const v8 eps = v8_set1(1e-9f), zero = v8_zero(), one = v8_set1(1.0f);
    for (int b = 0; b < nb; ++b) dens[b] = c->e[lo + b] / (float)c->blen[lo + b];
    masking(t, dens, mask);
    for (int b = 0; b < nb; ++b) {
        const float *x = c->coef + c->boff[lo + b], in = 1.0f / (float)c->blen[lo + b];
        const int n = c->blen[lo + b];
        v8 l8 = zero, a8 = zero;
        int i = 0;
        for (; i + 8 <= n; i += 8) { const v8 v = v8_load(x + i), q = v8_fma(v, v, eps); l8 = v8_add(l8, v8_log2(q)); a8 = v8_add(a8, q); }
        if (i < n) {
            const v8 v = v8_load4(x + i), q = v8_fma(v, v, eps);
            l8 = v8_add(l8, v8_log2(v8_low4(q, one))); a8 = v8_add(a8, v8_low4(q, zero));
        }
        lg[b] = v8_sum(l8) * in; mean[b] = v8_sum(a8) * in;
    }
    for (int b = 0; b < nb; b += 8) {
        const v8 alpha = v8_min(v8_max(v8_mul(v8_sub(v8_load(lg + b), v8_log2(v8_load(mean + b))), v8_set1(3.0103f / -60.0f)), zero), one);
        /* tone masks noise, noise masks tone: dB */
        const v8 off = v8_min(v8_fma(alpha, v8_add(v8_load(t->z + b), v8_set1(6.0f)), v8_mul(v8_sub(one, alpha), v8_set1(4.0f))), v8_set1(29.0f));
        const v8 noise = v8_max(v8_mul(v8_load(mask + b), v8_exp2(v8_mul(off, v8_set1(-0.33219281f)))), v8_load(t->ath + b));
        v8_store(ton + b, alpha); v8_store(thr + b, v8_mul(noise, v8_exp2(v8_load(lfac + b))));
    }
    for (int b = 0; b < nb; ++b) { c->ton[lo + b] = ton[b]; c->thr[lo + b] = thr[b] * (float)c->blen[lo + b]; }
}

/* Tones need more precision than the flatness within a band tells: a tone fills most of a band of four lines and looks like
 * noise there. So this looks at 32 lines or more around each band of a long block. log2(mean / geometric mean) of the line
 * energy is about 1.8 for noise; above 2.4 it is a tone, from 6.4 on a clear one. guard: log2 of a factor per band, <= 0. */
static void tone_guard(const chframe* c, const bandtab* t, float* guard) {
    LXA_ALIGN(32) float en[FRAME + 8], lg[FRAME + 8];
    for (int i = 0; i < c->boff[t->nb]; i += 8) {
        const v8 x = v8_load(c->coef + i), q = v8_fma(x, x, v8_set1(100.0f));
        v8_store(en + i, q); v8_store(lg + i, v8_log2(q));
    }
    for (int b = 0; b < t->nb; ++b) {
        v8 e = v8_zero(), l = e;
        int i = t->tone0[b];
        for (; i + 8 <= t->tone1[b]; i += 8) { e = v8_add(e, v8_load(en + i)); l = v8_add(l, v8_load(lg + i)); }
        const float n = (float)(i - t->tone0[b]), tone = (fast_log2(v8_sum(e) / n) - v8_sum(l) / n - 2.4f) / 4;
        guard[b] = -t->guard[b] * (tone < 0 ? 0 : tone > 1 ? 1 : tone);
    }
}

/* The lowest bands of short blocks are several critical bands wide, and bass masks only a part of them. So they get less
 * noise, the more unevenly the masking is spread within the band: (geometric / arithmetic mean)^2 over its lines.
 * nw: windows in the group */
static void uneven_masking(chframe* c, int lo, const bandtab* t, int nw) {
    LXA_ALIGN(32) float en[32] = {0};
    for (int b = 0, l0 = 0; b < t->nlow; l0 = t->low1[b++]) {
        const float* x = c->coef + c->boff[lo + b];
        for (int w = 0; w < nw; ++w) for (int i = l0; i < t->low1[b]; ++i, ++x) en[i] += *x * *x;
    }
    for (int b = 0, l0 = 0; b < t->nlow; l0 = t->low1[b++]) {
        const float n = (float)(t->low1[b] - l0);
        float sum = 0, lg = 0;
        for (int i = l0; i < t->low1[b]; ++i) {
            v8 m = v8_zero();
            for (int j = 0; j < 32; j += 8) m = v8_fma(v8_load(en + j), v8_load(t->spread1[i] + j), m);
            const float mask = 1 + v8_sum(m);
            sum += mask; lg += fast_log2(mask);
        }
        c->thr[lo + b] *= fast_exp2(2 * (lg / n - fast_log2(sum / n)));
    }
}

/* Tonality of a long block: log2(mean / geometric mean) of the line energy in the TNS range, above that of noise */
static float tonality(const ectx* e, int t) {
    LXA_ALIGN(32) float z[2056], S[FRAME + 8];
    float a = 0;
    int nn = 0;
    const v8 eps = v8_set1(1e-3f);
    for (int c = 0; c < e->nch; ++c) {
        e->read(e->src, e->chan[c], (long long)(t - 1) * FRAME, 2048, z);
        for (int i = 0; i < 2048; i += 8) v8_store(z + i, v8_mul(v8_load(z + i), v8_load(e->win[ONLY_LONG] + i)));
        mdct_long(z, S);
        for (int b = e->tns0; b < e->tns1; ++b) {
            const int o = e->sfb.lon[b], n = e->sfb.lon[b + 1] - o;
            v8 s = v8_zero(), g = s;
            int i = 0;
            for (; i + 8 <= n; i += 8) { v8 v = v8_load(S + o + i); v = v8_add(v8_mul(v, v), eps); s = v8_add(s, v); g = v8_add(g, v8_log2(v)); }
            if (i < n) { v8 v = v8_load4(S + o + i); v = v8_add(v8_mul(v, v), eps); s = v8_add(s, v8_low4(v, v8_zero())); g = v8_add(g, v8_log2(v8_low4(v, v8_set1(1.0f)))); }
            a += (float)n * fast_log2(v8_sum(s) / (float)n) - v8_sum(g); nn += n;
        }
    }
    a = a / (float)(nn ? nn : 1) - 1.83f;
    return a > 0 ? a : 0;
}

/* Energy of the first difference (and 1/4 of the second) of 127 samples from m - s p on */
INL float diff_energy(const float* m) {
    LXA_ALIGN(32) float tail[24] = {0};
    v8 s = v8_zero(), h = v8_zero();
    const v8 two = v8_set1(2.0f);
    for (int i = 2; i + 8 <= 128; i += 8) {
        const v8 a = v8_load(m + i), b = v8_load(m + i - 1), d = v8_sub(a, b), q = v8_add(v8_sub(a, v8_mul(two, b)), v8_load(m + i - 2));
        s = v8_fma(d, d, s); h = v8_fma(q, q, h);
    }
    for (int i = 122; i < 128; ++i) { tail[i - 122] = m[i] - m[i - 1]; tail[i - 122 + 8] = m[i] - 2 * m[i - 1] + m[i - 2]; }
    tail[6] = m[1] - m[0];
    const v8 a = v8_load(tail), b = v8_load(tail + 8);
    s = v8_fma(a, a, s); h = v8_fma(b, b, h);
    return 0.75f * v8_sum(s) + 0.125f * v8_sum(h);
}
INL float diff1_energy(const float* m) {
    LXA_ALIGN(32) float tail[8] = {0};
    v8 s = v8_zero();
    for (int i = 1; i + 8 <= 128; i += 8) { const v8 d = v8_sub(v8_load(m + i), v8_load(m + i - 1)); s = v8_fma(d, d, s); }
    for (int i = 121; i < 128; ++i) tail[i - 121] = m[i] - m[i - 1];
    const v8 a = v8_load(tail);
    return v8_sum(v8_fma(a, a, s));
}

/* Attacks: high-frequency energy in blocks of 128 samples, aligned with the short windows. Mid plus twice the side, so
 * attacks missing in the mid are seen. */
static void attack_energy(const ectx* e, int t, float be[8]) {
    LXA_ALIGN(32) float l[FRAME + 8], r[FRAME + 8];
    const long long s0 = -576 + 1024LL * t;
    e->read(e->src, e->chan[0], s0, FRAME, l);
    if (e->nch == 2) {
        const v8 half = v8_set1(0.5f);
        e->read(e->src, e->chan[1], s0, FRAME, r);
        for (int i = 0; i < FRAME; i += 8) {
            const v8 a = v8_load(l + i), b = v8_load(r + i);
            v8_store(l + i, v8_mul(half, v8_add(a, b))); v8_store(r + i, v8_mul(half, v8_sub(a, b)));
        }
    }
    for (int w = 0; w < 8; ++w) {
        be[w] = diff_energy(l + 128 * w);
        if (e->nch == 2) be[w] += 0.75f * 2 * diff1_energy(r + 128 * w);
    }
}

/* Mean frequency (rms) of the first difference of 128 samples in Hz */
static float mean_frequency(const ectx* e, long long start) {
    LXA_ALIGN(32) float x[136];
    float d1 = 0, d2 = 0;
    for (int c = 0; c < e->nch; ++c) {
        e->read(e->src, e->chan[c], start, 128, x);
        for (int i = 2; i < 128; ++i) { const float a = x[i] - x[i - 1], b = x[i - 1] - x[i - 2]; d1 += a * a; d2 += (a - b) * (a - b); }
    }
    return sqrtf(d2 / (d1 + 1e-9f)) * (float)e->fs / 6.2831853f;
}

/* First window of block t with an attack, or -1: three times the average of the last eight. Tones need the resolution of
 * long blocks, so there the attack must be stronger. Low sound rises and falls with its own waveform in windows this short;
 * there an attack must tower above the peaks of the last sixteen. The slow mode only collects candidates here. */
static int attack_window(const ectx* e, const float* be, int t) {
    float ton = -1;
    for (int j = 8 * t; j < 8 * t + 8; ++j) {
        if (be[j] <= 2e5f) continue;
        float avg = 0;
        for (int k = 1; k <= 8 && k <= j; ++k) avg += be[j - k];
        const float th = (e->p.slow ? 2.5f : 3.0f) * avg / 8;
        if (be[j] <= th) continue;
        float peak = 0;
        for (int k = 1; k <= 16 && k <= j; ++k) if (be[j - k] > peak) peak = be[j - k];
        if (be[j] <= 3 * peak && mean_frequency(e, 128LL * j - 576) < 1200) continue;
        if (!e->p.slow) {
            if (ton < 0) ton = tonality(e, t);
            if (be[j] <= th * fast_exp2(2.5f * ton)) continue;
        }
        return j - 8 * t;
    }
    return -1;
}

/* Eight windows of 256 samples from z on, hop apart, times the short window, side by side (lane = window) */
INL void load_short(const ectx* e, const float* z, int hop, float scale, int nw, v8* v) {
    const v8 sc = v8_set1(scale);
    for (int i = 0; i < 256; i += 8) {
        for (int w = 0; w < 8; ++w) v[i + w] = w < nw ? v8_load(z + hop * w + i) : v8_zero();
        v8_transpose(v + i);
        for (int k = 0; k < 8; ++k) v[i + k] = v8_mul(v[i + k], v8_mul(sc, v8_set1(e->ws[i + k])));
    }
}

/* Temporal flatness per band of a long block, 0..1: geometric over arithmetic mean of the band energy in 14 short
 * windows, weighted by the long window, after temporal masking (decay about 5 dB per 2.7 ms, 10 dB ahead). Small = the
 * band fluctuates; noise spread over the whole block is then exposed in the quiet moments (smearing, pre-echo). */
static void time_flatness(const ectx* e, wctx* w, int seq, float* tf) {
    v8 vz[256], vX[2][128], E[16][8];                  /* E[window][band / 8] */
    load_short(e, w->z + 64, 128, 1.0f, 8, vz);
    mdct_short8(vz, vX[0]);
    load_short(e, w->z + 64 + 1024, 128, 1.0f, 6, vz);
    mdct_short8(vz, vX[1]);
    for (int h = 0; h < 2; ++h) for (int k = 0; k < 128; ++k) { const v8 q = v8_mul(vX[h][k], vX[h][k]); vX[h][k] = q; if (w->plan) v8_store(w->vX[h][k], q); }
    const int nb = e->maxL;
    for (int b = 0; b < nb; b += 8)
        for (int h = 0; h < 2; ++h) {
            v8 q[8];
            for (int j = 0; j < 8; ++j) {
                v8 s = v8_set1(1e-3f);
                if (b + j < nb) for (int k = e->flo[b + j]; k < e->fhi[b + j]; ++k) s = v8_add(s, vX[h][k]);
                q[j] = s;
            }
            v8_transpose(q);
            for (int j = 0; j < 8; ++j) E[8 * h + j][b / 8] = q[j];
        }
    const float* wg = e->fw[seq];
    const v8 dec = v8_set1(0.3f), pre = v8_set1(0.1f);
    for (int b = 0; b < nb; b += 8) {
        const int B = b / 8;
        v8 g = v8_zero(), a = g, m = g;
        for (int k = 0; k < 14; ++k) {
            m = v8_max(E[k][B], v8_mul(dec, m));
            if (k < 13) m = v8_max(m, v8_mul(pre, E[k + 1][B]));
            v8_store(w->tenv[w->c][k] + b, m);
            a = v8_fma(v8_set1(wg[k]), m, a);
            g = v8_fma(v8_set1(wg[k]), v8_log2(m), g);
        }
        v8_store(tf + b, v8_min(v8_div(v8_exp2(g), v8_mul(a, v8_set1(0.85f))), v8_set1(1.0f)));      /* 0.85: expected for stationary noise */
    }
}

/* Temporal flatness (log2, <= 0) of the masking course within a group of short windows */
static void group_flatness(const ectx* e, const float* spec, int w0, int nw, float* lfl) {
    const bandtab* bt = &e->bt[1];
    const int nb = bt->nb;
    LXA_ALIGN(32) float m[8][64], d[64];
    float prev[64] = {0};
    for (int k = 0; k < nw; ++k) {
        for (int b = 0; b < nb; ++b) { const int lo = e->sfb.sh[b], len = e->sfb.sh[b + 1] - lo; d[b] = sum_sq(spec + 128 * (w0 + k) + lo, len) / (float)len; }
        masking(bt, d, m[k]);
        for (int b = 0; b < nb; ++b) m[k][b] += bt->ath[b];
    }
    for (int b = 0; b < nb; ++b) {
        float ar = 0, ge = 0;
        for (int k = 0; k < nw; ++k) {
            float v = m[k][b];
            if (0.3f * prev[b] > v) v = 0.3f * prev[b];
            if (k + 1 < nw && 0.1f * m[k + 1][b] > v) v = 0.1f * m[k + 1][b];
            prev[b] = v; ar += v; ge += fast_log2(v);
        }
        const float l = ge / (float)nw - fast_log2(ar / (float)nw) + (nw > 1 ? 0.15f : 0.0f);
        lfl[b] = l < 0 ? l : 0;
    }
}
