/* SPDX-License-Identifier: MIT */
/* Slow mode: L/R or M/S per band by real cost. One Viterbi search over both channels: for each state m (L/R or M/S) one
 * path survives and carries the full costs over (scalefactor, codebook) of each channel; its predecessor is chosen for
 * both channels together. */
#define SWP(t, a, b) do { const t q_ = a; a = b; b = q_; } while (0)
static void swap_band(frame* f, int b) {      /* L/R <-> M/S */
    f->ms[b] ^= 1;
    for (int c = 0; c < 2; ++c) {
        chframe *C = &f->ch[c], *A = &f->alt[c];
        for (int i = C->boff[b]; i < C->boff[b] + C->blen[b]; ++i) { SWP(float, C->coef[i], A->coef[i]); SWP(float, C->a[i], A->a[i]); }
        SWP(float, C->e[b], A->e[b]); SWP(float, C->thr[b], A->thr[b]); SWP(float, C->amax[b], A->amax[b]); SWP(float, C->s05[b], A->s05[b]);
        SWP(float, C->ltf[b], A->ltf[b]); SWP(float, C->wr[b], A->wr[b]); SWP(float, C->nul[b], A->nul[b]); SWP(float, C->add[b], A->add[b]);
        SWP(short, C->sfmin[b], A->sfmin[b]); SWP(short, C->sfmax[b], A->sfmax[b]); SWP(float, C->pns[b], A->pns[b]); SWP(float, C->pns_db[b], A->pns_db[b]);
    }
}
static void set_present(frame* f) {
    int n = 0;
    for (int b = 0; b < f->ch[0].nb; ++b) n += f->ms[b];
    f->ms_present = n == 0 ? 0 : n == f->ch[0].nb ? 2 : 1;
}

/* M/S band, channel L or R: may it be left to the decoder as noise? */
INL int masked_noise(const chframe* c, int b, level k) { return c->pns[b] > 0 && c->e0[b] * c->pns[b] <= allowed(k, c->thr0[b], c->e0[b], c->least[b]); }

/* Cost of every scalefactor candidate and codebook of one band in one representation (as in code_channel) */
static void band_cost(const params* p, const chframe* c, int b, level k, int minsf, bcost* o, kept* K) {
    enum { S = MS_STATES, FIRST = -(MS_STATES / 4) };
    const float T = allowed(k, c->thr[b], c->e[b], c->least[b]);
    const int n = c->blen[b];
    K->sf[b] = -1;
    if (o->zero) {
        for (int cb = 0; cb < NC; ++cb)
            o->c[0][cb] = o->noise ? (cb == NOISE_HCB ? 0.0f : INF)
                        : (cb == 0 ? 0.0f : cb < 12 ? 1.0f + (float)zero_bits(cb, n) : INF) + c->add[b] + p->tr_w * (float)n * c->wr[b] * c->e[b] / T;
        return;
    }
    if (o->sf > minsf + 50) o->sf = minsf + 50;
    const float wt = p->tr_w * (float)n / T, et = c->e[b] * calm(p, c, b, T);
    float limit = INF;
    for (int q = 0; q < S; ++q) {
        const int s = outward(q, -FIRST, S), sf = o->sf + FIRST + s;
        for (int cb = 0; cb < NC; ++cb) o->c[s][cb] = INF;
        K->base[b][s] = INF;
        if (sf < c->sfmin[b] || sf > c->sfmax[b]) continue;
        const float g2 = gain_rec[sf] * gain_rec[sf], E = et / g2, dmax = limit / (wt * g2);
        int* v = K->Q[s] + c->boff[b];
        float R, D;
        quantise(c, b, sf, E, dmax, v, &D, &R);
        if (D > dmax) continue;
        const float pen = R > 0 ? 3.0103f * fast_log2(R / E) : 60.0f;
        uint16_t* bits = K->bits[b][s];
        const int cmin = band_bits(v, c->coef + c->boff[b], n, bits);
        K->base[b][s] = c->wr[b] * wt * g2 * D + p->xpen * pen * pen; K->cmin[b][s] = (unsigned char)cmin;
        const v8 vb = v8_set1(K->base[b][s] + c->add[b]), inf = v8_set1(INF);
        const v8 c0 = v8_add(v8_blend(v8_from_u16(bits), inf, v8_load(cb_from[cmin])), vb), c1 = v8_add(v8_blend(v8_from_u16(bits + 8), inf, v8_load(cb_from[cmin] + 8)), vb);
        v8_store(o->c[s], c0); v8_store(o->c[s] + 8, c1);
        const float best = v8_hmin(v8_min(c0, c1)) + 12.0f;
        if (best < limit) limit = best;
    }
    o->sf += FIRST;
    K->sf[b] = o->sf;
}

