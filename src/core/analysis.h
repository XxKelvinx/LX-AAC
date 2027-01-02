/* SPDX-License-Identifier: MIT */
/* From samples to a block ready for quantisation, and the block planning of the slow mode. */

/* Spectrum of block t: w->spec (short: [128 * window + k]) and w->fl for FEAR (short: interleaved) */
static void spectrum(const ectx* e, wctx* w, int t, int c, int flat, int seq) {
    e->read(e->src, e->chan[c], (long long)(t - 1) * FRAME, 2048, w->z);
    if (seq == EIGHT_SHORT) {
        v8 vz[256], vX[128];
        load_short(e, w->z + 448, 128, 2.0f, 8, vz);
        mdct_short8(vz, vX);
        for (int k = 0; k < 128; ++k) v8_store(w->fl[c] + 8 * k, vX[k]);
        if (!flat) return;
        for (int k = 0; k < 128; k += 8) {
            v8_transpose(vX + k);
            for (int j = 0; j < 8; ++j) v8_store(w->spec[c] + 128 * j + k, vX[k + j]);
        }
        return;
    }
    w->c = c;
    if (flat) time_flatness(e, w, seq, w->tflat[c]);
    const float* win = e->win[seq];
    for (int i = 0; i < 2048; i += 8) v8_store(w->z + i, v8_mul(v8_load(w->z + i), v8_load(win + i)));
    mdct_long(w->z, w->spec[c]);
    memcpy(w->fl[c], w->spec[c], sizeof(float) * FRAME);
}

/* Reorder the spectrum for the bitstream (groups, bands, windows); band energies */
static void layout(chframe* C, const float* spec, const int16_t* edge, int sh, int w0) {
    int pos = 0, b = 0;
    for (int g = 0; g < C->ngroups; ++g) {
        const int nw = sh ? C->glen[g] : 1;
        for (int s = 0; s < C->maxsfb; ++s, ++b) {
            const int lo = edge[s], len = edge[s + 1] - lo;
            C->boff[b] = pos;
            for (int k = w0; k < w0 + nw; ++k, pos += len) memcpy(C->coef + pos, spec + 128 * k + lo, sizeof(float) * (size_t)len);
            C->blen[b] = pos - C->boff[b];
            C->e[b] = sum_sq(C->coef + C->boff[b], C->blen[b]);
        }
        w0 += nw;
    }
    C->boff[C->nb] = pos;
}

/* |x|^0.75 and the range of scalefactors: no value above 8191, and at least dens * n steps^2 of energy */
static void prepare(const params* p, chframe* C) {
    LXA_ALIGN(32) float top[MAXB + 8] = {0}, steps[MAXB + 8] = {0};
    for (int b = 0; b < C->nb; ++b) {
        const float* x = C->coef + C->boff[b];
        float* a = C->a + C->boff[b];
        const int n = C->blen[b];
        v8 mx = v8_zero(), su = mx;
        int i = 0;
        for (; i + 8 <= n; i += 8) { const v8 m = v8_sqrt(v8_abs(v8_load(x + i))), v = v8_mul(m, v8_sqrt(m)); v8_store(a + i, v); su = v8_add(su, m); mx = v8_max(mx, v); }
        if (i < n) {
            LXA_ALIGN(32) float t[8];
            const v8 m = v8_sqrt(v8_abs(v8_load4(x + i))), v = v8_mul(m, v8_sqrt(m));
            v8_store(t, v); memcpy(a + i, t, 4 * sizeof(float)); su = v8_add(su, m); mx = v8_max(mx, v);
        }
        C->amax[b] = -v8_hmin(v8_neg(mx)); C->s05[b] = v8_sum(su);
        const float m = p->dens * (float)n;
        top[b] = C->amax[b]; steps[b] = C->e[b] / (m > 1 ? m : 1);
    }
    const v8 tiny = v8_set1(1e-30f), zero = v8_zero(), most = v8_set1(255);
    for (int b = 0; b < C->nb; b += 8) {
        int lo[8], hi[8];
        /* a little above the smallest possible, for the rounding of the logarithm */
        const v8 l = v8_fma(v8_log2(v8_add(v8_load(top + b), tiny)), v8_set1(16.0f / 3), v8_set1(101.001f - 16.0f / 3 * 12.999824f));
        const v8 h = v8_fma(v8_log2(v8_add(v8_load(steps + b), tiny)), v8_set1(2), v8_set1(100));
        const v8 l1 = v8_min(v8_max(l, zero), most);
        i8_store(lo, v8_trunc(l1)); i8_store(hi, v8_trunc(v8_min(v8_max(h, l1), most)));
        for (int k = 0; k < 8 && b + k < C->nb; ++k) { C->sfmin[b + k] = (short)lo[k]; C->sfmax[b + k] = (short)hi[k]; }
    }
}

