/* SPDX-License-Identifier: MIT */
/* Temporal noise shaping in long blocks, decided analytically. A filter pays off if
 *
 *     line bits saved + 0.5 * pre-echo avoided  >  its side information.
 *
 *  - Line bits with and without the filter at equal audibility: the allowed noise T holds for noise spread evenly over
 *    the block and was lowered by the temporal flatness of the band. With TNS the noise follows h = 1/|A|^2; what counts
 *    then is the flatness of masking / h, and T is divided by the noise gain of the filter.
 *  - Pre-echo: how far (log2) the noise in the 14 short windows rises above the course of the masking.
 * Candidates: three ranges (from 1.4, 4 and 8 kHz), each with one filter for both channels (keeps mid/side useful) or one
 * per channel. The first band follows from the accumulated benefit from top to bottom. */
static double tns_kq[16], tns_kth[16], tns_lag[TORD + 1];   /* reflection coefficient per index + 8, lower limit, lag window */

static void tns_init(void) {
    const double PI = 3.14159265358979323846;
    for (int k = 0; k < 56; ++k) for (int i = 0; i < TORD; ++i) {
        const double th = PI * (64 + 128 * (k / 4) + 80 + 32 * (k % 4) + 512.5) / 1024.0 * (i + 1);
        tns_cs[i][0][k] = (float)cos(th); tns_cs[i][1][k] = (float)sin(th);
    }
    for (int i = -8; i < 8; ++i) {       /* 4-bit resolution */
        const double iq = 7.5 / (PI / 2), iqm = 8.5 / (PI / 2), h = i - 0.5;
        tns_kq[i + 8] = sin(i / (i >= 0 ? iq : iqm)); tns_kth[i + 8] = i == -8 ? -2 : sin(h / (h >= 0 ? iq : iqm));
    }
    for (int l = 0; l <= TORD; ++l) tns_lag[l] = exp(-0.5 * 0.05 * 0.05 * l * l);
}

/* Reflection coefficients -> LPC as in the decoder */
static void tns_lpc(const tnsf* t, float* out) {
    double lpc[TORD] = {0};
    for (int j = 0; j < t->order; ++j) {
        const double r = tns_kq[t->idx[j] + 8];
        lpc[j] = r;
        for (int i = 0; i < (j + 1) >> 1; ++i) {
            const double f = lpc[i], b = lpc[j - 1 - i];
            lpc[i] = f + r * b;
            lpc[j - 1 - i] = b + r * f;
        }
    }
    for (int i = 0; i < t->order; ++i) out[i] = (float)lpc[i];
}
static int tns_idx_of(double k) {
    int i = 0;
    while (i < 15 && k >= tns_kth[i + 1]) ++i;
    return i - 8;
}

/* Bits of the lines x[0..n): sum of 0.5 log2(1 + inv x^2); *en = energy. Per line, not per band: only then it shows if a
 * filter smears the peaks of a tone. */
INL float line_bits(const float* x, int n, float inv, float* en) {
    const v8 k = v8_set1(inv), one = v8_set1(1.0f);
    v8 s = v8_zero(), e = s;
    int i = 0;
    for (; i + 8 <= n; i += 8) { v8 v = v8_load(x + i); v = v8_mul(v, v); e = v8_add(e, v); s = v8_add(s, v8_log2(v8_fma(k, v, one))); }
    if (i < n) { v8 v = v8_load4(x + i); v = v8_mul(v, v); e = v8_add(e, v); s = v8_add(s, v8_log2(v8_fma(k, v, one))); }
    if (en) *en = v8_sum(e);
    return 0.5f * v8_sum(s);
}

