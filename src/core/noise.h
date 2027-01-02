/* SPDX-License-Identifier: MIT */
/* How much a band of a long block is noise, 0..1. Noise of the same energy sounds the same, so the decoder may make its own
 * (PNS), but only where the sound really is noise: no tones, steady within the block and since the block before, and
 * independent in both channels. Noise common to both would be allowed, but FFmpeg decodes it as independent noise. Below 2 kHz
 * never: there single tones stand out. */

INL float ramp(float x, float zero, float one) { const float v = (x - zero) / (one - zero); return v < 0 ? 0 : v > 1 ? 1 : v; }

/* Takes in w->spec, block t. judge: fill in the results, block t - 1 is known. */
static void noise_look(const ectx* e, wctx* w, int t, int judge) {
    const bandtab* bt = &e->bt[0];
    const int n = e->sfb.lon[bt->nb];
    noise_state* N = &w->noise;
    int first = 0;
    while (first < bt->nb && bt->fc[first] < 2000) ++first;
    const int i0 = first < bt->nb ? bt->tone0[first] & ~7 : n;
    for (int b = 0; b < bt->nb; ++b) N->like[b] = judge && b >= first ? 1.0f : 0.0f;
    for (int c = 0; c < e->nch; ++c) {
        LXA_ALIGN(32) float x[FRAME + 24] = {0}, sum[FRAME + 8], lg[FRAME + 8];
        const v8 eps = v8_set1(1.0f);
        float* p = N->power[c];
        memcpy(x + 8, w->spec[c], sizeof(float) * (size_t)n);
        for (int i = i0; i < n; i += 8) {                     /* power without the ripple that the phase causes in an MDCT */
            const v8 a = v8_load(x + 8 + i), d = v8_sub(v8_load(x + 9 + i), v8_load(x + 7 + i)), q = v8_fma(a, a, v8_mul(d, d));
            const v8 s = v8_add(v8_add(q, v8_load(p + i)), eps);
            v8_store(p + i, q); v8_store(sum + i, s); v8_store(lg + i, v8_log2(s));
        }
        for (int b = first; judge && b < bt->nb; ++b) {
            v8 s = v8_zero(), l = s, h = s;
            int i = bt->tone0[b];
            for (; i + 8 <= bt->tone1[b]; i += 8) { s = v8_add(s, v8_load(sum + i)); l = v8_add(l, v8_load(lg + i)); h = v8_add(h, v8_load(p + i)); }
            const float m = (float)(i - bt->tone0[b]), both = v8_sum(s), now = v8_sum(h) + 1;
            const float uneven = fast_log2(both / m) - v8_sum(l) / m, jump = fabsf(fast_log2(now / (both - now + 2)));       /* noise: about 0.4; below 1.2 */
            N->like[b] *= ramp(uneven, 0.95f, 0.6f) * ramp(jump, 2.4f, 1.3f) * ramp(w->tflat[c][b], 0.75f, 0.9f);
        }
    }
    if (e->nch == 2)
        for (int b = first; b < bt->nb; ++b) {               /* coherence over both blocks */
            const float *l = w->spec[0], *r = w->spec[1];
            v8 lr = v8_zero(), ll = lr, rr = lr;
            for (int i = bt->tone0[b]; i + 8 <= bt->tone1[b]; i += 8) { const v8 p = v8_load(l + i), q = v8_load(r + i); lr = v8_fma(p, q, lr); ll = v8_fma(p, p, ll); rr = v8_fma(q, q, rr); }
            const float a = v8_sum(lr), p = v8_sum(ll), q = v8_sum(rr);
            N->coh[b] = fabsf(a + N->lr[b]) / sqrtf((p + N->ll[b]) * (q + N->rr[b]) + 1e-9f);
            N->lr[b] = a; N->ll[b] = p; N->rr[b] = q;
            N->like[b] *= ramp(N->coh[b], 0.55f, 0.35f);
        }
    float s = 0, m = 1e-9f;
    for (int b = 0; b < bt->nb; ++b) if (bt->fc[b] >= 4000) { s += N->like[b]; ++m; }
    N->all = ramp(s / m, 0.75f, 0.95f);
    N->t = t + 1;
}

/* When band b of channel c may be left to the decoder (C->pns): as soon as energy * pns is below the allowed noise.
 * Usually it must be masked anyway. The purer the noise the sooner, in music at low bitrates only, and much sooner if all
 * the sound is noise; the more the channels have in common the later. Blocks around attacks always keep their real sound. */
static void noise_choice(const ectx* e, const wctx* w, const frame* f, chframe* C, int c, int b, int ms) {
    const noise_state* N = &w->noise;
    const params* p = &e->p;
    C->pns[b] = 0;
    if (C->seq != ONLY_LONG || w->plan || e->lfe) return;
    const float hz = (float)e->bt[0].fc[b], like = ms ? 0 : N->like[b], coh = e->nch == 2 ? N->coh[b] : 0;
    const int plain = hz >= p->pns_hz && C->ton[b] <= 0.25f && (C->tns_on && C->intns[b] ? C->tfl[b] : w->tflat[c][b]) >= 0.6f
                      && !(ms && (coh < 0.3f || f->ch[0].ton[b] > 0.25f || f->ch[1].ton[b] > 0.25f));
    if (!plain && like <= 0) return;
    C->pns_db[b] = (like - 1) * p->pns_db;
    C->pns[b] = fast_exp2(1 - (p->noise + 6 * N->all) * like + (plain ? 0 : 6 * (1 - like)) + 4 * ramp(coh, 0.35f, 0.95f));
}
