/* SPDX-License-Identifier: MIT */
/* Quantisation and coding of one channel.
 *
 * For each band several scalefactors are tried. After quantising, single values are rounded the other way until the
 * band energy is met as closely as possible, where that costs the least extra noise. One Viterbi search over
 * (scalefactor, codebook) then picks the path with the lowest total of value bits, section headers, scalefactor
 * differences and weighted distortion. */
static float pow43f[MAXQ + 2];
static float gain_rec[256];     /* 2^(0.25 (sf - 100)): step size */
static float gain_inv[256];
static float gain_q[256];       /* 2^(-0.1875 (sf - 100)): on |x|^0.75 */

/* One step down [0] or up [1] from a magnitude: change of the energy; key of quant_small = y * inv + no */
static float step_inv[2][MAXQ + 1], step_no[2][MAXQ + 1], step_dr[2][MAXQ + 1];
static LXA_ALIGN(32) float one_lane[8][8];        /* lane mask: lane k */
static LXA_ALIGN(32) float cb_from[12][NC];       /* lane mask: codebook below cb or above 11 */

#define ROUND 0.4054f
#define INF 1e30f

static void quant_init(void) {
    for (int i = 0; i <= MAXQ + 1; ++i) pow43f[i] = (float)pow((double)i, 4.0 / 3.0);
    for (int s = 0; s < 256; ++s) {
        const double g = pow(2.0, 0.25 * (s - 100));
        gain_rec[s] = (float)g; gain_inv[s] = (float)(1.0 / g); gain_q[s] = (float)pow(2.0, -0.1875 * (s - 100));
    }
    for (int q = 0; q <= MAXQ; ++q) {
        const float r = pow43f[q], u = pow43f[q + 1], d = q ? pow43f[q - 1] : 0;
        step_inv[1][q] = -1.0f / (r + u); step_inv[0][q] = q ? 1.0f / (r + d) : 0;
        step_no[1][q] = q < MAXQ ? 0 : 1e9f; step_no[0][q] = q ? 0 : 1e9f;
        step_dr[1][q] = u * u - r * r; step_dr[0][q] = d * d - r * r;
    }
    for (int m = 0; m < 8; ++m) {
        float t[8] = {0};
        t[m] = 1;
        v8_store(one_lane[m], v8_eq(v8_load(t), v8_set1(1.0f)));
    }
    for (int m = 0; m < 12; ++m) {
        for (int cb = 0; cb < NC; cb += 8) {
            float t[8];
            for (int k = 0; k < 8; ++k) t[k] = cb + k < m || cb + k > 11 ? 1.0f : 0.0f;
            v8_store(cb_from[m] + cb, v8_eq(v8_load(t), v8_set1(1.0f)));
        }
    }
}

/* Quantise a band (n a multiple of 4) with scalefactor sf, in units of the step: v = magnitude, returns the noise energy,
 * *Rout = energy of the decoded values. v may be NULL. */
INL float quant_band(const float* x, const float* a, int n, int sf, int* v, float* Rout) {
    const float s = gain_q[sf], ig = gain_inv[sf];
    const v8 vs = v8_set1(s), vg = v8_set1(ig), vr = v8_set1(ROUND);
    v8 d8 = v8_zero(), r8 = d8;
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        const i8 q = v8_trunc(v8_fma(v8_load(a + i), vs, vr));
        const v8 r = v8_gather(pow43f, q), d = v8_fms(v8_abs(v8_load(x + i)), vg, r);
        d8 = v8_fma(d, d, d8); r8 = v8_fma(r, r, r8);
        if (v) i8_store(v + i, q);
    }
    v4 d4 = v8_fold(d8), r4 = v8_fold(r8);
    if (i < n) {
        const v4 r = v4_gather_trunc(pow43f, v4_fma(v4_load(a + i), v4_set1(s), v4_set1(ROUND)), v ? v + i : NULL);
        const v4 d = v4_fms(v4_abs(v4_load(x + i)), v4_set1(ig), r);
        d4 = v4_fma(d, d, d4); r4 = v4_fma(r, r, r4);
    }
    if (Rout) *Rout = v4_sum01(r4);
    return v4_sum01(d4);
}