static void tns_prepare(const ectx* e, const wctx* w, const chframe* C, int c, int seq, tns_ch* H) {
    const int s0 = e->tns0, s1 = e->tns1, start = e->sfb.lon[s0];
    const float* wg = e->fw[seq];
    LXA_ALIGN(32) float am[64];
    for (int b = 0; b < 64; b += 8) {
        v8 s = v8_zero();
        for (int k = 0; k < 14; ++k) s = v8_add(s, v8_mul(v8_set1(wg[k]), v8_load(w->tenv[c][k] + b)));
        v8_store(am + b, s);
    }
    for (int k = 0; k < 14; ++k) vec_log2(w->tenv[c][k], H->lt[k], s1);
    memset(H->lam, 0, sizeof H->lam);
    vec_log2(am, H->lam, s1);
    for (int b = 0; b < 64; b += 8) {
        const v8 l = v8_load(H->lam + b);
        v8 s = v8_zero();
        for (int k = 0; k < 14; ++k) s = v8_add(s, v8_mul(v8_set1(wg[k]), v8_max(v8_sub(l, v8_load(H->lt[k] + b)), v8_zero())));
        v8_store(H->ex0 + b, s);
    }
    float buf[FRAME + 32], *y = buf + 16;              /* zeros in front: y[i - l] without a check */
    memset(buf, 0, sizeof buf);
    for (int b = s0; b < s1; ++b) {
        const float *x = C->coef + C->boff[b], g = sqrtf((float)C->blen[b] / (C->e[b] + 1e-9f));
        float* d = y + C->boff[b] - start;
        for (int i = 0; i < C->blen[b]; ++i) d[i] = x[i] * g;
        H->bits[b] = line_bits(x, C->blen[b], 0.5f * (float)C->blen[b] / C->thr[b], NULL);
    }
    for (int g = 2; g >= 0; --g) {
        const int i1 = e->sfb.lon[g < 2 ? e->tnsm[g] : s1] - start;
        int i = e->sfb.lon[g ? e->tnsm[g - 1] : s0] - start;
        double* r = H->ac[g];
        v8 ac[TORD + 1];
        for (int l = 0; l <= TORD; ++l) ac[l] = v8_zero();
        for (; i + 8 <= i1; i += 8) {
            const v8 v = v8_load(y + i);
            for (int l = 0; l <= TORD; ++l) ac[l] = v8_fma(v, v8_load(y + i - l), ac[l]);
        }
        for (int l = 0; l <= TORD; ++l) r[l] = v8_sum(ac[l]);
        for (; i < i1; ++i) for (int l = 0; l <= TORD; ++l) r[l] += y[i] * y[i - l];
        if (g < 2) for (int l = 0; l <= TORD; ++l) r[l] += H->ac[g + 1][l];
    }
}

/* Filter from the autocorrelation (Levinson-Durbin). Order by bits: n / 4 * log2(gain) - 4 per coefficient. 0 = useless. */
static int tns_design(const double* ac, int n, tnsf* t) {
    double r[TORD + 1], a[TORD + 1] = {1}, tmp[TORD + 1], kl[TORD], err, c2 = 0;
    float best = 0;
    int bo = 0;
    if (ac[0] <= 0) return 0;
    for (int l = 1; l <= TORD; ++l) c2 += ac[l] * ac[l];
    if (c2 < 0.1 * ac[0] * ac[0]) return 0;          /* uncorrelated: no gain (the usual case, saves time) */
    for (int l = 0; l <= TORD; ++l) r[l] = ac[l] * tns_lag[l];
    err = r[0] * (1 + 1e-9);
    for (int m = 1; m <= TORD; ++m) {
        double acc = r[m];
        for (int i = 1; i < m; ++i) acc += a[i] * r[m - i];
        const double km = -acc / err;
        kl[m - 1] = km;
        for (int i = 1; i < m; ++i) tmp[i] = a[i] + km * a[m - i];
        for (int i = 1; i < m; ++i) a[i] = tmp[i];
        a[m] = km; err *= 1 - km * km;
        if (err <= 0) return 0;
        const float g = 0.25f * (float)n * fast_log2((float)(r[0] / err)) - 4.0f * (float)m;
        if (g > best) { best = g; bo = m; }
    }
    if (r[0] < 1.07 * err) return 0;
    for (int i = 0; i < bo; ++i) t->idx[i] = tns_idx_of(kl[i]);
    while (bo > 0 && !t->idx[bo - 1]) --bo;
    t->cmp = 1;
    for (int i = 0; i < bo; ++i) if (t->idx[i] < -4 || t->idx[i] > 3) t->cmp = 0;
    t->order = bo;
    return bo;
}

