/* SPDX-License-Identifier: MIT */
/* FEAR - where in the spectrum is accuracy worth its bits? (From the LX-VOXEL codec.)
 *
 * Works on the long MDCT spectrum of both channels, two lines per cell. Six measures per cell, each between 0 and 1:
 * structure in the time-frequency plane, harmonic relations, periodicity on the log-frequency axis, standing out from
 * the masking neighbourhood, persistence over time, and stereo coherence. Each is related to its mean over the block,
 * the weighted sum is averaged per ERB band and made zero-mean: a "pressure" per band. The allowed noise is multiplied
 * by exp(-gain * pressure). There are no signal-dependent branches, and the state is just the two previous blocks. */
enum { F_GEOM, F_HARM, F_PERIODIC, F_MASK, F_TEMP, F_STEREO };
#define FEAR_EPS 1.0e-20f

static float fear_inv_count[FEAR_BANDS];
static int fear_idx[2][5][FEAR_PAD];              /* harmonic, periodic: partner cell at ratio q */
static float fear_valid[2][5][FEAR_PAD], fear_count[2][FEAR_PAD];

static void fear_init(void) {
    static const float ratio[2][5] = {{1.0f / 3.0f, 0.5f, 2.0f, 3.0f, 4.0f},
                                      {1.0594630943592953f, 1.122462048309373f, 1.189207115002721f, 1.2599210498948732f, 1.5f}};
    for (int b = 0; b < FEAR_BANDS; ++b) {
        fear_inv_count[b] = 1.0f / (float)(lxa_fear_edges[b + 1] - lxa_fear_edges[b]);
    }
    for (int f = 0; f < 2; ++f)
        for (int i = 0; i < FEAR_PAD; ++i) {
            fear_count[f][i] = 0;
            for (int q = 0; q < 5; ++q) {
                const float x = ((float)i + 0.5f) * ratio[f][q] - 0.5f;
                const int j = (int)lrintf(x);
                fear_idx[f][q][i] = j < 0 ? 0 : j > FEAR_CELLS - 1 ? FEAR_CELLS - 1 : j;
                fear_valid[f][q][i] = j >= 0 && j < FEAR_CELLS ? 1.0f : 0.0f;
                fear_count[f][i] += fear_valid[f][q][i];
            }
        }
}

/* Cell energies and amplitudes. Returns the number of cells. */
static int fear_grid(const float* l, const float* r, int bins, fear_state* s) {
    const int n = (bins + 1) >> 1;
    const v8 eps = v8_set1(FEAR_EPS), half = v8_set1(0.5f);
    for (int g = 0; g < n; g += 8) {
        const v8 x0 = v8_even(l + 2 * g), x1 = v8_even(l + 2 * g + 1), y0 = v8_even(r + 2 * g), y1 = v8_even(r + 2 * g + 1);
        const v8 el = v8_add(v8_mul(x0, x0), v8_mul(x1, x1)), er = v8_add(v8_mul(y0, y0), v8_mul(y1, y1)), ec = v8_add(v8_mul(x0, y0), v8_mul(x1, y1));
        v8_store(s->l2 + g, el); v8_store(s->r2 + g, er); v8_store(s->lr + g, ec);
        v8_store(s->a + g, v8_sqrt(v8_add(v8_mul(half, v8_add(el, er)), eps)));
    }
    if (bins & 1) {
        const float x = l[bins - 1], y = r[bins - 1];
        s->l2[n - 1] = x * x; s->r2[n - 1] = y * y; s->lr[n - 1] = x * y;
        s->a[n - 1] = sqrtf(0.5f * (x * x + y * y) + FEAR_EPS);
    }
    return n;
}

INL v8 f_smooth(const float* p, v8 two) {          /* 1/4, 1/2, 1/4 */
    return v8_mul(v8_set1(0.25f), v8_add(v8_add(v8_load(p - 1), v8_load(p + 1)), v8_mul(two, v8_load(p))));
}
INL v8 f_coherence(v8 ff, v8 tt, v8 ft, v8 eps) {  /* of the structure tensor */
    const v8 d = v8_sub(ff, tt);
    return v8_div(v8_sqrt(v8_add(v8_mul(d, d), v8_mul(v8_set1(4.0f), v8_mul(ft, ft)))), v8_add(v8_add(ff, tt), eps));
}