static float band_noise(const chframe* c, int b, int sf) {
    if (c->amax[b] * gain_q[sf] + ROUND < 16) {          /* the usual case: table in registers */
        const float *x = c->coef + c->boff[b], *a = c->a + c->boff[b];
        const v8 vs = v8_set1(gain_q[sf]), vg = v8_set1(gain_inv[sf]), vr = v8_set1(ROUND);
        v8 s = v8_zero();
        for (int i = 0; i < c->blen[b]; i += 8) {
            const int half = i + 8 > c->blen[b];
            const v8 ax = v8_abs(half ? v8_load4(x + i) : v8_load(x + i)), aa = half ? v8_load4(a + i) : v8_load(a + i);
            const v8 d = v8_fms(ax, vg, v8_lut16(pow43f, v8_trunc(v8_fma(aa, vs, vr))));
            s = v8_fma(d, d, s);
        }
        return v8_sum(s) * gain_rec[sf] * gain_rec[sf];
    }
    return quant_band(c->coef + c->boff[b], c->a + c->boff[b], c->blen[b], sf, NULL, NULL) * gain_rec[sf] * gain_rec[sf];
}

/* Largest scalefactor in sfmin..sfmax with noise <= T: start from the fine-step approximation (noise per line =
 * (4/3)^2 / 12 * g^1.5 * sqrt|x|), bracket in growing steps, then halve */
static int sf_search(const chframe* c, int b, float T) {
    int lo = c->sfmin[b], hi = c->sfmax[b];
    if (lo >= hi) return lo;
    int g = (int)(100.0f + (4.0f / 1.5f) * fast_log2(T / (0.148148f * c->s05[b] + 1e-20f)));
    g = g < lo ? lo : g > hi ? hi : g;
    if (band_noise(c, b, g) <= T) {
        lo = g;
        for (int d = 1; lo < hi; d *= 2) { const int q = lo + d < hi ? lo + d : hi; if (band_noise(c, b, q) <= T) lo = q; else { hi = q - 1; break; } }
    } else {
        hi = g - 1;
        for (int d = 1; ; d *= 2) { if (hi <= lo) return lo; const int q = hi - d + 1 > lo ? hi - d + 1 : lo; if (band_noise(c, b, q) <= T) { lo = q; break; } hi = q - 1; }
    }
    while (lo < hi) { const int m = (lo + hi + 1) / 2; if (band_noise(c, b, m) <= T) lo = m; else hi = m - 1; }
    return lo;
}

INL void sift(float* key, int* id, int m, int a) {   /* heap, smallest key on top */
    const float k = key[a];
    const int i = id[a];
    for (;;) {
        int h = 2 * a + 1;
        if (h >= m) break;
        if (h + 1 < m && key[h + 1] < key[h]) ++h;
        if (key[h] >= k) break;
        key[a] = key[h]; id[a] = id[h]; a = h;
    }
    key[a] = k; id[a] = i;
}

/* Meet the band energy E: move single magnitudes one step up or down where that costs the least noise per energy
 * gained, as long as the energy gets closer. The cost is +-(1 - 2 y / (r0 + r1)), so the order depends on y / (r0 + r1)
 * only. Few values change as a rule: they are fetched in four classes, best first, and taken from a heap. */