/* After the psychoacoustics: mid/side, where noise substitution is allowed, quantisation helpers */
static void finish(const ectx* e, const wctx* w, frame* f) {
    const params* p = &e->p;
    const int nch = e->nch, two = p->ms_search && nch == 2;
    f->ms_present = 0; f->ms_off = 1e9;
    if (nch == 2) {
        /* mid/side where it lowers the perceptual entropy, the sum of log2(1 + energy / threshold) */
        chframe *L = &f->ch[0], *R = &f->ch[1];
        for (int b = 0; b < L->nb; ++b) {
            float *l = L->coef + L->boff[b], *r = R->coef + L->boff[b];
            const int len = L->blen[b], o = L->boff[b];
            const v8 half = v8_set1(0.5f);
            v8 lr8 = v8_zero(), em8 = lr8, es8 = lr8;
            int i = 0;
            for (; i < len; i += 8) {
                const int part = i + 8 > len;
                const v8 x = part ? v8_load4(l + i) : v8_load(l + i), y = part ? v8_load4(r + i) : v8_load(r + i);
                const v8 m = v8_mul(half, v8_add(x, y)), s = v8_mul(half, v8_sub(x, y));
                lr8 = v8_fma(x, y, lr8); em8 = v8_fma(m, m, em8); es8 = v8_fma(s, s, es8);
            }
            const float em = v8_sum(em8), es = v8_sum(es8), tl = L->thr[b], tr = R->thr[b], tm = p->ms_thr * (tl < tr ? tl : tr);
            const float el = L->e[b], er = R->e[b], lt = L->ltf[b] < R->ltf[b] ? L->ltf[b] : R->ltf[b];
            const float tiny = es < 0.03f * em ? 0.5f : 0.0f;          /* hardly any side: no bits for it unless it is audible */
            const float fine = 4.37f;                                  /* at usual bitrates the noise ends up about 6 dB lower */
            f->ms[b] = (1.0 + em * fine / tm) * (1.0 + es * fine / tm) < (1.0 + el * fine / tl) * (1.0 + er * fine / tr);
            if (L->seq == ONLY_LONG && !w->plan && w->noise.like[b] > 0.5f) f->ms[b] = 0;      /* may become noise */
            f->ms0[b] = f->ms[b];
            if (two) {                          /* keep both representations */
                chframe *A = &f->alt[0], *B = &f->alt[1], *M = f->ms[b] ? L : A, *S = f->ms[b] ? R : B, *P = f->ms[b] ? A : L, *Q = f->ms[b] ? B : R;
                if (f->ms[b]) {
                    memcpy(A->coef + o, l, sizeof(float) * (size_t)len); memcpy(B->coef + o, r, sizeof(float) * (size_t)len);
                    A->e[b] = el; B->e[b] = er; A->thr[b] = tl; B->thr[b] = tr; A->ltf[b] = L->ltf[b]; B->ltf[b] = R->ltf[b];
                } else {
                    for (i = 0; i < len; ++i) { A->coef[o + i] = 0.5f * (l[i] + r[i]); B->coef[o + i] = 0.5f * (l[i] - r[i]); }
                    A->e[b] = em; B->e[b] = es; A->thr[b] = B->thr[b] = tm; A->ltf[b] = B->ltf[b] = lt;
                }
                /* M/S with unequal levels lets noise drift to the quiet side: some extra bits against it */
                const float ild = fabsf(el - er) / (el + er + 1e-9f);
                P->wr[b] = Q->wr[b] = 1; M->wr[b] = S->wr[b] = tm / tl + tm / tr;
                P->add[b] = Q->add[b] = S->add[b] = 0; M->add[b] = 2.0f * (float)len * ild * ild;
                P->nul[b] = Q->nul[b] = M->nul[b] = 0;
                S->nul[b] = tiny;
            }
            if (!f->ms[b]) continue;
            f->ms_present = 1;
            for (i = 0; i < len; ++i) { const float x = l[i], y = r[i]; l[i] = 0.5f * (x + y); r[i] = 0.5f * (x - y); }
            L->ltf[b] = R->ltf[b] = lt; L->e[b] = em; R->e[b] = es; L->thr[b] = R->thr[b] = tm; R->nul[b] = tiny;
        }
    }
    if (two)
        for (int c = 0; c < 2; ++c) {
            chframe *C = &f->ch[c], *A = &f->alt[c];
            A->seq = C->seq; A->ngroups = C->ngroups; memcpy(A->glen, C->glen, sizeof C->glen); A->maxsfb = C->maxsfb; A->nb = C->nb;
            memcpy(A->boff, C->boff, sizeof C->boff); memcpy(A->blen, C->blen, sizeof C->blen); memcpy(A->ton, C->ton, sizeof C->ton);
            memcpy(A->e0, C->e0, sizeof C->e0); memcpy(A->thr0, C->thr0, sizeof C->thr0); A->tns_on = C->tns_on; A->tns = C->tns;
            memcpy(A->least, C->least, sizeof C->least); memcpy(A->tfl, C->tfl, sizeof C->tfl); memcpy(A->intns, C->intns, sizeof C->intns);
        }
    for (int cc = 0; cc < (two ? 4 : nch); ++cc) {
        const int c = cc & 1, flip = cc >> 1;
        chframe* C = flip ? &f->alt[c] : &f->ch[c];
        for (int b = 0; b < C->nb; ++b) noise_choice(e, w, f, C, c, b, nch == 2 && f->ms[b] != flip);
        prepare(p, C);
    }
}