static void fear_features(fear_state* s, int n) {
    const float *a = s->a, *prev = s->prev;
    const v8 eps = v8_set1(FEAR_EPS), one = v8_set1(1.0f), two = v8_set1(2.0f), half = v8_set1(0.5f);
    const v8 c1 = v8_set1(1.0f / 16.0f), c4 = v8_set1(4.0f / 16.0f), c6 = v8_set1(6.0f / 16.0f);
    s->gt[0] = a[0] - prev[0];
    for (int i = 1; i < n - 1; i += 8) {
        const v8 gf = v8_sub(v8_load(a + i + 1), v8_load(a + i - 1)), gt = v8_sub(v8_load(a + i), v8_load(prev + i));
        v8_store(s->gt + i, gt); v8_store(s->jff + i, v8_mul(gf, gf)); v8_store(s->jtt + i, v8_mul(gt, gt)); v8_store(s->jft + i, v8_mul(gf, gt));
    }
    s->prefix[0] = 0.0f;
    for (int i = 0; i < n; ++i) s->prefix[i + 1] = s->prefix[i] + a[i];

    for (int i = 2; i < n - 2; i += 8) {
        const v8 am2 = v8_load(a + i - 2), am1 = v8_load(a + i - 1), ac = v8_load(a + i), ap1 = v8_load(a + i + 1), ap2 = v8_load(a + i + 2);
        const v8 sm3 = v8_mul(v8_set1(0.25f), v8_add(v8_add(am1, ap1), v8_mul(two, ac)));
        const v8 sm5 = v8_add(v8_add(v8_mul(c1, v8_add(am2, ap2)), v8_mul(c4, v8_add(am1, ap1))), v8_mul(c6, ac)), sme = v8_add(sm5, eps);
        const v8 dog = v8_div(v8_abs(v8_sub(sm3, sm5)), sme);
        const v8 curv = v8_div(v8_abs(v8_add(v8_sub(am1, v8_mul(two, ac)), ap1)), v8_add(v8_add(am1, ap1), v8_add(v8_mul(two, ac), eps)));
        const v8 coh = f_coherence(f_smooth(s->jff + i, two), f_smooth(s->jtt + i, two), f_smooth(s->jft + i, two), eps);
        const v8 gw = v8_sub(ap2, am2), tw = v8_load(s->gt + i);
        const v8 wcoh = f_coherence(v8_mul(gw, gw), v8_mul(tw, tw), v8_mul(gw, tw), eps);
        const v8 q2 = v8_add(v8_add(v8_mul(c1, v8_add(v8_mul(am2, am2), v8_mul(ap2, ap2))), v8_mul(c4, v8_add(v8_mul(am1, am1), v8_mul(ap1, ap1)))), v8_mul(c6, v8_mul(ac, ac)));
        const v8 cv = v8_div(v8_sqrt(v8_max(v8_sub(q2, v8_mul(sm5, sm5)), v8_zero())), sme);
        const v8 ridge = v8_div(v8_mul(two, ac), v8_add(v8_add(ac, sm5), eps));
        v8_store(s->fam[F_GEOM] + i, v8_mul(v8_set1(1.0f / 6.0f), v8_add(v8_add(coh, wcoh), v8_add(v8_add(dog, curv), v8_add(cv, ridge)))));

        const v8 pv = v8_load(prev + i), p2 = v8_load(s->prev2 + i);
        const v8 persist = v8_div(v8_mul(two, v8_mul(ac, pv)), v8_add(v8_add(v8_mul(ac, ac), v8_mul(pv, pv)), eps));
        const v8 pred = v8_sub(v8_mul(two, pv), p2);
        const v8 predictable = v8_sub(one, v8_min(one, v8_div(v8_abs(v8_sub(ac, pred)), v8_add(v8_add(ac, v8_abs(pred)), eps))));
        v8_store(s->fam[F_TEMP] + i, v8_mul(half, v8_add(persist, predictable)));

        const v8 el = v8_load(s->l2 + i), er = v8_load(s->r2 + i), ec = v8_load(s->lr + i), g = v8_sqrt(v8_mul(el, er));
        v8_store(s->fam[F_STEREO] + i, v8_mul(half, v8_add(v8_div(v8_abs(ec), v8_add(g, eps)), v8_div(v8_mul(two, g), v8_add(v8_add(el, er), eps)))));
    }
    if (n > 4) {
        static const int f3[3] = {F_GEOM, F_TEMP, F_STEREO};
        for (int f = 0; f < 3; ++f) { float* p = s->fam[f3[f]]; p[0] = p[1] = p[2]; p[n - 1] = p[n - 2] = p[n - 3]; }
    }

    for (int g = 0; g < n; g += 8) {
        const v8 ag = v8_load(a + g), ag2 = v8_mul(ag, ag);
        for (int f = 0; f < 2; ++f) {
            v8 sum = v8_zero();
            for (int q = 0; q < 5; ++q) {
                const v8 h = v8_gather(a, i8_load(fear_idx[f][q] + g));
                sum = v8_add(sum, v8_mul(v8_load(fear_valid[f][q] + g), v8_div(v8_mul(two, v8_mul(ag, h)), v8_add(v8_add(ag2, v8_mul(h, h)), eps))));
            }
            v8_store(s->fam[F_HARM + f] + g, v8_div(sum, v8_add(v8_load(fear_count[f] + g), eps)));
        }
    }

    /* masking neighbourhood: 8 cells (375 Hz) on each side */
    enum { R = 8 };
    const v8 eighth = v8_set1(0.125f);
    for (int g = R; g < n - R; g += 8) {
        const v8 ml = v8_mul(v8_sub(v8_load(s->prefix + g), v8_load(s->prefix + g - 8)), eighth);
        const v8 mr = v8_mul(v8_sub(v8_load(s->prefix + g + 9), v8_load(s->prefix + g + 1)), eighth);
        const v8 c = v8_sqrt(v8_mul(v8_add(ml, eps), v8_add(mr, eps))), ag = v8_load(a + g);
        const v8 aud = v8_div(v8_mul(two, ag), v8_add(v8_add(ag, c), eps)), asym = v8_div(v8_abs(v8_sub(ml, mr)), v8_add(v8_add(ml, mr), eps));
        v8_store(s->fam[F_MASK] + g, v8_mul(half, v8_add(aud, asym)));
    }
    for (int g = 0; g < n; ++g) {
        if (g == R && n - R > R) g = n - R;        /* only the ends need shorter windows */
        const int l0 = g > R ? g - R : 0, r1 = g + 1 + R < n ? g + 1 + R : n;
        const float ml = (s->prefix[g] - s->prefix[l0]) / (float)(g - l0 > 1 ? g - l0 : 1), mr = (s->prefix[r1] - s->prefix[g + 1]) / (float)(r1 - g - 1 > 1 ? r1 - g - 1 : 1);
        const float c = sqrtf((ml + FEAR_EPS) * (mr + FEAR_EPS));
        s->fam[F_MASK][g] = 0.5f * (2 * a[g] / (a[g] + c + FEAR_EPS) + fabsf(ml - mr) / (ml + mr + FEAR_EPS));
    }
}

