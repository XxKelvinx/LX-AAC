/* SPDX-License-Identifier: MIT */
/* Writing one element: single_channel_element, channel_pair_element or lfe_channel_element. */
static int ics_info_bits(const chframe* c) { return c->seq == EIGHT_SHORT ? 15 : 11; }

static void write_ics_info(lxa_bw* w, const chframe* c, int wsfb) {
    lxa_bw_put(w, 0, 1);
    lxa_bw_put(w, (uint32_t)c->seq, 2);
    lxa_bw_put(w, 0, 1);                       /* sine window */
    if (c->seq == EIGHT_SHORT) {
        lxa_bw_put(w, (uint32_t)wsfb, 4);
        for (int g = 0, win = 0; g < c->ngroups; ++g)
            for (int j = 0; j < c->glen[g]; ++j, ++win)
                if (win > 0) lxa_bw_put(w, j > 0 ? 1u : 0u, 1);
    } else {
        lxa_bw_put(w, (uint32_t)wsfb, 6);
        lxa_bw_put(w, 0, 1);                   /* no prediction */
    }
}

static void write_ics(lxa_bw* w, const chframe* c, const qres* r, int info_sfb) {
    const int shortw = c->seq == EIGHT_SHORT;
    lxa_bw_put(w, (uint32_t)r->global_gain, 8);
    if (info_sfb >= 0) write_ics_info(w, c, info_sfb);
    for (int g = 0; g < c->ngroups; ++g)
        for (int s = 0; s < r->nsec[g]; ++s) {
            lxa_bw_put(w, (uint32_t)r->sec[g][s].cb, 4);
            write_section_len(w, r->sec[g][s].len, shortw);
        }
    int last = r->global_gain, nlast = r->global_gain - 90, first_noise = 1;
    for (int b = 0; b < c->nb; ++b) {
        if (!r->cb[b]) continue;
        if (r->cb[b] == NOISE_HCB) {
            if (first_noise) { lxa_bw_put(w, (uint32_t)(r->nrg[b] - nlast + 256), 9); first_noise = 0; }
            else write_scf(w, r->nrg[b] - nlast);
            nlast = r->nrg[b];
            continue;
        }
        write_scf(w, r->sf[b] - last);
        last = r->sf[b];
    }
    lxa_bw_put(w, 0, 1);                       /* no pulse data */
    lxa_bw_put(w, c->tns_on ? 1u : 0u, 1);
    if (c->tns_on) {
        const tnsf* t = &c->tns;
        lxa_bw_put(w, 1, 2); lxa_bw_put(w, 1, 1);                          /* one filter, 4-bit coefficients */
        lxa_bw_put(w, (uint32_t)t->len, 6); lxa_bw_put(w, (uint32_t)t->order, 5);
        lxa_bw_put(w, 0, 1); lxa_bw_put(w, (uint32_t)t->cmp, 1);           /* upwards; coef_compress */
        for (int i = 0; i < t->order; ++i) lxa_bw_put(w, (uint32_t)(t->idx[i] & (15 >> t->cmp)), 4 - t->cmp);
    }
    lxa_bw_put(w, 0, 1);                       /* no gain control */
    for (int g = 0; g < c->ngroups; ++g)
        for (int s = 0; s < r->nsec[g]; ++s) {
            const section* x = &r->sec[g][s];
            if (!x->cb || x->cb == NOISE_HCB) continue;
            for (int b = g * c->maxsfb + x->start; b < g * c->maxsfb + x->start + x->len; ++b)
                write_values(w, x->cb, r->q + c->boff[b], c->blen[b]);
        }
}

static void write_element(lxa_bw* w, const ectx* e, const frame* f, const qres* r) {
    const chframe* c = &f->ch[0];
    if (e->nch == 1) { write_ics(w, c, &r[0], r[0].wsfb); return; }
    lxa_bw_put(w, 1, 1);                       /* common_window */
    write_ics_info(w, c, r[0].wsfb);
    lxa_bw_put(w, (uint32_t)r[0].msp, 2);
    if (r[0].msp == 1)
        for (int b = 0; b < c->nb; ++b) if (b % c->maxsfb < r[0].wsfb) lxa_bw_put(w, f->ms[b], 1);
    write_ics(w, &f->ch[0], &r[0], -1);
    write_ics(w, &f->ch[1], &r[1], -1);
}