static void match_energy(const float* x, int n, float ig, int* v, float* Dio, float* Rio, float E) {
    float R = *Rio, D = *Dio, all[FRAME + 8], key[FRAME + 8];
    int id[FRAME + 8];
    const int up = R < E, dir = up ? 1 : -1;
    if (fabsf(R - E) <= 0.5f) return;                    /* the smallest possible change is 1 */
    const v8 sg = v8_set1(up ? -ig : ig), bad = v8_set1(1e9f);
    const i8 vd = i8_set1(dir), zi = i8_set1(0), mq = i8_set1(MAXQ - 1);
    int i = 0;
    for (; i + 8 <= n; i += 8) {                         /* all[i]: smaller is better, 1e9 = not allowed */
        const i8 q = i8_load(v + i), q1 = i8_max0(i8_add(q, vd));
        const v8 ax = v8_abs(v8_load(x + i)), no = up ? v8_or(v8_eq(ax, v8_zero()), i8_gt(q, mq)) : i8_eq(q, zi);
        const v8 den = v8_add(v8_gather(pow43f, q), v8_gather(pow43f, q1));
        v8_store(all + i, v8_blend(v8_div(v8_mul(ax, sg), den), bad, no));
    }
    for (; i < n; ++i) {
        const int q = v[i];
        if (up ? (q >= MAXQ || x[i] == 0) : q == 0) all[i] = 1e9f;
        else { const float k = fabsf(x[i]) * ig / (pow43f[q] + pow43f[q + dir]); all[i] = up ? -k : k; }
    }
    /* classes: at the rounding threshold the value is near 0.5 */
    const float lim[5] = {-1e30f, up ? -0.45f : 0.55f, up ? -0.38f : 0.65f, up ? -0.25f : 0.8f, 1e8f};
    for (int st = 0; st < 4; ++st) {
        const v8 a = v8_set1(lim[st]), b = v8_set1(lim[st + 1]);
        int m = 0;
        for (i = 0; i + 8 <= n; i += 8) {
            const v8 k = v8_load(all + i);
            unsigned w = (unsigned)v8_mask(v8_and(v8_ge(k, a), v8_lt(k, b)));
            while (w) { const int t = i + lxa_ctz(w); w &= w - 1; key[m] = all[t]; id[m++] = t; }
        }
        for (; i < n; ++i) if (all[i] >= lim[st] && all[i] < lim[st + 1]) { key[m] = all[i]; id[m++] = i; }
        for (int h = m / 2 - 1; h >= 0; --h) sift(key, id, m, h);
        while (m > 0) {
            const int t = id[0], q = v[t];
            const float r0 = pow43f[q], r1 = pow43f[q + dir], nR = R + (r1 * r1 - r0 * r0);
            if (fabsf(nR - E) >= fabsf(R - E)) { *Rio = R; *Dio = D; return; }
            const float y = fabsf(x[t]) * ig;
            D += (y - r1) * (y - r1) - (y - r0) * (y - r0);
            R = nR; v[t] = q + dir;
            --m;
            if (m > 0) { key[0] = key[m]; id[0] = id[m]; sift(key, id, m, 0); }
        }
    }
    *Rio = R; *Dio = D;
}

/* Table look-up for values below 8 (size 0) or 16 (size 1): inside registers; any value (size 2): from memory */
INL v8 look_up(const float* t, i8 q, const int size) { return size == 0 ? v8_lut(t, q) : size == 1 ? v8_lut16(t, q) : v8_gather(t, q); }

/* quant_band and match_energy in one go for bands of up to 64 lines: the best element is found by a minimum. Same result.
 * size: of the magnitudes before matching, see look_up. Fills v up to a multiple of 8. */