static void fear_reset(fear_state* s) { memset(s, 0, sizeof *s); }

INL void fear_shift(fear_state* s) { memcpy(s->prev2, s->prev, sizeof s->prev); memcpy(s->prev, s->a, sizeof s->prev); }

/* Remember a block without judging it: after reset and two pushes the state is the same as after the whole file. */
static void fear_push(fear_state* s, const float* l, const float* r, int bins) { fear_grid(l, r, bins, s); fear_shift(s); }

static void fear_pressure(fear_state* s, const float* l, const float* r, int bins, float out[FEAR_BANDS]) {
    static const float weight[6] = {0.5f, 1.0f, 1.5f, 1.5f, 1.0f, 0.1f};
    const int n = fear_grid(l, r, bins, s);
    fear_features(s, n);
    fear_shift(s);
    v8 fused[FEAR_PAD / 8];
    for (int g = 0; g < n; g += 8) fused[g / 8] = v8_zero();
    for (int f = 0; f < 6; ++f) {
        const float* p = s->fam[f];
        v8 sum = v8_zero();
        int i = 0;
        for (; i + 8 <= n; i += 8) sum = v8_add(sum, v8_load(p + i));
        float mean = v8_sum(sum);
        for (; i < n; ++i) mean += p[i];
        mean = mean * (1.0f / (float)(n > 1 ? n : 1)) + FEAR_EPS;
        const v8 m = v8_set1(mean), eps = v8_set1(FEAR_EPS), one = v8_set1(1.0f), two = v8_set1(2.0f), w = v8_set1(weight[f]);
        for (int g = 0; g < n; g += 8) {
            const v8 x = v8_load(p + g), z = v8_sub(v8_div(v8_mul(two, x), v8_add(v8_add(x, m), eps)), one);
            fused[g / 8] = v8_fma(w, z, fused[g / 8]);
        }
    }
    LXA_ALIGN(32) float cell[FEAR_PAD];
    float m = 0, md = 0;
    for (int g = 0; g < n; g += 8) v8_store(cell + g, fused[g / 8]);
    for (int b = 0; b < FEAR_BANDS; ++b) {
        float s = 0;
        for (int g = lxa_fear_edges[b]; g < lxa_fear_edges[b + 1] && g < n; ++g) s += cell[g];
        out[b] = 0.08f * s * fear_inv_count[b];
    }
    for (int b = 0; b < FEAR_BANDS; ++b) { const float d = 1.0f / fear_inv_count[b]; m += d * out[b]; md += d; }
    m /= md + FEAR_EPS;
    for (int b = 0; b < FEAR_BANDS; ++b) out[b] -= m;
}