/* Benefit of filter X->t on channel c per band from s0 on, in bits */
static void tns_eval(const ectx* e, const wctx* w, const chframe* C, const tns_ch* H, int c, int seq, int s0, tns_cand* X) {
    const int s1 = e->tns1, start = e->sfb.lon[s0], n = e->sfb.lon[s1] - start, o = X->t.order;
    const float *wg = e->fw[seq], *l = X->lpc;
    LXA_ALIGN(32) float buf[FRAME + 32], p[56], h[14], ih[14], lh[14];
    float *z = buf + 16, *y = X->y + start, ng = 0, slh = 0;
    tns_lpc(&X->t, X->lpc);
    memset(buf, 0, 16 * sizeof(float));
    memcpy(z, w->spec[c] + start, sizeof(float) * (size_t)n); memset(z + n, 0, 8 * sizeof(float));
    for (int i = 0; i < n; i += 8) {                 /* n a multiple of 4, y has room */
        v8 v = v8_load(z + i);
        for (int j = 0; j < o; ++j) v = v8_fma(v8_set1(l[j]), v8_load(z + i - 1 - j), v);
        v8_store(y + i, v);
    }
    /* noise envelope |1/A|^2 in the 14 short windows: sample n of the block sits at theta = pi (n + 512.5) / 1024 */
    for (int k = 0; k < 56; k += 8) {
        v8 re = v8_set1(1.0f), im = v8_zero();
        for (int j = 0; j < o; ++j) { const v8 v = v8_set1(l[j]); re = v8_add(re, v8_mul(v, v8_load(tns_cs[j][0] + k))); im = v8_add(im, v8_mul(v, v8_load(tns_cs[j][1] + k))); }
        v8_store(p + k, v8_div(v8_set1(0.25f), v8_add(v8_mul(re, re), v8_mul(im, im))));
    }
    for (int k = 0; k < 14; ++k) { h[k] = p[4 * k] + p[4 * k + 1] + p[4 * k + 2] + p[4 * k + 3]; ng += wg[k] * h[k]; }
    const float lng = fast_log2(ng);
    for (int k = 0; k < 14; ++k) { ih[k] = 1.0f / h[k]; lh[k] = -fast_log2(ih[k]); slh += wg[k] * lh[k]; }
    LXA_ALIGN(32) float ge[64], lar[64], ex[64];
    for (int b = s0 & ~7; b < s1; b += 8) {
        v8 g8 = v8_zero(), a8 = g8, x8 = g8;
        const v8 lam = v8_load(H->lam + b);
        for (int k = 0; k < 14; ++k) {
            const v8 lt = v8_load(H->lt[k] + b), g = v8_set1(wg[k]), m = v8_add(v8_sub(lam, lt), v8_set1(lh[k] - lng));
            g8 = v8_add(g8, v8_mul(g, lt)); a8 = v8_add(a8, v8_mul(v8_set1(wg[k] * ih[k]), v8_load(w->tenv[c][k] + b)));
            x8 = v8_add(x8, v8_mul(g, v8_max(m, v8_zero())));
        }
        v8_store(ge + b, g8); v8_store(lar + b, v8_log2(a8)); v8_store(ex + b, x8);
    }
    X->ng = ng;
    for (int b = s0; b < s1; ++b) {
        const float lf = ge[b] - slh - lar[b] + 0.2344653f, v = lf < 0 ? lf : 0, L = (float)C->blen[b];      /* 0.234 = -log2(0.85) */
        X->ln[b] = v;
        X->thr[b] = C->thr[b] * (e->bt[0].fc[b] > 1500 ? fast_exp2(v - C->ltf[b]) : 1.0f) / ng;
        X->gain[b] = H->bits[b] - line_bits(X->y + C->boff[b], C->blen[b], 0.5f * L / X->thr[b], &X->en[b]) + 0.5f * L * (H->ex0[b] - ex[b]);
    }
}