/* Short blocks, a chosen lowpass ends inside the last band: the lines above it become zero, the allowed noise shrinks with them */
static void cut_band(chframe* C, int b, int nw, int keep) {
    const int len = C->blen[b] / nw;
    for (int k = 0; k < nw; ++k) memset(C->coef + C->boff[b] + k * len + keep, 0, sizeof(float) * (size_t)(len - keep));
    C->e[b] = sum_sq(C->coef + C->boff[b], C->blen[b]);
    C->thr[b] *= (float)keep / (float)len;
}

/* From the spectra (w->spec) to the finished block */
static void build_frame(const ectx* e, wctx* w, int seq, int ng, const int* glen, const float* press, frame* f) {
    const params* p = &e->p;
    const int sh = seq == EIGHT_SHORT;
    const bandtab* bt = &e->bt[sh];
    float lfac[64];                             /* log2 of the factor per band on the allowed noise: FEAR, tilt, short blocks */
    const float lshort = sh ? fast_log2(p->short_thr) : 0;
    for (int b = 0; b < bt->nb; ++b) {
        float q = 0;
        for (int k = 0; k < bt->nerb[b]; ++k) q += bt->werb[b][k] * press[bt->erb0[b] + k];
        lfac[b] = -4.0f * 1.4426950409f * q + bt->tilt[b] + lshort;
    }
    for (int c = 0; c < e->nch; ++c) {
        chframe* C = &f->ch[c];
        C->seq = seq; C->tns_on = 0; C->tns.order = 0;
        C->ngroups = ng; memcpy(C->glen, glen, sizeof C->glen);
        C->maxsfb = bt->nb; C->nb = ng * bt->nb;
        layout(C, w->spec[c], sh ? e->sfb.sh : e->sfb.lon, sh, w->w0);
        for (int s = 0; s < C->nb; ++s) C->ltf[s] = C->nul[s] = 0;
        float guard[64] = {0};
        if (!sh) tone_guard(C, bt, guard);
        for (int g = 0, w0 = w->w0; g < ng; w0 += glen[g++]) {
            float lg[64] = {0}, fl[64] = {0};
            if (sh && p->slow) group_flatness(e, w->spec[c], w0, glen[g], fl);
            for (int s = 0; s < bt->nb; ++s) {
                if (!sh) { const float l = fast_log2(w->tflat[c][s]); C->ltf[s] = l < 0 ? l : 0.0f; }
                lg[s] = lfac[s] + guard[s] + (!sh && bt->fc[s] > 1500 ? C->ltf[s] : 0.0f) + 0.5f * fl[s];
            }
            psy_bands(C, g * bt->nb, bt, lg);
            if (sh && !e->lfe) uneven_masking(C, g * bt->nb, bt, glen[g]);
            if (sh && e->cut) cut_band(C, g * bt->nb + bt->nb - 1, glen[g], e->cut);
        }
        for (int b = 0; b < C->nb; ++b) C->least[b] = bt->fc[b % bt->nb] < 16000 ? 0.5f : 1.0f;
        memcpy(C->e0, C->e, sizeof C->e); memcpy(C->thr0, C->thr, sizeof C->thr);
    }
    if (!sh && !w->plan && !e->lfe) tns(e, w, seq, f);
    finish(e, w, f);
}