/* One step for one channel. Returns the smallest cost. */
static float ms_step(float (*m1)[NC], const bcost* o, int last, float (*nd)[NC]) {
    enum { S = MS_STATES };
    const float* tr = last < 0 ? no_cost + MAXS : scf_cost + 512 + o->sf - last;
    v8 t = v8_set1(INF);
    for (int s = 0; s < S; ++s) {
        const float *cs = o->c[o->zero ? 0 : s], *m = m1[o->zero ? s : 0];
        v8 h0 = v8_load(m), h1 = v8_load(m + 8);
        if (!o->zero) {
            v8 x = v8_set1(tr[s]);
            h0 = v8_add(h0, x); h1 = v8_add(h1, x);
            for (int q = 1; q < S; ++q) { x = v8_set1(tr[s - q]); h0 = v8_min(h0, v8_add(v8_load(m1[q]), x)); h1 = v8_min(h1, v8_add(v8_load(m1[q] + 8), x)); }
        }
        h0 = v8_add(h0, v8_load(cs)); h1 = v8_add(h1, v8_load(cs + 8));
        v8_store(nd[s], h0); v8_store(nd[s] + 8, h1);
        t = v8_min(t, v8_min(h0, h1));
    }
    return v8_hmin(t);
}

static void ms_viterbi(const params* p, wctx* wk, frame* f, double offset_db) {
    enum { S = MS_STATES };
    bcost (*B)[2][2] = wk->B;
    const level k = level_of(offset_db);
    const chframe* C0 = &f->ch[0];
    const int nb = C0->nb, shortw = C0->seq == EIGHT_SHORT;
    const float sec = (float)(4 + section_len_bits(1, shortw));
    int minsf = 256, last[2][2] = {{-1, -1}, {-1, -1}};
    unsigned char prev[MAXB][2], fix[MAXB], skip[MAXB][2];
    memset(prev, 0, sizeof prev);
    for (int b = 0; b < nb; ++b) {
        fix[b] = 0;
        float pe[2], T[2][2];
        for (int m = 0; m < 2; ++m) {
            const chframe* X = m != f->ms[b] ? f->alt : f->ch;
            for (int c = 0; c < 2; ++c) T[m][c] = allowed(k, X[c].thr[b], X[c].e[b], X[c].least[b]);
            pe[m] = 0.5f * (float)C0->blen[b] * fast_log2((1.0f + X[0].e[b] / T[m][0]) * (1.0f + X[1].e[b] / T[m][1]));
        }
        skip[b][0] = pe[0] > pe[1] + 15; skip[b][1] = pe[1] > pe[0] + 15;       /* clearly worse: do not even try */
        for (int m = 0; m < 2; ++m) {
            if (skip[b][m] && m != f->ms0[b]) continue;          /* the first one is needed for the noise decision */
            const chframe* X = m != f->ms[b] ? f->alt : f->ch;
            const float n = (float)C0->blen[b];
            int nz = 0, sil[2];
            for (int c = 0; c < 2; ++c) {
                nz |= (m ? masked_noise(&X[c], b, k) : X[c].pns[b] > 0 && X[c].e[b] > 1e-3f && X[c].e[b] * X[c].pns[b] <= T[m][c]) << c;
                sil[c] = X[c].e[b] < p->silence[shortw] * n;
            }
            if (m && nz == 3 && X[0].e0[b] < p->silence[0] * n && X[1].e0[b] < p->silence[0] * n) nz = 0;
            for (int c = 0; c < 2; ++c) {
                bcost* o = &B[b][m][c];
                o->noise = m ? nz == 3 : (nz >> c & 1) && !sil[c];
                o->zero = o->noise || sil[c] || !(X[c].e[b] > X[c].nul[b] * T[m][c]) || X[c].e[b] < 1e-6f;
                fix[b] |= (unsigned char)o->noise; o->sf = 0;
                if (!o->zero) { o->sf = sf_search(&X[c], b, T[m][c]); if (o->sf < minsf) minsf = o->sf; }
            }
        }
    }
    int w = 0, alive[2] = {1, 1};
    float bc[2][2] = {{0, 0}, {0, 0}};                         /* smallest cost per path and channel */
    for (int m = 0; m < 2; ++m) for (int c = 0; c < 2; ++c) {
        for (int s = 0; s < S; ++s) for (int cb = 0; cb < NC; ++cb) wk->msdp[0][m][c][s][cb] = INF;
        wk->msdp[0][m][c][0][0] = 0;
    }
    for (int b = 0; b < nb; ++b, w ^= 1) {
        LXA_ALIGN(32) float m1[2][2][S][NC];
        for (int m = 0; m < 2; ++m) for (int c = 0; c < 2 && alive[m]; ++c)
            for (int s = 0; s < S; ++s) section_step(wk->msdp[w][m][c][s], sec, b % C0->maxsfb == 0, m1[m][c][s]);
        int al2[2], last2[2][2] = {{-1, -1}, {-1, -1}};
        float bc2[2][2] = {{0, 0}, {0, 0}};
        for (int m = 0; m < 2; ++m) {
            al2[m] = fix[b] ? m == f->ms0[b] : !skip[b][m];
            if (!al2[m]) continue;
            for (int c = 0; c < 2; ++c) band_cost(p, m != f->ms[b] ? &f->alt[c] : &f->ch[c], b, k, minsf, &B[b][m][c], &wk->K[m][c]);
            float best = 2e30f;
            for (int q = 0; q < 2; ++q) {
                if (!alive[q]) continue;
                LXA_ALIGN(32) float nd[2][S][NC];
                float mc[2];
                for (int c = 0; c < 2; ++c) mc[c] = ms_step(m1[q][c], &B[b][m][c], last[q][c], nd[c]);
                if (mc[0] + mc[1] < best) {
                    best = mc[0] + mc[1]; prev[b][m] = (unsigned char)q;
                    memcpy(wk->msdp[w ^ 1][m], nd, sizeof nd);
                    for (int c = 0; c < 2; ++c) { last2[m][c] = B[b][m][c].zero ? last[q][c] : B[b][m][c].sf; bc2[m][c] = mc[c]; }
                }
            }
        }
        memcpy(alive, al2, sizeof alive); memcpy(last, last2, sizeof last); memcpy(bc, bc2, sizeof bc);
    }
    int m = !alive[0] ? 1 : !alive[1] ? 0 : bc[1][0] + bc[1][1] < bc[0][0] + bc[0][1];
    for (int b = nb - 1; b >= 0; --b) { const int q = prev[b][m]; if (f->ms[b] != m) swap_band(f, b); m = q; }
}

