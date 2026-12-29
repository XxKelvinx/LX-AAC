/* SPDX-License-Identifier: MIT */
/* Huffman coding: spectral codebooks 1..11, scalefactors, section lengths. */
#include "huffman.inc"

static const int is_unsigned[12] = {0, 0, 0, 1, 1, 0, 0, 1, 1, 1, 1, 1};
static const int max_abs[12] = {0, 1, 1, 2, 2, 4, 4, 7, 7, 12, 12, 8191};
static const int dim_of[12] = {1, 4, 4, 4, 4, 2, 2, 2, 2, 2, 2, 2};
static const uint16_t* const hcb_code[12] = {0, kHcbCode1, kHcbCode2, kHcbCode3, kHcbCode4, kHcbCode5, kHcbCode6,
                                             kHcbCode7, kHcbCode8, kHcbCode9, kHcbCode10, kHcbCode11};
static const uint8_t* const hcb_len[12] = {0, kHcbLen1, kHcbLen2, kHcbLen3, kHcbLen4, kHcbLen5, kHcbLen6,
                                           kHcbLen7, kHcbLen8, kHcbLen9, kHcbLen10, kHcbLen11};

INL int iabs(int v) { return v < 0 ? -v : v; }
INL int imin(int a, int b) { return a < b ? a : b; }

static int tuple_index(int cb, const int* v) {
    switch (cb) {
    case 1: case 2: return 27 * (v[0] + 1) + 9 * (v[1] + 1) + 3 * (v[2] + 1) + (v[3] + 1);
    case 3: case 4: return 27 * iabs(v[0]) + 9 * iabs(v[1]) + 3 * iabs(v[2]) + iabs(v[3]);
    case 5: case 6: return 9 * (v[0] + 4) + (v[1] + 4);
    case 7: case 8: return 8 * iabs(v[0]) + iabs(v[1]);
    case 9: case 10: return 13 * iabs(v[0]) + iabs(v[1]);
    default: return 17 * imin(iabs(v[0]), 16) + imin(iabs(v[1]), 16);
    }
}
static int esc_n(int a) { int n = 4; while ((1 << (n + 1)) <= a) ++n; return n; }   /* |v| >= 16 */

/* Bits of one tuple in codebook cb, 0 if it does not fit */
static int tuple_bits(int cb, const int* q) {
    int bits = 0;
    for (int j = 0; j < dim_of[cb]; ++j) {
        const int a = iabs(q[j]);
        if (a > max_abs[cb]) return 0;
        if (is_unsigned[cb] && a) ++bits;
        if (cb == 11 && a >= 16) { const int e = esc_n(a); bits += (e - 4) + 1 + e; }
    }
    return bits + hcb_len[cb][tuple_index(cb, q)];
}

/* Bits of every codebook at once: 16 fields of 16 bits (field = codebook), one table access per tuple */
static LXA_ALIGN(32) uint16_t quad1[81][16], quad2[81][16], pairs[81][16], paira[289][16];
static int zero_len[12];
static float scf_cost[1024];              /* bits per scalefactor difference, centre 512; impossible outside -60..60 */

static void pack(uint16_t* r, int c0, int c1, const int* v) { for (int cb = c0; cb <= c1; ++cb) r[cb] = (uint16_t)tuple_bits(cb, v); }

static void huffman_init(void) {
    static const int z[4] = {0};
    for (int cb = 1; cb < 12; ++cb) zero_len[cb] = tuple_bits(cb, z);
    for (int i = 0; i < 81; ++i) {
        const int d[4] = {i / 27, i / 9 % 3, i / 3 % 3, i % 3}, s[4] = {d[0] - 1, d[1] - 1, d[2] - 1, d[3] - 1}, p[2] = {i / 9 - 4, i % 9 - 4};
        pack(quad1[i], 1, 4, s); pack(quad2[i], 3, 4, d); pack(pairs[i], 5, 11, p);
    }
    for (int i = 0; i < 289; ++i) {
        const int p[2] = {i / 17, i % 17};
        pack(paira[i], 7, 11, p);
        paira[i][11] = (uint16_t)(paira[i][11] - 5 * ((p[0] == 16) + (p[1] == 16)));   /* without the escape bits of 16 (5 each) */
    }
    for (int d = -512; d < 512; ++d) scf_cost[d + 512] = d < -60 || d > 60 ? 1e30f : (float)kScfLen[d + 60];
}
INL int scf_bits(int diff) { return kScfLen[diff + 60]; }
INL int zero_bits(int cb, int n) { return n / dim_of[cb] * zero_len[cb]; }     /* n zeros in codebook 1..11 */

/* Magnitudes v (n a multiple of 4) with the signs of x. Returns the smallest codebook that holds the values; out[cb]
 * (32-byte aligned) is valid from there to 11. */