INL void quant_small(const float* x, const float* a, int n, int sf, float E, float dmax, int* v, float* Dout, float* Rout, const int size) {
    const v8 vs = v8_set1(gain_q[sf]), vg = v8_set1(gain_inv[sf]), vr = v8_set1(ROUND), zero = v8_zero();
    LXA_ALIGN(32) float key[64], y[64];
    v8 d8 = zero, r8 = zero;
    for (int i = 0; i < n; i += 8) {
        const int half = i + 8 > n;
        const v8 ax = v8_abs(half ? v8_load4(x + i) : v8_load(x + i)), aa = half ? v8_load4(a + i) : v8_load(a + i);
        const i8 q = v8_trunc(v8_fma(aa, vs, vr));
        const v8 r = look_up(pow43f, q, size), yy = v8_mul(ax, vg), d = v8_sub(yy, r);
        d8 = v8_fma(d, d, d8); r8 = v8_fma(r, r, r8);
        v8_store(y + i, yy); i8_store(v + i, q);
    }
    float D = v4_sum01(v8_fold(d8)), R = v4_sum01(v8_fold(r8)), miss = fabsf(R - E);
    *Dout = D; *Rout = R;
    if (miss <= 0.5f || D > dmax) return;                /* the smallest possible change is 1 */
    const int up = R < E, dir = up ? 1 : -1;
    const float *inv = step_inv[up], *no = step_no[up], *dr = step_dr[up], end = up ? 0.0f : 1e8f;
    for (int i = 0; i < n; i += 8) {                     /* smaller is better, from end on not allowed */
        const i8 q = i8_load(v + i);
        const v8 yy = v8_load(y + i);
        v8_store(key + i, v8_fma(yy, look_up(inv, q, size), look_up(no, q, size)));
    }
    for (;;) {
        v8 k = v8_load(key);
        for (int i = 8; i < n; i += 8) k = v8_min(k, v8_load(key + i));
        const float best = v8_hmin(k);
        if (best >= end) break;
        const v8 bb = v8_set1(best);
        uint64_t w = 0;                                  /* no early exit: a wrong guess costs more than the whole search */
        for (int i = 0; i < n; i += 8) w |= (uint64_t)(unsigned)v8_mask(v8_eq(v8_load(key + i), bb)) << i;
        const int t = lxa_ctz64(w), i = t & ~7, q = v[t];
        const float nR = R + dr[q], nm = fabsf(nR - E);
        if (nm >= miss) break;
        const float e0 = y[t] - pow43f[q], e1 = y[t] - pow43f[q + dir];
        D += e1 * e1 - e0 * e0;
        R = nR; miss = nm; v[t] = q + dir;
        v8_store(key + i, v8_blend(v8_load(key + i), v8_set1(1e9f), v8_load(one_lane[t - i])));      /* whole register: a single value would stall the next load */
    }
    *Dout = D; *Rout = R;
}

/* Quantise with energy matching; noise above dmax (in steps) is not worth finishing */
INL void quantise(const chframe* c, int b, int sf, float E, float dmax, int* v, float* D, float* R) {
    const float *x = c->coef + c->boff[b], *a = c->a + c->boff[b];
    const int n = c->blen[b];
    if (n <= 64) {
        const float top = c->amax[b] * gain_q[sf] + ROUND;
        if (top < 8) quant_small(x, a, n, sf, E, dmax, v, D, R, 0);
        else if (top < 16) quant_small(x, a, n, sf, E, dmax, v, D, R, 1);
        else quant_small(x, a, n, sf, E, dmax, v, D, R, 2);
        return;
    }
    *D = quant_band(x, a, n, sf, v, R);
    if (*D <= dmax) match_energy(x, n, gain_inv[sf], v, D, R, E);
}

/* What the offset of the rate control does. At low bitrates it shifts the noise that the hearing model allows. With more bits
 * that alone would waste them: the threshold in quiet leaves the highs to noise while the rest gets far more than it needs.
 * So from about 110 kbit/s on the model counts less and less for bands that it would code more coarsely than with a
 * signal-to-noise ratio of 3 dB (0 dB above 16 kHz), and from about 170 kbit/s on every band has at least that. */
typedef struct { float k, trust; } level;
INL level level_of(double offset_db) {
    const double trust = (offset_db + 13) / 7;
    const level v = {(float)pow(10.0, offset_db / 10.0), (float)(trust < 0 ? 0 : trust > 1 ? 1 : trust)};
    return v;
}
INL float allowed(level v, float thr, float e, float least) {      /* noise of a band, never 0 */
    const float T = thr * v.k, most = least * (e + 1e-9f);
    return T <= most || v.trust == 1 ? T : most * fast_exp2(v.trust * fast_log2(T / most));
}

/* Factor on the target energy: a band that fluctuates in time and can only be coded coarsely (allowed noise T near the
 * band energy) gets quieter instead of filling its gaps with full energy. At most 6 dB. */
INL float calm(const params* p, const chframe* c, int b, float T) {
    if (c->ltf[b] >= 0) return 1.0f;
    float r = T / c->e[b];
    if (r > 1) r = 1;
    const float f = fast_exp2(c->ltf[b] * p->calm * r);
    return f < 0.25f ? 0.25f : f;
}