/* ------------------------------------------------------------------ one element at a given offset */

static NOINL void code_7(const params* p, const chframe* c, work* W, double off, qres* r, const signed char* f, int fin) { code_channel(p, c, W, off, r, f, fin, 7, -3, 0); }
static NOINL void code_5(const params* p, const chframe* c, work* W, double off, qres* r, const signed char* f, int fin) { code_channel(p, c, W, off, r, f, fin, 5, -2, 0); }
static NOINL void code_4(const params* p, const chframe* c, work* W, double off, qres* r, const signed char* f, int fin) { code_channel(p, c, W, off, r, f, fin, 4, -2, 0); }
static NOINL void code_plan(const params* p, const chframe* c, work* W, double off, qres* r, const signed char* f, int fin) { code_channel(p, c, W, off, r, f, fin, 8, -2, 0); }
static NOINL void code_slow(const params* p, const chframe* c, work* W, double off, qres* r, const signed char* f, int fin) { code_channel(p, c, W, off, r, f, fin, 18, -6, 0); }
static NOINL void code_slow_ms(const params* p, const chframe* c, work* W, double off, qres* r, const signed char* f, int fin) { code_channel(p, c, W, off, r, f, fin, 18, -6, 1); }

static int frame_bits(const ectx* e, wctx* w, frame* f, double off, qres* r, int final) {
    const params* p = &e->p;
    const int nch = e->nch;
    w->W.K[0] = w->W.K[1] = NULL;
    const int search = p->ms_search && nch == 2 && fabs(off - f->ms_off) > (final ? 0 : 0.03);   /* rate search: keep the choice while the offset is close */
    if (search) {
        ms_viterbi(p, w, f, off);
        set_present(f);
        f->ms_off = off;
    }
    signed char force[2][MAXB];
    const signed char* fp[2] = {NULL, NULL};
    if (nch == 2 && f->ms_present) {
        /* M/S bands: noise only in both channels at once; the decoder then uses the same noise for L and R with the
         * energies of L and R */
        const level k = level_of(off);
        const chframe *L = &f->ch[0], *R = &f->ch[1];
        for (int b = 0; b < L->nb; ++b) {
            if (!f->ms[b]) { force[0][b] = force[1][b] = -1; continue; }
            const float sil = p->silence[0] * (float)L->blen[b];
            const int n = masked_noise(L, b, k) && masked_noise(R, b, k);
            force[0][b] = force[1][b] = (signed char)(n && !(L->e0[b] < sil && R->e0[b] < sil));
        }
        fp[0] = force[0]; fp[1] = force[1];
    }
    for (int c = 0; c < nch; ++c) {
        if (search) { w->W.K[0] = &w->K[0][c]; w->W.K[1] = &w->K[1][c]; w->W.ms = f->ms; }
        (!p->slow ? (p->tries == 7 ? code_7 : p->tries == 5 ? code_5 : code_4) : p->planning ? code_plan : p->ms_search ? code_slow_ms : code_slow)(p, &f->ch[c], &w->W, off, &r[c], fp[c], final);
    }

    const chframe* c0 = &f->ch[0];
    int ws = c0->maxsfb, msp = f->ms_present;
    {   /* top bands empty in all groups and channels: not transmitted at all */
        const int sh = c0->seq == EIGHT_SHORT;
        int m = 0;
        for (int c = 0; c < nch; ++c) for (int b = 0; b < c0->nb; ++b) if (r[c].cb[b] && b % ws >= m) m = b % ws + 1;
        for (int c = 0; c < nch && m < ws; ++c) for (int g = 0; g < c0->ngroups; ++g) {
            section* x = &r[c].sec[g][r[c].nsec[g] - 1];     /* last section: codebook 0, reaches ws */
            r[c].bits -= 4 + section_len_bits(x->len, sh);
            x->len = m - x->start;
            if (x->len <= 0) r[c].nsec[g]--; else r[c].bits += 4 + section_len_bits(x->len, sh);
        }
        ws = m;
        if (msp) {                                           /* the mask matters only where a channel carries something */
            int all = 1, any = 0;
            for (int b = 0; b < c0->nb; ++b) if (r[0].cb[b] || r[1].cb[b]) { all &= f->ms[b]; any |= f->ms[b]; }
            msp = !any ? 0 : all ? 2 : 1;
        }
    }
    r[0].wsfb = ws; r[0].msp = msp;
    int bits = ics_info_bits(c0) + r[0].bits;
    if (nch == 2) bits += 1 + 2 + (msp == 1 ? c0->ngroups * ws : 0) + r[1].bits;
    return bits;
}