INL int band_bits(const int* v, const float* x, int n, uint16_t* out) {
    int m = 0;
    row sum = row_zero();
#if defined(LXA_X86)
    __m128i mx = _mm_setzero_si128();
    for (int i = 0; i < n; i += 4) mx = _mm_max_epi16(mx, _mm_loadu_si128((const __m128i*)(v + i)));    /* values < 2^15 */
    mx = _mm_max_epi16(mx, _mm_shuffle_epi32(mx, 0x4E)); mx = _mm_max_epi16(mx, _mm_shuffle_epi32(mx, 0xB1));
    m = _mm_cvtsi128_si32(mx);
#elif defined(LXA_ISA_NEON)
    int32x4_t mx = vdupq_n_s32(0);
    for (int i = 0; i < n; i += 4) mx = vmaxq_s32(mx, vld1q_s32(v + i));
    m = vmaxvq_s32(mx);
#else
    for (int i = 0; i < n; ++i) m = v[i] > m ? v[i] : m;
#endif
    if (m <= 4) {
#if defined(LXA_X86) || defined(LXA_ISA_NEON)
        /* four values -> 16 bit, pair index 9 a + b + 40, quad index 27 a + 9 b + 3 c + d + 40 */
        for (int i = 0; i < n; i += 4) {
            uint32_t k0, k1, kq;
#if defined(LXA_X86)
            const __m128i w9 = _mm_setr_epi16(9, 1, 9, 1, 9, 1, 9, 1), sg = _mm_srai_epi32(_mm_castps_si128(_mm_loadu_ps(x + i)), 31);
            const __m128i s = _mm_sub_epi32(_mm_xor_si128(_mm_loadu_si128((const __m128i*)(v + i)), sg), sg), t = _mm_packs_epi32(s, s);
            const __m128i p = _mm_add_epi32(_mm_madd_epi16(t, w9), _mm_set1_epi32(40));
            k0 = (uint32_t)_mm_cvtsi128_si32(p); k1 = (uint32_t)_mm_cvtsi128_si32(_mm_shuffle_epi32(p, 1));
            if (m <= 1) {
                const __m128i q = _mm_madd_epi16(t, _mm_setr_epi16(27, 9, 3, 1, 27, 9, 3, 1));
                kq = (uint32_t)(_mm_cvtsi128_si32(_mm_add_epi32(q, _mm_shuffle_epi32(q, 1))) + 40);
                sum = row_add(sum, row_load(quad1[kq]));
            }
#else
            static const int32_t w9[4] = {9, 1, 9, 1}, w3[4] = {27, 9, 3, 1};
            const int32x4_t sg = vshrq_n_s32(vreinterpretq_s32_f32(vld1q_f32(x + i)), 31);
            const int32x4_t s = vsubq_s32(veorq_s32(vld1q_s32(v + i), sg), sg), p = vmulq_s32(s, vld1q_s32(w9));
            const int32x2_t k = vadd_s32(vpadd_s32(vget_low_s32(p), vget_high_s32(p)), vdup_n_s32(40));
            k0 = (uint32_t)vget_lane_s32(k, 0); k1 = (uint32_t)vget_lane_s32(k, 1);
            if (m <= 1) { kq = (uint32_t)(vaddvq_s32(vmulq_s32(s, vld1q_s32(w3))) + 40); sum = row_add(sum, row_load(quad1[kq])); }
#endif
            sum = row_add(sum, row_add(row_load(pairs[k0]), row_load(pairs[k1])));
        }
#else
        int q[FRAME + 8];
        for (int i = 0; i < n; ++i) q[i] = x[i] < 0 ? -v[i] : v[i];
        for (int i = 0; i < n; i += 2) sum = row_add(sum, row_load(pairs[9 * q[i] + q[i + 1] + 40]));
        if (m <= 1) for (int i = 0; i < n; i += 4) sum = row_add(sum, row_load(quad1[27 * q[i] + 9 * q[i + 1] + 3 * q[i + 2] + q[i + 3] + 40]));
#endif
        if (m == 2) for (int i = 0; i < n; i += 4) sum = row_add(sum, row_load(quad2[27 * v[i] + 9 * v[i + 1] + 3 * v[i + 2] + v[i + 3]]));
        row_store(out, sum);
    } else {
        for (int i = 0; i < n; i += 2) sum = row_add(sum, row_load(paira[17 * imin(v[i], 16) + imin(v[i + 1], 16)]));
        row_store(out, sum);
        if (m >= 16) for (int i = 0; i < n; ++i) if (v[i] >= 16) out[11] = (uint16_t)(out[11] + 2 * esc_n(v[i]) - 3);
    }
    return m <= 1 ? 1 : m == 2 ? 3 : m <= 4 ? 5 : m <= 7 ? 7 : m <= 12 ? 9 : 11;
}

static void write_values(lxa_bw* w, int cb, const int* q, int n) {
    if (cb == 0) return;
    const int dim = dim_of[cb];
    for (int i = 0; i < n; i += dim) {
        const int idx = tuple_index(cb, q + i);
        uint32_t code = hcb_code[cb][idx];
        int len = hcb_len[cb][idx];
        if (is_unsigned[cb]) for (int j = 0; j < dim; ++j) { const int nz = q[i + j] != 0; code = code << nz | (uint32_t)(q[i + j] < 0); len += nz; }
        lxa_bw_put(w, code, len);
        if (cb == 11)
            for (int j = 0; j < dim; ++j) {
                const int a = iabs(q[i + j]);
                if (a < 16) continue;
                const int e = esc_n(a);
                lxa_bw_put(w, (1u << (e - 3)) - 2, e - 3);         /* e - 4 ones, one zero */
                lxa_bw_put(w, (uint32_t)(a - (1 << e)), e);
            }
    }
}
static void write_scf(lxa_bw* w, int diff) { lxa_bw_put(w, kScfCode[diff + 60], kScfLen[diff + 60]); }

INL int section_len_bits(int len, int shortw) { const int b = shortw ? 3 : 5; return b * (len / ((1 << b) - 1) + 1); }
static void write_section_len(lxa_bw* w, int len, int shortw) {
    const int b = shortw ? 3 : 5, esc = (1 << b) - 1;
    while (len >= esc) { lxa_bw_put(w, (uint32_t)esc, b); len -= esc; }
    lxa_bw_put(w, (uint32_t)len, b);
}