/* Block t completely (independent of the offset of the rate control) */
static void analyse(const ectx* e, wctx* w, int t, frame* f) {
    const int nch = e->nch, seq = e->seq[t];
    float press[FEAR_BANDS] = {0};
    if (w->fear_t != t && e->p.fear && !e->lfe) {     /* starting here: catch up on the two blocks before */
        fear_reset(&w->fear);
        for (int u = t > 2 ? t - 2 : 0; u < t; ++u) {
            for (int c = 0; c < nch; ++c) spectrum(e, w, u, c, 0, e->seq[u]);
            fear_push(&w->fear, w->fl[0], w->fl[nch - 1], e->coded_bins);
        }
    }
    w->fear_t = t + 1;
    const int judge = seq == ONLY_LONG && t > 0;
    if (judge && !e->lfe && w->noise.t != t) {
        for (int c = 0; c < nch; ++c) spectrum(e, w, t - 1, c, 0, e->seq[t - 1]);
        noise_look(e, w, t - 1, 0);
    }
    for (int c = 0; c < nch; ++c) {
        for (int b = 0; b < 64; ++b) w->tflat[c][b] = 1.0f;
        spectrum(e, w, t, c, 1, seq);
    }
    if (seq != EIGHT_SHORT && !e->lfe) noise_look(e, w, t, judge);
    int ng = 1, glen[8] = {8};                  /* groups: before the attack | from the attack on */
    if (seq == EIGHT_SHORT) {
        const int a = e->attack[t] >= 0 ? e->attack[t] : 0;
        ng = 0;
        if (e->p.slow) {
            glen[ng++] = 1;
            for (int k = 1; k < 8; ++k) if (e->grp[t] >> k & 1) ++glen[ng - 1]; else glen[ng++] = 1;
        } else {
            if (a > 0) glen[ng++] = a;
            glen[ng++] = 8 - a;
        }
    }
    if (e->p.fear && !e->lfe) fear_pressure(&w->fear, w->fl[0], w->fl[nch - 1], e->coded_bins, press);
    build_frame(e, w, seq, ng, glen, press, f);
}

/* ------------------------------------------------------------------ block planning (slow mode) */

static float frame_cost(const ectx* e, wctx* w, frame* f, double off) {     /* bits + weighted distortion */
    float J = f->ms_present ? (float)f->ch[0].nb : 0;
    frame_bits(e, w, f, off, w->r, 1);
    for (int c = 0; c < e->nch; ++c) J += (float)(w->r[c].bits - 11 + w->r[c].J);
    return J;
}