static int tns_bits(const chframe* c) { return c->tns_on ? 2 + 1 + 6 + 5 + 1 + 1 + (4 - c->tns.cmp) * c->tns.order : 0; }

INL int outward(int o, int mid, int S) {      /* o-th candidate: mid, mid - 1, mid + 1, mid - 2 .. within 0..S-1 */
    const int m = mid < S - 1 - mid ? mid : S - 1 - mid;
    if (o <= 2 * m) return o & 1 ? mid - (o + 1) / 2 : mid + o / 2;
    return mid <= S - 1 - mid ? o : S - 1 - o;
}

/* Staying in a codebook or opening a section: m1 = min(d, smallest d + head). Returns the smallest d. */
INL float section_step(const float* d, float head, int gstart, float* m1) {
    const v8 d0 = v8_load(d), d1 = v8_load(d + 8);
    const float mn = v8_hmin(v8_min(d0, d1));
    const v8 ns = v8_add(v8_set1(mn), v8_set1(head));
    v8_store(m1, gstart ? ns : v8_min(d0, ns)); v8_store(m1 + 8, gstart ? ns : v8_min(d1, ns));
    return mn;
}

static const float no_cost[2 * MAXS];

/* Slow mode: candidates of band b that the mid/side search has already quantised, or NULL */
INL const kept* known(const work* W, int b) {
    const kept* K = W->K[0] ? W->K[W->ms[b]] : NULL;
    return K && K->sf[b] >= 0 ? K : NULL;
}

/* One channel at a given offset. S: candidates per band; first: the finest one, relative to the coarsest scalefactor that
 * keeps the noise allowed; ms: mid/side was chosen by real cost. A copy for every mode would be larger, but not faster. */