/* Choose the first band by benefit; B: the other channel with the same filter and range */
static float tns_pick(const ectx* e, tns_cand* A, tns_cand* B, int s0) {
    const float cost = (float)(16 + (4 - A->t.cmp) * A->t.order) * (B ? 2.0f : 1.0f);
    float a = 0, best = -1e9f;
    for (int b = e->tns1 - 1; b >= s0; --b) {
        a += A->gain[b] + (B ? B->gain[b] : 0);
        if (e->tns1 - b >= 4 && a > best) { best = a; A->sb = b; }
    }
    if (B) B->sb = A->sb;
    return best - cost;
}

static void tns_use(const ectx* e, chframe* C, tns_cand* X) {
    const int s1 = e->tns1, start = e->sfb.lon[X->sb], n = e->sfb.lon[s1] - start;
    const float* x = C->coef + start;
    for (int i = 0; i < X->t.order; ++i) {           /* the filter starts with an empty memory */
        float v = x[i];
        for (int j = 0; j < i; ++j) v += X->lpc[j] * x[i - 1 - j];
        X->y[start + i] = v;
    }
    memcpy(C->coef + start, X->y + start, sizeof(float) * (size_t)n);
    C->tns_on = 1; C->tns = X->t; C->tns.len = e->sfb.nlong - X->sb;
    memset(C->intns, 0, sizeof C->intns);
    for (int b = X->sb; b < s1; ++b) {
        C->e[b] = X->en[b]; C->ltf[b] = X->ln[b]; C->tfl[b] = fast_exp2(X->ln[b]); C->intns[b] = 1; C->thr[b] = C->thr0[b] = X->thr[b];
        C->e0[b] /= X->ng;                           /* only for substituted noise, which the decoder filters too */
    }
    C->e[X->sb] = sum_sq(C->coef + C->boff[X->sb], C->blen[X->sb]);
}

static void tns(const ectx* e, wctx* w, int seq, frame* f) {
    tns_ch* H = w->tch;
    const int nch = e->nch, s1 = e->tns1;
    float best = 0;
    tns_cand* use[2] = {0};
    if (s1 - e->tns0 < 4) return;
    for (int c = 0; c < nch; ++c) tns_prepare(e, w, &f->ch[c], c, seq, &H[c]);
    for (int g = 0; g < 3; ++g) {
        const int s0 = g ? e->tnsm[g - 1] : e->tns0, n = e->sfb.lon[s1] - e->sfb.lon[s0];
        tns_cand *Y = w->tcand[g], *q[2] = {0};      /* 0, 1 per channel; 2, 3 shared */
        if (s1 - s0 < 4 || (g && s0 == e->tns0)) continue;
        float a = 0;
        if (nch == 2) {
            double sum[TORD + 1];
            for (int l = 0; l <= TORD; ++l) sum[l] = H[0].ac[g][l] + H[1].ac[g][l];
            if (tns_design(sum, n, &Y[2].t)) {
                Y[3].t = Y[2].t;
                for (int c = 0; c < 2; ++c) tns_eval(e, w, &f->ch[c], &H[c], c, seq, s0, &Y[2 + c]);
                const float v = tns_pick(e, &Y[2], &Y[3], s0);
                if (v > best) { best = v; use[0] = &Y[2]; use[1] = &Y[3]; }
            }
        }
        for (int c = 0; c < nch; ++c) {
            if (!tns_design(H[c].ac[g], n, &Y[c].t)) continue;
            tns_eval(e, w, &f->ch[c], &H[c], c, seq, s0, &Y[c]);
            const float v = tns_pick(e, &Y[c], NULL, s0);
            if (v > 0) { a += v; q[c] = &Y[c]; }
        }
        if (a > best) { best = a; use[0] = q[0]; use[1] = q[1]; }
    }
    for (int c = 0; c < nch; ++c) if (use[c]) tns_use(e, &f->ch[c], use[c]);
}
