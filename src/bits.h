/* SPDX-License-Identifier: MIT */
/* Bit writer, most significant bit first. Without a buffer (buf == NULL) it only counts. */
#ifndef LXAAC_BITS_H
#define LXAAC_BITS_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t* buf;
    size_t cap, nbytes, bits;
    uint64_t cur;            /* pending bits, right-aligned */
    int fill;                /* < 32 between calls */
} lxa_bw;

static inline void lxa_bw_init(lxa_bw* w, uint8_t* buf, size_t cap) {
    w->buf = buf; w->cap = cap; w->nbytes = 0; w->bits = 0; w->cur = 0; w->fill = 0;
}

static inline void lxa_bw_put(lxa_bw* w, uint32_t v, int n) {
    w->bits += (size_t)n;
    if (!w->buf) return;
    w->cur = (w->cur << n) | (v & (uint32_t)((1ull << n) - 1));      /* n <= 32 */
    w->fill += n;
    if (w->fill >= 32) {
        w->fill -= 32;
        const uint32_t x = (uint32_t)(w->cur >> w->fill);
        if (w->nbytes + 4 <= w->cap) {
            uint8_t* p = w->buf + w->nbytes;
            p[0] = (uint8_t)(x >> 24); p[1] = (uint8_t)(x >> 16); p[2] = (uint8_t)(x >> 8); p[3] = (uint8_t)x;
        }
        w->nbytes += 4;
    }
}

static inline void lxa_bw_align(lxa_bw* w) {
    const int pad = (int)((8 - (w->bits & 7)) & 7);
    lxa_bw_put(w, 0, pad);
    while (w->fill >= 8) {
        w->fill -= 8;
        if (w->nbytes < w->cap) w->buf[w->nbytes] = (uint8_t)(w->cur >> w->fill);
        w->nbytes++;
    }
}

#endif