static void code_channel(const params* p, const chframe* c, work* W, double offset_db, qres* r, const signed char* force, int final) {
    const int S = p->planning ? 8 : p->slow ? 18 : p->tries, first = S == 18 ? -6 : S == 7 ? -3 : -2, ms = p->ms_search && !p->planning;
    const level k = level_of(offset_db);
    const int nb = c->nb, shortw = c->seq == EIGHT_SHORT;
    int zero[MAXB], pick[MAXB], minsf = 256;
    r->J = 0;
    for (int b = 0; b < nb; ++b) {
        const float T = allowed(k, c->thr[b], c->e[b], c->least[b]);
        const int sil = !(force && force[b] == 1) && c->e[b] < p->silence[shortw] * (float)c->blen[b];
        r->noise[b] = sil ? 0 : (force && force[b] >= 0) ? force[b] : (c->pns[b] > 0 && c->e[b] > 1e-3f && c->e[b] * c->pns[b] <= T);
        zero[b] = sil || r->noise[b] || !(c->e[b] > c->nul[b] * T) || c->e[b] < 1e-6f;
        r->sf[b] = 0;
        if (r->noise[b]) { r->nrg[b] = (int)lrint(2.0 * log2((c->e0[b] > 1e-3f ? c->e0[b] : 1e-3f) * calm(p, c, b, T)) + c->pns_db[b] * 0.6643856); continue; }
        if (zero[b]) continue;
        const kept* K = ms ? known(W, b) : NULL;
        const int lo = K ? K->sf[b] + MS_STATES / 4 : sf_search(c, b, T);
        r->sf[b] = lo;
        if (lo < minsf) minsf = lo;
    }

    int last_b = -1;                                          /* previous band with a scalefactor */
    const float sec = (float)(4 + section_len_bits(1, shortw));
    const v8 inf = v8_set1(INF);
    for (int s = 0; s < S; ++s) for (int cb = 0; cb < NC; ++cb) W->dp[0][s][cb] = INF;
    W->dp[0][0][0] = 0;
    for (int b = 0; b < nb; ++b) {
        const int gstart = b % c->maxsfb == 0, n = c->blen[b], off = c->boff[b];
        float (*dp)[NC] = W->dp[b], (*nd)[NC] = W->dp[b + 1];
        LXA_ALIGN(32) float m1[MAXS][NC];
        for (int s = 0; s < S; ++s) W->mn[b][s] = section_step(dp[s], sec, gstart, m1[s]);
        if (zero[b]) {
            LXA_ALIGN(32) float z[NC];
            memset(r->q + off, 0, sizeof(int) * (size_t)n);
            W->tr[b] = NULL;
            for (int cb = 0; cb < NC; ++cb)
                z[cb] = r->noise[b] ? (cb == NOISE_HCB ? 0.0f : INF)
                      : cb == 0 ? 0.0f : cb < 12 ? 1.0f + (float)zero_bits(cb, n) : INF;
            const v8 z0 = v8_load(z), z1 = v8_load(z + 8);
            for (int s = 0; s < S; ++s) { v8_store(nd[s], v8_add(v8_load(m1[s]), z0)); v8_store(nd[s] + 8, v8_add(v8_load(m1[s] + 8), z1)); }
            continue;
        }
        if (r->sf[b] > minsf + 50) r->sf[b] = minsf + 50;
        const float T = allowed(k, c->thr[b], c->e[b], c->least[b]), wt = p->tr_w * (float)n / T * (ms ? c->wr[b] : 1.0f), iwt = 1 / wt, et = c->e[b] * calm(p, c, b, T);
        const float* tr = W->tr[b] = last_b < 0 ? no_cost + MAXS : scf_cost + 512 + r->sf[b] - r->sf[last_b];
        last_b = b;
        /* From the most likely candidate outwards. One that costs 12 bits more than the best total so far cannot make up
         * for it with sections and scalefactors: a finer one needs at least the bits of its neighbour, and what is too
         * coarse once stays too coarse. */
        const kept* K = ms ? known(W, b) : NULL;
        float limit = INF, least = 0;                         /* least: bits to expect from a finer candidate */
        int top = S;
        for (int o = 0; o < S; ++o) {
            const int s = outward(o, -first, S), sf = r->sf[b] + first + s, up = s > -first;
            if (sf < c->sfmin[b] || sf > c->sfmax[b] || s >= top) { v8_store(nd[s], inf); v8_store(nd[s] + 8, inf); continue; }
            int* v = W->Q[s] + off;
            uint16_t* bits = W->bits[b][s];
            float base = INF;
            int cmin = 1;
            if (K && sf >= K->sf[b] && sf < K->sf[b] + MS_STATES) {
                const int o1 = sf - K->sf[b];
                base = K->base[b][o1]; cmin = K->cmin[b][o1];
                if (base < INF) {
                    memcpy(bits, K->bits[b][o1], NC * sizeof *bits);
                    for (int i = 0; i < n; i += 8) i8_store(v + i, i8_load(K->Q[o1] + off + i));
                }
            } else {
                const float ig2 = gain_inv[sf] * gain_inv[sf], E = et * ig2, dmax = (limit - (up ? 0 : least)) * iwt * ig2;
                float R, D;
                quantise(c, b, sf, E, dmax, v, &D, &R);
                if (D <= dmax) {
                    const float pen = R > 0 ? 3.0103f * fast_log2(R / E) : 60.0f;   /* energy error in dB */
                    base = wt * gain_rec[sf] * gain_rec[sf] * D + p->xpen * pen * pen;
                    cmin = band_bits(v, c->coef + off, n, bits);
                }
            }
            if (base >= INF) { v8_store(nd[s], inf); v8_store(nd[s] + 8, inf); if (up) top = s; continue; }
            W->base[b][s] = base;
            const v8 n0 = v8_blend(v8_from_u16(bits), inf, v8_load(cb_from[cmin])), n1 = v8_blend(v8_from_u16(bits + 8), inf, v8_load(cb_from[cmin] + 8));
            const float bmin = v8_hmin(v8_min(n0, n1));
            if (base + bmin + 12.0f < limit) limit = base + bmin + 12.0f;
            if (!up) least = bmin;
            v8 t = v8_set1(tr[s]), b0 = v8_add(v8_load(m1[0]), t), b1 = v8_add(v8_load(m1[0] + 8), t);
            for (int q = 1; q < S; ++q) { t = v8_set1(tr[s - q]); b0 = v8_min(b0, v8_add(v8_load(m1[q]), t)); b1 = v8_min(b1, v8_add(v8_load(m1[q] + 8), t)); }
            const v8 vb = v8_set1(base);
            v8_store(nd[s], v8_add(b0, v8_add(vb, n0))); v8_store(nd[s] + 8, v8_add(b1, v8_add(vb, n1)));
        }
    }
    /* Trace back without stored pointers: find the predecessor of the chosen state again */
    int bs = 0, bc = 0;
    float bj = 2e30f;
    for (int s = 0; s < S; ++s) for (int cb = 0; cb < 14; ++cb) if (W->dp[nb][s][cb] < bj) { bj = W->dp[nb][s][cb]; bs = s; bc = cb; }
    for (int b = nb - 1; b >= 0; --b) {
        const int gstart = b % c->maxsfb == 0;
        r->cb[b] = bc; pick[b] = bs;
        if (!zero[b]) {
            const int off = c->boff[b], n = c->blen[b], *v = W->Q[bs] + off;
            const float* x = c->coef + off;
            r->sf[b] += first + bs;
            if (final) for (int i = 0; i < n; ++i) r->q[off + i] = x[i] < 0 ? -v[i] : v[i];
            const float* tr = W->tr[b];
            float m = 2e30f;
            int bq = 0;
            for (int q = 0; q < S; ++q) {
                const float stay = W->dp[b][q][bc], nw = W->mn[b][q] + sec, J = (!gstart && stay < nw ? stay : nw) + tr[bs - q];
                if (J < m) { m = J; bq = q; }
            }
            bs = bq;
        }
        if (gstart || W->dp[b][bs][bc] > W->mn[b][bs] + sec) { int q = 0; while (W->dp[b][bs][q] != W->mn[b][bs]) ++q; bc = q; }
    }

    /* sections from the runs of codebooks, real bit count */
    int bits = 8 + 3 + tns_bits(c);                           /* global_gain; pulse, tns, gain control */
    for (int g = 0; g < c->ngroups; ++g) {
        const int base = g * c->maxsfb;
        r->nsec[g] = 0;
        for (int b = 0; b < c->maxsfb; ) {
            int e = b + 1;
            while (e < c->maxsfb && r->cb[base + e] == r->cb[base + b]) ++e;
            section* x = &r->sec[g][r->nsec[g]++];
            x->cb = r->cb[base + b]; x->start = b; x->len = e - b;
            bits += 4 + section_len_bits(e - b, shortw);
            b = e;
        }
    }
    r->global_gain = 100;
    for (int b = nb - 1; b >= 0; --b) {
        const int cb = r->cb[b];
        if (!zero[b]) { r->global_gain = r->sf[b]; r->J += W->base[b][pick[b]]; }
        else if (ms) r->J += p->tr_w * (float)c->blen[b] * c->wr[b] * c->e[b] / allowed(k, c->thr[b], c->e[b], c->least[b]);
        if (cb && cb != NOISE_HCB) bits += zero[b] ? zero_bits(cb, c->blen[b]) : W->bits[b][pick[b]][cb];
    }
    /* Scalefactors: every band with a codebook has one; empty ones repeat the previous. Noise bands carry their energy
     * instead: 9 raw bits first, then differences. */
    int last = r->global_gain, nlast = r->global_gain - 90, first_noise = 1;
    for (int b = 0; b < nb; ++b) {
        if (!r->cb[b]) continue;
        if (r->cb[b] == NOISE_HCB) {
            const int lim = first_noise ? 255 : 60;
            int v = r->nrg[b];
            v = v < nlast - lim ? nlast - lim : v > nlast + lim ? nlast + lim : v;
            bits += first_noise ? 9 : scf_bits(v - nlast);
            first_noise = 0;
            r->nrg[b] = v; nlast = v;
            continue;
        }
        if (zero[b]) r->sf[b] = last;
        bits += scf_bits(r->sf[b] - last);
        last = r->sf[b];
    }
    r->bits = bits;
}