/* Energy per short band in the 14 windows of the temporal flatness (w->vX: squares), with masking */
static void time_cells(const ectx* e, wctx* w, int c) {
    float E[14][16];
    for (int k = 0; k < 14; ++k)
        for (int s = 0; s < e->maxS; ++s) {
            float v = 1e-3f;
            for (int i = e->sfb.sh[s]; i < e->sfb.sh[s + 1]; ++i) v += w->vX[k >> 3][i][k & 7];
            E[k][s] = v;
        }
    for (int s = 0; s < e->maxS; ++s) {
        float m = 0;
        for (int k = 0; k < 14; ++k) {
            m *= 0.3f;
            if (E[k][s] > m) m = E[k][s];
            if (k < 13 && 0.1f * E[k + 1][s] > m) m = 0.1f * E[k + 1][s];
            w->cell[c][k][s] = m;
        }
    }
}

/* Pre-echo penalty, 3 bits per line and doubling: the allowed noise lies evenly over the block (long) or the group (from
 * window k0 on); counted is how much more it lifts the level in quiet windows than on average. o: first band of the group. */
static float pre_cost(const ectx* e, const wctx* w, const frame* f, float k, int seq, int o, int k0, int nk) {
    const bandtab* bt = &e->bt[1];
    const int sh = seq == EIGHT_SHORT;
    float J = 0;
    for (int c = 0; c < e->nch; ++c) {
        const chframe* C = &f->ch[c];
        int b = 0;
        for (int s = 0; s < e->maxS; ++s) {
            if (bt->fc[s] < 1500) continue;
            float T, E;
            if (sh) { T = C->thr0[o + s]; E = C->e0[o + s]; }
            else {
                const int lo = 8 * e->sfb.sh[s], hi = 8 * e->sfb.sh[s + 1];
                T = E = 0;
                while (b > 0 && e->sfb.lon[b] > lo) --b;
                for (; b < C->nb && e->sfb.lon[b] < hi; ++b) {
                    const int a0 = e->sfb.lon[b] > lo ? e->sfb.lon[b] : lo, a1 = e->sfb.lon[b + 1] < hi ? e->sfb.lon[b + 1] : hi;
                    if (a1 <= a0) continue;
                    const float q = (float)(a1 - a0) / (float)C->blen[b];
                    T += q * C->thr0[b]; E += q * C->e0[b];
                }
            }
            float r = T * k / (E + 1e-9f), ar = 0, sw = 0, g = 0;
            if (r > 1) r = 1;
            for (int q = k0; q < k0 + nk; ++q) { const float wg = sh ? 1.0f : e->fw[seq][q]; ar += wg * w->cell[c][q][s]; sw += wg; }
            ar /= sw;
            for (int q = k0; q < k0 + nk; ++q) {
                const float wg = sh ? 1.0f : e->fw[seq][q], m = w->cell[c][q][s];
                if (m < ar) g += wg * fast_log2((1 + r * ar / m) / (1 + r));
            }
            J += g / sw * (float)(8 * (e->sfb.sh[s + 1] - e->sfb.sh[s])) * (sh ? (float)nk / 8.0f : 1.0f);
        }
    }
    return 3.0f * J;
}

static const float no_press[FEAR_BANDS];                       /* planning without FEAR: hardly changes the choice */

/* Best split of the eight short windows of block t into at most two groups (more never pay off) */
static unsigned char plan_groups(const ectx* e, wctx* w, int t, double off) {
    float best = 1e30f;
    int cut = 0;
    w->plan = 1;
    for (int c = 0; c < e->nch; ++c) spectrum(e, w, t, c, 1, EIGHT_SHORT);
    const int a = e->attack[t];
    for (int i = 0; i < 8; ++i) {
        if (i && a > 0 && abs(i - a) > 1) continue;            /* a split pays off only at the attack */
        float J = 0;
        for (int g = i ? 0 : 1; g < 2; ++g) {                  /* 0..i-1 and i..7; 5 bits: first scalefactor of the group */
            const int gl[8] = {g ? 8 - i : i};
            w->w0 = g ? i : 0;
            build_frame(e, w, EIGHT_SHORT, 1, gl, no_press, &w->f);
            J += frame_cost(e, w, &w->f, off) + 5.0f * (float)e->nch;
        }
        if (J < best) { best = J; cut = i; }
    }
    w->w0 = 0; w->plan = 0; w->fear_t = -1;
    return (unsigned char)(0xFE & ~(cut ? 1u << cut : 0u));
}

/* Cost of block t for each window sequence */
static void plan_costs(const ectx* e, wctx* w, int t, double off, float cost[4]) {
    const float k = (float)pow(10.0, off / 10.0);
    const int gl0[8] = {8}, cand = e->attack[t] >= 0, a = cand ? e->attack[t] : 0, gl[8] = {a ? a : 8, 8 - a};
    w->plan = 1;
    for (int c = 0; c < e->nch; ++c) {
        spectrum(e, w, t, c, 1, ONLY_LONG);
        time_cells(e, w, c);
    }
    build_frame(e, w, ONLY_LONG, 1, gl0, no_press, &w->f);
    const float Jl = frame_cost(e, w, &w->f, off);
    /* start and stop: coding costs like long, own pre-echo penalty */
    cost[ONLY_LONG] = Jl + pre_cost(e, w, &w->f, k, ONLY_LONG, 0, 0, 14);
    cost[LONG_START] = Jl + pre_cost(e, w, &w->f, k, LONG_START, 0, 0, 14);
    cost[LONG_STOP] = Jl + pre_cost(e, w, &w->f, k, LONG_STOP, 0, 0, 14);
    cost[EIGHT_SHORT] = 1e6f;
    if (cand || (t > 0 && e->attack[t - 1] >= 0 && t + 1 < e->T && e->attack[t + 1] >= 0)) {
        for (int c = 0; c < e->nch; ++c) {
            for (int b = 0; b < 64; ++b) w->tflat[c][b] = 1.0f;
            spectrum(e, w, t, c, 1, EIGHT_SHORT);
        }
        build_frame(e, w, EIGHT_SHORT, a ? 2 : 1, gl, no_press, &w->f);
        cost[EIGHT_SHORT] = frame_cost(e, w, &w->f, off);
        for (int g = 0, w0 = 0; g < (a ? 2 : 1); w0 += gl[g++])
            cost[EIGHT_SHORT] += pre_cost(e, w, &w->f, k, EIGHT_SHORT, g * e->maxS, w0 + 3, gl[g]);
    }
    w->plan = 0; w->fear_t = -1;
}

/* Interleaved 16-bit samples -> one channel as float */
static void from_s16(const int16_t* in, int ch, int nch, int n, float* out) {
    int i = 0;
    if (nch == 1) for (; i + 8 <= n; i += 8) v8_store(out + i, v8_from_s16(in + i));
#if defined(LXA_ISA_AVX2)
    if (nch == 2) for (; i + 8 <= n; i += 8) {
        const __m256i v = _mm256_loadu_si256((const __m256i*)(in + 2 * i));
        _mm256_storeu_ps(out + i, _mm256_cvtepi32_ps(ch ? _mm256_srai_epi32(v, 16) : _mm256_srai_epi32(_mm256_slli_epi32(v, 16), 16)));
    }
#elif defined(LXA_ISA_SSE2)
    if (nch == 2) for (; i + 4 <= n; i += 4) {
        const __m128i v = _mm_loadu_si128((const __m128i*)(in + 2 * i));
        _mm_storeu_ps(out + i, _mm_cvtepi32_ps(ch ? _mm_srai_epi32(v, 16) : _mm_srai_epi32(_mm_slli_epi32(v, 16), 16)));
    }
#endif
    for (; i < n; ++i) out[i] = in[i * nch + ch];
}
