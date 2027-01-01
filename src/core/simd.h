/* SPDX-License-Identifier: MIT */
/* Eight floats at a time, on every CPU. The encoder core is written once against this header and compiled once per
 * instruction set: AVX2 (one 256-bit register), SSE2 and NEON (two 128-bit registers), or plain C (an array).
 *
 *   v8  eight floats      i8  eight int32      v4  four floats
 *   row sixteen uint16
 *
 * Horizontal sums add in the same order everywhere, so the variants differ only where one has a fused multiply-add. */
#ifndef LXAAC_SIMD_H
#define LXAAC_SIMD_H
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "../compat.h"

#if defined(LXA_ISA_AVX2)
/* ------------------------------------------------------------------------------------------------ AVX2 + FMA */
#include <immintrin.h>
typedef __m256 v8;
typedef __m256i i8;
typedef __m128 v4;

INL v8 v8_load(const float* p) { return _mm256_loadu_ps(p); }
INL void v8_store(float* p, v8 a) { _mm256_storeu_ps(p, a); }
INL v8 v8_set1(float a) { return _mm256_set1_ps(a); }
INL v8 v8_zero(void) { return _mm256_setzero_ps(); }
INL v8 v8_add(v8 a, v8 b) { return _mm256_add_ps(a, b); }
INL v8 v8_sub(v8 a, v8 b) { return _mm256_sub_ps(a, b); }
INL v8 v8_mul(v8 a, v8 b) { return _mm256_mul_ps(a, b); }
INL v8 v8_div(v8 a, v8 b) { return _mm256_div_ps(a, b); }
INL v8 v8_min(v8 a, v8 b) { return _mm256_min_ps(a, b); }
INL v8 v8_max(v8 a, v8 b) { return _mm256_max_ps(a, b); }
INL v8 v8_sqrt(v8 a) { return _mm256_sqrt_ps(a); }
INL v8 v8_fma(v8 a, v8 b, v8 c) { return _mm256_fmadd_ps(a, b, c); }       /* a b + c */
INL v8 v8_fms(v8 a, v8 b, v8 c) { return _mm256_fmsub_ps(a, b, c); }       /* a b - c */
INL v8 v8_abs(v8 a) { return _mm256_and_ps(a, _mm256_castsi256_ps(_mm256_set1_epi32(0x7fffffff))); }
INL v8 v8_neg(v8 a) { return _mm256_xor_ps(a, _mm256_set1_ps(-0.0f)); }
INL v8 v8_eq(v8 a, v8 b) { return _mm256_cmp_ps(a, b, _CMP_EQ_OQ); }       /* comparisons give a mask */
INL v8 v8_ge(v8 a, v8 b) { return _mm256_cmp_ps(a, b, _CMP_GE_OQ); }
INL v8 v8_lt(v8 a, v8 b) { return _mm256_cmp_ps(a, b, _CMP_LT_OQ); }
INL v8 v8_and(v8 a, v8 b) { return _mm256_and_ps(a, b); }
INL v8 v8_or(v8 a, v8 b) { return _mm256_or_ps(a, b); }
INL v8 v8_blend(v8 a, v8 b, v8 mask) { return _mm256_blendv_ps(a, b, mask); }   /* mask ? b : a */
INL int v8_mask(v8 a) { return _mm256_movemask_ps(a); }
INL v8 v8_low4(v8 a, v8 hi) { return _mm256_blend_ps(a, hi, 0xF0); }       /* lanes 4..7 from hi */
INL v8 v8_load4(const float* p) { return _mm256_insertf128_ps(_mm256_setzero_ps(), _mm_loadu_ps(p), 0); }
INL v8 v8_rev(v8 a) { return _mm256_permutevar8x32_ps(a, _mm256_setr_epi32(7, 6, 5, 4, 3, 2, 1, 0)); }
INL v8 v8_even(const float* p) {                                           /* p[0], p[2] .. p[14] */
    const v8 t = _mm256_shuffle_ps(_mm256_loadu_ps(p), _mm256_loadu_ps(p + 8), 0x88);
    return _mm256_castpd_ps(_mm256_permute4x64_pd(_mm256_castps_pd(t), 0xD8));
}
INL void v8_store_zip(float* p, v8 a, v8 b) {                              /* a0 b0 a1 b1 .. */
    const v8 l = _mm256_unpacklo_ps(a, b), h = _mm256_unpackhi_ps(a, b);
    _mm256_storeu_ps(p, _mm256_permute2f128_ps(l, h, 0x20)); _mm256_storeu_ps(p + 8, _mm256_permute2f128_ps(l, h, 0x31));
}
INL void v8_transpose(v8* r) {
    const v8 a0 = _mm256_unpacklo_ps(r[0], r[1]), a1 = _mm256_unpackhi_ps(r[0], r[1]), a2 = _mm256_unpacklo_ps(r[2], r[3]), a3 = _mm256_unpackhi_ps(r[2], r[3]);
    const v8 a4 = _mm256_unpacklo_ps(r[4], r[5]), a5 = _mm256_unpackhi_ps(r[4], r[5]), a6 = _mm256_unpacklo_ps(r[6], r[7]), a7 = _mm256_unpackhi_ps(r[6], r[7]);
    const v8 b0 = _mm256_shuffle_ps(a0, a2, 0x44), b1 = _mm256_shuffle_ps(a0, a2, 0xEE), b2 = _mm256_shuffle_ps(a1, a3, 0x44), b3 = _mm256_shuffle_ps(a1, a3, 0xEE);
    const v8 b4 = _mm256_shuffle_ps(a4, a6, 0x44), b5 = _mm256_shuffle_ps(a4, a6, 0xEE), b6 = _mm256_shuffle_ps(a5, a7, 0x44), b7 = _mm256_shuffle_ps(a5, a7, 0xEE);
    r[0] = _mm256_permute2f128_ps(b0, b4, 0x20); r[1] = _mm256_permute2f128_ps(b1, b5, 0x20);
    r[2] = _mm256_permute2f128_ps(b2, b6, 0x20); r[3] = _mm256_permute2f128_ps(b3, b7, 0x20);
    r[4] = _mm256_permute2f128_ps(b0, b4, 0x31); r[5] = _mm256_permute2f128_ps(b1, b5, 0x31);
    r[6] = _mm256_permute2f128_ps(b2, b6, 0x31); r[7] = _mm256_permute2f128_ps(b3, b7, 0x31);
}
INL v4 v8_fold(v8 a) { return _mm_add_ps(_mm256_castps256_ps128(a), _mm256_extractf128_ps(a, 1)); }
INL v4 v8_foldmin(v8 a) { return _mm_min_ps(_mm256_castps256_ps128(a), _mm256_extractf128_ps(a, 1)); }

INL i8 i8_load(const int* p) { return _mm256_loadu_si256((const __m256i*)p); }
INL void i8_store(int* p, i8 a) { _mm256_storeu_si256((__m256i*)p, a); }
INL i8 i8_set1(int a) { return _mm256_set1_epi32(a); }
INL i8 i8_add(i8 a, i8 b) { return _mm256_add_epi32(a, b); }
INL i8 i8_sub(i8 a, i8 b) { return _mm256_sub_epi32(a, b); }
INL i8 i8_max0(i8 a) { return _mm256_max_epi32(a, _mm256_setzero_si256()); }
INL v8 i8_eq(i8 a, i8 b) { return _mm256_castsi256_ps(_mm256_cmpeq_epi32(a, b)); }
INL v8 i8_gt(i8 a, i8 b) { return _mm256_castsi256_ps(_mm256_cmpgt_epi32(a, b)); }
INL i8 v8_trunc(v8 a) { return _mm256_cvttps_epi32(a); }
INL v8 i8_float(i8 a) { return _mm256_cvtepi32_ps(a); }
INL v8 v8_gather(const float* t, i8 i) { return _mm256_i32gather_ps(t, i, 4); }
INL v8 v8_lut(const float* t, i8 i) { return _mm256_permutevar8x32_ps(_mm256_loadu_ps(t), i); }   /* t[8], i in 0..7 */
INL v8 v8_lut16(const float* t, i8 i) { return _mm256_blendv_ps(v8_lut(t, i), v8_lut(t + 8, i), _mm256_castsi256_ps(_mm256_slli_epi32(i, 28))); }   /* t[16] */
INL v8 v8_exponent(v8 a) { return _mm256_cvtepi32_ps(_mm256_sub_epi32(_mm256_srli_epi32(_mm256_castps_si256(a), 23), _mm256_set1_epi32(127))); }
INL v8 v8_mantissa(v8 a) { return _mm256_castsi256_ps(_mm256_or_si256(_mm256_and_si256(_mm256_castps_si256(a), _mm256_set1_epi32(0x7fffff)), _mm256_set1_epi32(0x3f800000))); }
INL v8 v8_power(i8 e) { return _mm256_castsi256_ps(_mm256_slli_epi32(e, 23)); }                    /* 2^(e - 127) */
INL v8 v8_from_u16(const uint16_t* p) { return _mm256_cvtepi32_ps(_mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i*)p))); }
INL v8 v8_from_s16(const int16_t* p) { return _mm256_cvtepi32_ps(_mm256_cvtepi16_epi32(_mm_loadu_si128((const __m128i*)p))); }

INL v4 v4_fma(v4 a, v4 b, v4 c) { return _mm_fmadd_ps(a, b, c); }
INL v4 v4_fms(v4 a, v4 b, v4 c) { return _mm_fmsub_ps(a, b, c); }
INL v4 v4_gather_trunc(const float* t, v4 a, int* store) {
    const __m128i q = _mm_cvttps_epi32(a);
    if (store) _mm_storeu_si128((__m128i*)store, q);
    return _mm_i32gather_ps(t, q, 4);
}

typedef __m256i row;
INL row row_zero(void) { return _mm256_setzero_si256(); }
INL row row_load(const uint16_t* p) { return _mm256_load_si256((const __m256i*)p); }
INL void row_store(uint16_t* p, row a) { _mm256_storeu_si256((__m256i*)p, a); }
INL row row_add(row a, row b) { return _mm256_add_epi16(a, b); }
#define LXA_X86 1
#define LXA_SIMD 1

#elif defined(LXA_ISA_SSE2)
/* ------------------------------------------------------------------------------------------------ SSE2 */
#include <emmintrin.h>
typedef __m128 v4;
typedef struct { __m128 a, b; } v8;
typedef struct { __m128i a, b; } i8;
#define P2(op) const v8 r = {op(x.a, y.a), op(x.b, y.b)}; return r
INL v8 v8_load(const float* p) { const v8 r = {_mm_loadu_ps(p), _mm_loadu_ps(p + 4)}; return r; }
INL void v8_store(float* p, v8 x) { _mm_storeu_ps(p, x.a); _mm_storeu_ps(p + 4, x.b); }
INL v8 v8_set1(float a) { const v8 r = {_mm_set1_ps(a), _mm_set1_ps(a)}; return r; }
INL v8 v8_zero(void) { const v8 r = {_mm_setzero_ps(), _mm_setzero_ps()}; return r; }
INL v8 v8_add(v8 x, v8 y) { P2(_mm_add_ps); }
INL v8 v8_sub(v8 x, v8 y) { P2(_mm_sub_ps); }
INL v8 v8_mul(v8 x, v8 y) { P2(_mm_mul_ps); }
INL v8 v8_div(v8 x, v8 y) { P2(_mm_div_ps); }
INL v8 v8_min(v8 x, v8 y) { P2(_mm_min_ps); }
INL v8 v8_max(v8 x, v8 y) { P2(_mm_max_ps); }
INL v8 v8_sqrt(v8 x) { const v8 r = {_mm_sqrt_ps(x.a), _mm_sqrt_ps(x.b)}; return r; }
INL v4 v4_fma(v4 a, v4 b, v4 c) { return _mm_add_ps(_mm_mul_ps(a, b), c); }
INL v4 v4_fms(v4 a, v4 b, v4 c) { return _mm_sub_ps(_mm_mul_ps(a, b), c); }
INL v8 v8_fma(v8 x, v8 y, v8 z) { const v8 r = {v4_fma(x.a, y.a, z.a), v4_fma(x.b, y.b, z.b)}; return r; }
INL v8 v8_fms(v8 x, v8 y, v8 z) { const v8 r = {v4_fms(x.a, y.a, z.a), v4_fms(x.b, y.b, z.b)}; return r; }
INL v8 v8_eq(v8 x, v8 y) { P2(_mm_cmpeq_ps); }
INL v8 v8_ge(v8 x, v8 y) { P2(_mm_cmpge_ps); }
INL v8 v8_lt(v8 x, v8 y) { P2(_mm_cmplt_ps); }
INL v8 v8_and(v8 x, v8 y) { P2(_mm_and_ps); }
INL v8 v8_or(v8 x, v8 y) { P2(_mm_or_ps); }
INL v8 v8_neg(v8 x) { const v8 y = v8_set1(-0.0f); P2(_mm_xor_ps); }
INL v8 v8_abs(v8 y) { const v8 x = v8_set1(-0.0f); P2(_mm_andnot_ps); }
INL v4 v4_blend(v4 a, v4 b, v4 m) {
    return _mm_or_ps(_mm_andnot_ps(m, a), _mm_and_ps(m, b));
}
INL v8 v8_blend(v8 x, v8 y, v8 m) { const v8 r = {v4_blend(x.a, y.a, m.a), v4_blend(x.b, y.b, m.b)}; return r; }
INL int v8_mask(v8 x) { return _mm_movemask_ps(x.a) | _mm_movemask_ps(x.b) << 4; }
INL v8 v8_low4(v8 x, v8 hi) { const v8 r = {x.a, hi.b}; return r; }
INL v8 v8_load4(const float* p) { const v8 r = {_mm_loadu_ps(p), _mm_setzero_ps()}; return r; }
INL v8 v8_rev(v8 x) { const v8 r = {_mm_shuffle_ps(x.b, x.b, 0x1B), _mm_shuffle_ps(x.a, x.a, 0x1B)}; return r; }
INL v8 v8_even(const float* p) {
    const v8 r = {_mm_shuffle_ps(_mm_loadu_ps(p), _mm_loadu_ps(p + 4), 0x88), _mm_shuffle_ps(_mm_loadu_ps(p + 8), _mm_loadu_ps(p + 12), 0x88)};
    return r;
}
INL void v8_store_zip(float* p, v8 x, v8 y) {
    _mm_storeu_ps(p, _mm_unpacklo_ps(x.a, y.a)); _mm_storeu_ps(p + 4, _mm_unpackhi_ps(x.a, y.a));
    _mm_storeu_ps(p + 8, _mm_unpacklo_ps(x.b, y.b)); _mm_storeu_ps(p + 12, _mm_unpackhi_ps(x.b, y.b));
}
INL void v8_transpose(v8* r) {
    __m128 a0 = r[0].a, a1 = r[1].a, a2 = r[2].a, a3 = r[3].a, b0 = r[0].b, b1 = r[1].b, b2 = r[2].b, b3 = r[3].b;
    __m128 c0 = r[4].a, c1 = r[5].a, c2 = r[6].a, c3 = r[7].a, d0 = r[4].b, d1 = r[5].b, d2 = r[6].b, d3 = r[7].b;
    _MM_TRANSPOSE4_PS(a0, a1, a2, a3); _MM_TRANSPOSE4_PS(b0, b1, b2, b3); _MM_TRANSPOSE4_PS(c0, c1, c2, c3); _MM_TRANSPOSE4_PS(d0, d1, d2, d3);
    r[0].a = a0; r[0].b = c0; r[1].a = a1; r[1].b = c1; r[2].a = a2; r[2].b = c2; r[3].a = a3; r[3].b = c3;
    r[4].a = b0; r[4].b = d0; r[5].a = b1; r[5].b = d1; r[6].a = b2; r[6].b = d2; r[7].a = b3; r[7].b = d3;
}
INL v4 v8_fold(v8 x) { return _mm_add_ps(x.a, x.b); }
INL v4 v8_foldmin(v8 x) { return _mm_min_ps(x.a, x.b); }

INL i8 i8_load(const int* p) { const i8 r = {_mm_loadu_si128((const __m128i*)p), _mm_loadu_si128((const __m128i*)(p + 4))}; return r; }
INL void i8_store(int* p, i8 x) { _mm_storeu_si128((__m128i*)p, x.a); _mm_storeu_si128((__m128i*)(p + 4), x.b); }
INL i8 i8_set1(int a) { const i8 r = {_mm_set1_epi32(a), _mm_set1_epi32(a)}; return r; }
INL i8 i8_add(i8 x, i8 y) { const i8 r = {_mm_add_epi32(x.a, y.a), _mm_add_epi32(x.b, y.b)}; return r; }
INL i8 i8_sub(i8 x, i8 y) { const i8 r = {_mm_sub_epi32(x.a, y.a), _mm_sub_epi32(x.b, y.b)}; return r; }
INL i8 i8_max0(i8 x) { const i8 r = {_mm_andnot_si128(_mm_srai_epi32(x.a, 31), x.a), _mm_andnot_si128(_mm_srai_epi32(x.b, 31), x.b)}; return r; }
INL v8 i8_eq(i8 x, i8 y) { const v8 r = {_mm_castsi128_ps(_mm_cmpeq_epi32(x.a, y.a)), _mm_castsi128_ps(_mm_cmpeq_epi32(x.b, y.b))}; return r; }
INL v8 i8_gt(i8 x, i8 y) { const v8 r = {_mm_castsi128_ps(_mm_cmpgt_epi32(x.a, y.a)), _mm_castsi128_ps(_mm_cmpgt_epi32(x.b, y.b))}; return r; }
INL i8 v8_trunc(v8 x) { const i8 r = {_mm_cvttps_epi32(x.a), _mm_cvttps_epi32(x.b)}; return r; }
INL v8 i8_float(i8 x) { const v8 r = {_mm_cvtepi32_ps(x.a), _mm_cvtepi32_ps(x.b)}; return r; }
INL v4 v4_gather(const float* t, __m128i q) {            /* scalar loads: SSE has no gather */
#if defined(__x86_64__) || defined(_M_X64)
    const uint64_t l = (uint64_t)_mm_cvtsi128_si64(q), h = (uint64_t)_mm_cvtsi128_si64(_mm_unpackhi_epi64(q, q));
    return _mm_movelh_ps(_mm_unpacklo_ps(_mm_load_ss(t + (uint32_t)l), _mm_load_ss(t + (l >> 32))), _mm_unpacklo_ps(_mm_load_ss(t + (uint32_t)h), _mm_load_ss(t + (h >> 32))));
#else
    int i[4];
    _mm_storeu_si128((__m128i*)i, q);
    return _mm_setr_ps(t[i[0]], t[i[1]], t[i[2]], t[i[3]]);
#endif
}
INL v8 v8_gather(const float* t, i8 x) { const v8 r = {v4_gather(t, x.a), v4_gather(t, x.b)}; return r; }
INL v4 v4_gather_trunc(const float* t, v4 a, int* store) {
    const __m128i q = _mm_cvttps_epi32(a);
    if (store) _mm_storeu_si128((__m128i*)store, q);
    return v4_gather(t, q);
}
INL v8 v8_lut(const float* t, i8 x) { return v8_gather(t, x); }
INL v8 v8_lut16(const float* t, i8 x) { return v8_gather(t, x); }
INL v4 v4_exponent(v4 a) { return _mm_cvtepi32_ps(_mm_sub_epi32(_mm_srli_epi32(_mm_castps_si128(a), 23), _mm_set1_epi32(127))); }
INL v4 v4_mantissa(v4 a) { return _mm_castsi128_ps(_mm_or_si128(_mm_and_si128(_mm_castps_si128(a), _mm_set1_epi32(0x7fffff)), _mm_set1_epi32(0x3f800000))); }
INL v8 v8_exponent(v8 x) { const v8 r = {v4_exponent(x.a), v4_exponent(x.b)}; return r; }
INL v8 v8_mantissa(v8 x) { const v8 r = {v4_mantissa(x.a), v4_mantissa(x.b)}; return r; }
INL v8 v8_power(i8 e) { const v8 r = {_mm_castsi128_ps(_mm_slli_epi32(e.a, 23)), _mm_castsi128_ps(_mm_slli_epi32(e.b, 23))}; return r; }
INL v8 v8_from_u16(const uint16_t* p) {
    const __m128i u = _mm_loadu_si128((const __m128i*)p), z = _mm_setzero_si128();
    const v8 r = {_mm_cvtepi32_ps(_mm_unpacklo_epi16(u, z)), _mm_cvtepi32_ps(_mm_unpackhi_epi16(u, z))};
    return r;
}
INL v8 v8_from_s16(const int16_t* p) {
    const __m128i u = _mm_loadu_si128((const __m128i*)p);
    const v8 r = {_mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpacklo_epi16(u, u), 16)), _mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpackhi_epi16(u, u), 16))};
    return r;
}
#undef P2

typedef struct { __m128i a, b; } row;
INL row row_zero(void) { const row r = {_mm_setzero_si128(), _mm_setzero_si128()}; return r; }
INL row row_load(const uint16_t* p) { const row r = {_mm_load_si128((const __m128i*)p), _mm_load_si128((const __m128i*)(p + 8))}; return r; }
INL void row_store(uint16_t* p, row x) { _mm_storeu_si128((__m128i*)p, x.a); _mm_storeu_si128((__m128i*)(p + 8), x.b); }
INL row row_add(row x, row y) { const row r = {_mm_add_epi16(x.a, y.a), _mm_add_epi16(x.b, y.b)}; return r; }
#define LXA_X86 1
#define LXA_SIMD 1

#elif defined(LXA_ISA_NEON)
/* ------------------------------------------------------------------------------------------------ NEON (AArch64) */
#include <arm_neon.h>
typedef float32x4_t v4;
typedef struct { float32x4_t a, b; } v8;
typedef struct { int32x4_t a, b; } i8;
#define P2(op) const v8 r = {op(x.a, y.a), op(x.b, y.b)}; return r
INL v8 v8_load(const float* p) { const v8 r = {vld1q_f32(p), vld1q_f32(p + 4)}; return r; }
INL void v8_store(float* p, v8 x) { vst1q_f32(p, x.a); vst1q_f32(p + 4, x.b); }
INL v8 v8_set1(float a) { const v8 r = {vdupq_n_f32(a), vdupq_n_f32(a)}; return r; }
INL v8 v8_zero(void) { return v8_set1(0.0f); }
INL v8 v8_add(v8 x, v8 y) { P2(vaddq_f32); }
INL v8 v8_sub(v8 x, v8 y) { P2(vsubq_f32); }
INL v8 v8_mul(v8 x, v8 y) { P2(vmulq_f32); }
INL v8 v8_div(v8 x, v8 y) { P2(vdivq_f32); }
INL v8 v8_min(v8 x, v8 y) { P2(vminq_f32); }
INL v8 v8_max(v8 x, v8 y) { P2(vmaxq_f32); }
INL v8 v8_sqrt(v8 x) { const v8 r = {vsqrtq_f32(x.a), vsqrtq_f32(x.b)}; return r; }
INL v4 v4_fma(v4 a, v4 b, v4 c) { return vfmaq_f32(c, a, b); }
INL v4 v4_fms(v4 a, v4 b, v4 c) { return vfmaq_f32(vnegq_f32(c), a, b); }
INL v8 v8_fma(v8 x, v8 y, v8 z) { const v8 r = {v4_fma(x.a, y.a, z.a), v4_fma(x.b, y.b, z.b)}; return r; }
INL v8 v8_fms(v8 x, v8 y, v8 z) { const v8 r = {v4_fms(x.a, y.a, z.a), v4_fms(x.b, y.b, z.b)}; return r; }
#define V4U(x) vreinterpretq_u32_f32(x)
#define V4F(x) vreinterpretq_f32_u32(x)
INL v8 v8_eq(v8 x, v8 y) { const v8 r = {V4F(vceqq_f32(x.a, y.a)), V4F(vceqq_f32(x.b, y.b))}; return r; }
INL v8 v8_ge(v8 x, v8 y) { const v8 r = {V4F(vcgeq_f32(x.a, y.a)), V4F(vcgeq_f32(x.b, y.b))}; return r; }
INL v8 v8_lt(v8 x, v8 y) { const v8 r = {V4F(vcltq_f32(x.a, y.a)), V4F(vcltq_f32(x.b, y.b))}; return r; }
INL v8 v8_and(v8 x, v8 y) { const v8 r = {V4F(vandq_u32(V4U(x.a), V4U(y.a))), V4F(vandq_u32(V4U(x.b), V4U(y.b)))}; return r; }
INL v8 v8_or(v8 x, v8 y) { const v8 r = {V4F(vorrq_u32(V4U(x.a), V4U(y.a))), V4F(vorrq_u32(V4U(x.b), V4U(y.b)))}; return r; }
INL v8 v8_neg(v8 x) { const v8 r = {vnegq_f32(x.a), vnegq_f32(x.b)}; return r; }
INL v8 v8_abs(v8 x) { const v8 r = {vabsq_f32(x.a), vabsq_f32(x.b)}; return r; }
INL v8 v8_blend(v8 x, v8 y, v8 m) { const v8 r = {vbslq_f32(V4U(m.a), y.a, x.a), vbslq_f32(V4U(m.b), y.b, x.b)}; return r; }
INL int v8_mask(v8 x) {
    static const uint16_t bit[8] = {1, 2, 4, 8, 16, 32, 64, 128};
    return vaddvq_u16(vandq_u16(vcombine_u16(vmovn_u32(V4U(x.a)), vmovn_u32(V4U(x.b))), vld1q_u16(bit)));
}
INL v8 v8_low4(v8 x, v8 hi) { const v8 r = {x.a, hi.b}; return r; }
INL v8 v8_load4(const float* p) { const v8 r = {vld1q_f32(p), vdupq_n_f32(0.0f)}; return r; }
INL v4 v4_rev(v4 a) { a = vrev64q_f32(a); return vextq_f32(a, a, 2); }
INL v8 v8_rev(v8 x) { const v8 r = {v4_rev(x.b), v4_rev(x.a)}; return r; }
INL v8 v8_even(const float* p) { const v8 r = {vuzp1q_f32(vld1q_f32(p), vld1q_f32(p + 4)), vuzp1q_f32(vld1q_f32(p + 8), vld1q_f32(p + 12))}; return r; }
INL void v8_store_zip(float* p, v8 x, v8 y) {
    vst1q_f32(p, vzip1q_f32(x.a, y.a)); vst1q_f32(p + 4, vzip2q_f32(x.a, y.a));
    vst1q_f32(p + 8, vzip1q_f32(x.b, y.b)); vst1q_f32(p + 12, vzip2q_f32(x.b, y.b));
}
INL void v4_transpose(v4* a, v4* b, v4* c, v4* d) {
    const float32x4x2_t p = vtrnq_f32(*a, *b), q = vtrnq_f32(*c, *d);
    *a = vcombine_f32(vget_low_f32(p.val[0]), vget_low_f32(q.val[0])); *b = vcombine_f32(vget_low_f32(p.val[1]), vget_low_f32(q.val[1]));
    *c = vcombine_f32(vget_high_f32(p.val[0]), vget_high_f32(q.val[0])); *d = vcombine_f32(vget_high_f32(p.val[1]), vget_high_f32(q.val[1]));
}
INL void v8_transpose(v8* r) {
    v4_transpose(&r[0].a, &r[1].a, &r[2].a, &r[3].a); v4_transpose(&r[4].b, &r[5].b, &r[6].b, &r[7].b);
    v4_transpose(&r[0].b, &r[1].b, &r[2].b, &r[3].b); v4_transpose(&r[4].a, &r[5].a, &r[6].a, &r[7].a);
    for (int k = 0; k < 4; ++k) { const v4 t = r[k].b; r[k].b = r[k + 4].a; r[k + 4].a = t; }
}
INL v4 v8_fold(v8 x) { return vaddq_f32(x.a, x.b); }
INL v4 v8_foldmin(v8 x) { return vminq_f32(x.a, x.b); }

INL i8 i8_load(const int* p) { const i8 r = {vld1q_s32(p), vld1q_s32(p + 4)}; return r; }
INL void i8_store(int* p, i8 x) { vst1q_s32(p, x.a); vst1q_s32(p + 4, x.b); }
INL i8 i8_set1(int a) { const i8 r = {vdupq_n_s32(a), vdupq_n_s32(a)}; return r; }
INL i8 i8_add(i8 x, i8 y) { const i8 r = {vaddq_s32(x.a, y.a), vaddq_s32(x.b, y.b)}; return r; }
INL i8 i8_sub(i8 x, i8 y) { const i8 r = {vsubq_s32(x.a, y.a), vsubq_s32(x.b, y.b)}; return r; }
INL i8 i8_max0(i8 x) { const int32x4_t z = vdupq_n_s32(0); const i8 r = {vmaxq_s32(x.a, z), vmaxq_s32(x.b, z)}; return r; }
INL v8 i8_eq(i8 x, i8 y) { const v8 r = {V4F(vceqq_s32(x.a, y.a)), V4F(vceqq_s32(x.b, y.b))}; return r; }
INL v8 i8_gt(i8 x, i8 y) { const v8 r = {V4F(vcgtq_s32(x.a, y.a)), V4F(vcgtq_s32(x.b, y.b))}; return r; }
INL i8 v8_trunc(v8 x) { const i8 r = {vcvtq_s32_f32(x.a), vcvtq_s32_f32(x.b)}; return r; }
INL v8 i8_float(i8 x) { const v8 r = {vcvtq_f32_s32(x.a), vcvtq_f32_s32(x.b)}; return r; }
INL v4 v4_gather(const float* t, int32x4_t q) {
    const uint64x2_t u = vreinterpretq_u64_s32(q);
    const uint64_t l = vgetq_lane_u64(u, 0), h = vgetq_lane_u64(u, 1);
    v4 r = vld1q_dup_f32(t + (uint32_t)l);
    r = vld1q_lane_f32(t + (l >> 32), r, 1); r = vld1q_lane_f32(t + (uint32_t)h, r, 2); return vld1q_lane_f32(t + (h >> 32), r, 3);
}
INL v8 v8_gather(const float* t, i8 x) { const v8 r = {v4_gather(t, x.a), v4_gather(t, x.b)}; return r; }
INL v4 v4_gather_trunc(const float* t, v4 a, int* store) {
    const int32x4_t q = vcvtq_s32_f32(a);
    if (store) vst1q_s32(store, q);
    return v4_gather(t, q);
}
INL v8 v8_lut(const float* t, i8 x) {
    const uint8x16x2_t tab = {{vreinterpretq_u8_f32(vld1q_f32(t)), vreinterpretq_u8_f32(vld1q_f32(t + 4))}};
    const int32x4_t add = vdupq_n_s32(0x03020100);
    const v8 r = {vreinterpretq_f32_u8(vqtbl2q_u8(tab, vreinterpretq_u8_s32(vmlaq_n_s32(add, x.a, 0x04040404)))),
                  vreinterpretq_f32_u8(vqtbl2q_u8(tab, vreinterpretq_u8_s32(vmlaq_n_s32(add, x.b, 0x04040404))))};
    return r;
}
INL v8 v8_lut16(const float* t, i8 x) {
    const uint8x16x4_t tab = {{vreinterpretq_u8_f32(vld1q_f32(t)), vreinterpretq_u8_f32(vld1q_f32(t + 4)), vreinterpretq_u8_f32(vld1q_f32(t + 8)), vreinterpretq_u8_f32(vld1q_f32(t + 12))}};
    const int32x4_t add = vdupq_n_s32(0x03020100);
    const v8 r = {vreinterpretq_f32_u8(vqtbl4q_u8(tab, vreinterpretq_u8_s32(vmlaq_n_s32(add, x.a, 0x04040404)))),
                  vreinterpretq_f32_u8(vqtbl4q_u8(tab, vreinterpretq_u8_s32(vmlaq_n_s32(add, x.b, 0x04040404))))};
    return r;
}
INL v4 v4_exponent(v4 a) { return vcvtq_f32_s32(vsubq_s32(vreinterpretq_s32_u32(vshrq_n_u32(V4U(a), 23)), vdupq_n_s32(127))); }
INL v4 v4_mantissa(v4 a) { return V4F(vorrq_u32(vandq_u32(V4U(a), vdupq_n_u32(0x7fffff)), vdupq_n_u32(0x3f800000))); }
INL v8 v8_exponent(v8 x) { const v8 r = {v4_exponent(x.a), v4_exponent(x.b)}; return r; }
INL v8 v8_mantissa(v8 x) { const v8 r = {v4_mantissa(x.a), v4_mantissa(x.b)}; return r; }
INL v8 v8_power(i8 e) { const v8 r = {vreinterpretq_f32_s32(vshlq_n_s32(e.a, 23)), vreinterpretq_f32_s32(vshlq_n_s32(e.b, 23))}; return r; }
INL v8 v8_from_u16(const uint16_t* p) { const uint16x8_t u = vld1q_u16(p); const v8 r = {vcvtq_f32_u32(vmovl_u16(vget_low_u16(u))), vcvtq_f32_u32(vmovl_u16(vget_high_u16(u)))}; return r; }
INL v8 v8_from_s16(const int16_t* p) { const int16x8_t u = vld1q_s16(p); const v8 r = {vcvtq_f32_s32(vmovl_s16(vget_low_s16(u))), vcvtq_f32_s32(vmovl_s16(vget_high_s16(u)))}; return r; }
#undef P2

typedef struct { uint16x8_t a, b; } row;
INL row row_zero(void) { const row r = {vdupq_n_u16(0), vdupq_n_u16(0)}; return r; }
INL row row_load(const uint16_t* p) { const row r = {vld1q_u16(p), vld1q_u16(p + 8)}; return r; }
INL void row_store(uint16_t* p, row x) { vst1q_u16(p, x.a); vst1q_u16(p + 8, x.b); }
INL row row_add(row x, row y) { const row r = {vaddq_u16(x.a, y.a), vaddq_u16(x.b, y.b)}; return r; }
#define LXA_SIMD 1

#else
/* ------------------------------------------------------------------------------------------------ plain C */
typedef struct { float f[4]; } v4;
typedef struct { float f[8]; } v8;       /* masks: 1 or 0 per lane */
typedef struct { int i[8]; } i8;
#define L8 for (int k = 0; k < 8; ++k)
#define E8(expr) v8 r; L8 r.f[k] = (expr); return r
#define I8(expr) i8 r; L8 r.i[k] = (expr); return r
INL v8 v8_load(const float* p) { E8(p[k]); }
INL void v8_store(float* p, v8 x) { L8 p[k] = x.f[k]; }
INL v8 v8_set1(float a) { E8(a); }
INL v8 v8_zero(void) { E8(0.0f); }
INL v8 v8_add(v8 x, v8 y) { E8(x.f[k] + y.f[k]); }
INL v8 v8_sub(v8 x, v8 y) { E8(x.f[k] - y.f[k]); }
INL v8 v8_mul(v8 x, v8 y) { E8(x.f[k] * y.f[k]); }
INL v8 v8_div(v8 x, v8 y) { E8(x.f[k] / y.f[k]); }
INL v8 v8_min(v8 x, v8 y) { E8(x.f[k] < y.f[k] ? x.f[k] : y.f[k]); }
INL v8 v8_max(v8 x, v8 y) { E8(x.f[k] > y.f[k] ? x.f[k] : y.f[k]); }
INL v8 v8_sqrt(v8 x) { E8(sqrtf(x.f[k])); }
INL v8 v8_fma(v8 x, v8 y, v8 z) { E8(x.f[k] * y.f[k] + z.f[k]); }
INL v8 v8_fms(v8 x, v8 y, v8 z) { E8(x.f[k] * y.f[k] - z.f[k]); }
INL v8 v8_eq(v8 x, v8 y) { E8(x.f[k] == y.f[k] ? 1.0f : 0.0f); }
INL v8 v8_ge(v8 x, v8 y) { E8(x.f[k] >= y.f[k] ? 1.0f : 0.0f); }
INL v8 v8_lt(v8 x, v8 y) { E8(x.f[k] < y.f[k] ? 1.0f : 0.0f); }
INL v8 v8_and(v8 x, v8 y) { E8(x.f[k] != 0 && y.f[k] != 0 ? 1.0f : 0.0f); }
INL v8 v8_or(v8 x, v8 y) { E8(x.f[k] != 0 || y.f[k] != 0 ? 1.0f : 0.0f); }
INL v8 v8_neg(v8 x) { E8(-x.f[k]); }
INL v8 v8_abs(v8 x) { E8(fabsf(x.f[k])); }
INL v8 v8_blend(v8 x, v8 y, v8 m) { E8(m.f[k] != 0 ? y.f[k] : x.f[k]); }
INL int v8_mask(v8 x) { int m = 0; L8 m |= (x.f[k] != 0) << k; return m; }
INL v8 v8_low4(v8 x, v8 hi) { E8(k < 4 ? x.f[k] : hi.f[k]); }
INL v8 v8_load4(const float* p) { E8(k < 4 ? p[k] : 0.0f); }
INL v8 v8_rev(v8 x) { E8(x.f[7 - k]); }
INL v8 v8_even(const float* p) { E8(p[2 * k]); }
INL void v8_store_zip(float* p, v8 x, v8 y) { L8 { p[2 * k] = x.f[k]; p[2 * k + 1] = y.f[k]; } }
INL void v8_transpose(v8* r) { for (int i = 0; i < 8; ++i) for (int j = i + 1; j < 8; ++j) { const float t = r[i].f[j]; r[i].f[j] = r[j].f[i]; r[j].f[i] = t; } }
INL v4 v8_fold(v8 x) { v4 r; for (int k = 0; k < 4; ++k) r.f[k] = x.f[k] + x.f[k + 4]; return r; }
INL v4 v8_foldmin(v8 x) { v4 r; for (int k = 0; k < 4; ++k) r.f[k] = x.f[k] < x.f[k + 4] ? x.f[k] : x.f[k + 4]; return r; }
INL i8 i8_load(const int* p) { I8(p[k]); }
INL void i8_store(int* p, i8 x) { L8 p[k] = x.i[k]; }
INL i8 i8_set1(int a) { I8(a); }
INL i8 i8_add(i8 x, i8 y) { I8(x.i[k] + y.i[k]); }
INL i8 i8_sub(i8 x, i8 y) { I8(x.i[k] - y.i[k]); }
INL i8 i8_max0(i8 x) { I8(x.i[k] > 0 ? x.i[k] : 0); }
INL v8 i8_eq(i8 x, i8 y) { E8(x.i[k] == y.i[k] ? 1.0f : 0.0f); }
INL v8 i8_gt(i8 x, i8 y) { E8(x.i[k] > y.i[k] ? 1.0f : 0.0f); }
INL i8 v8_trunc(v8 x) { I8((int)x.f[k]); }
INL v8 i8_float(i8 x) { E8((float)x.i[k]); }
INL v8 v8_gather(const float* t, i8 x) { E8(t[x.i[k]]); }
INL v8 v8_lut(const float* t, i8 x) { E8(t[x.i[k]]); }
INL v8 v8_lut16(const float* t, i8 x) { E8(t[x.i[k]]); }
INL v8 v8_exponent(v8 x) { v8 r; L8 { union { float f; uint32_t u; } w; w.f = x.f[k]; r.f[k] = (float)((int)(w.u >> 23) - 127); } return r; }
INL v8 v8_mantissa(v8 x) { v8 r; L8 { union { float f; uint32_t u; } w; w.f = x.f[k]; w.u = (w.u & 0x7fffff) | 0x3f800000; r.f[k] = w.f; } return r; }
INL v8 v8_power(i8 e) { v8 r; L8 { union { float f; uint32_t u; } w; w.u = (uint32_t)e.i[k] << 23; r.f[k] = w.f; } return r; }
INL v8 v8_from_u16(const uint16_t* p) { E8((float)p[k]); }
INL v8 v8_from_s16(const int16_t* p) { E8((float)p[k]); }
INL v4 v4_fma(v4 a, v4 b, v4 c) { v4 r; for (int k = 0; k < 4; ++k) r.f[k] = a.f[k] * b.f[k] + c.f[k]; return r; }
INL v4 v4_fms(v4 a, v4 b, v4 c) { v4 r; for (int k = 0; k < 4; ++k) r.f[k] = a.f[k] * b.f[k] - c.f[k]; return r; }
INL v4 v4_gather_trunc(const float* t, v4 a, int* store) {
    v4 r;
    for (int k = 0; k < 4; ++k) { const int q = (int)a.f[k]; r.f[k] = t[q]; if (store) store[k] = q; }
    return r;
}
typedef struct { uint16_t u[16]; } row;
INL row row_zero(void) { row r; memset(&r, 0, sizeof r); return r; }
INL row row_load(const uint16_t* p) { row r; memcpy(&r, p, sizeof r); return r; }
INL void row_store(uint16_t* p, row x) { memcpy(p, &x, sizeof x); }
INL row row_add(row x, row y) { row r; for (int k = 0; k < 16; ++k) r.u[k] = (uint16_t)(x.u[k] + y.u[k]); return r; }
#undef L8
#undef E8
#undef I8
#endif

/* ------------------------------------------------------------------------------------------------ built on the above */
#if defined(LXA_X86)
INL v4 v4_load(const float* p) { return _mm_loadu_ps(p); }
INL v4 v4_set1(float a) { return _mm_set1_ps(a); }
INL v4 v4_abs(v4 a) { return _mm_andnot_ps(_mm_set1_ps(-0.0f), a); }
INL float v4_sum02(v4 a) { a = _mm_add_ps(a, _mm_movehl_ps(a, a)); return _mm_cvtss_f32(_mm_add_ss(a, _mm_shuffle_ps(a, a, 1))); }      /* (0 + 2) + (1 + 3) */
INL float v4_sum01(v4 a) { a = _mm_add_ps(a, _mm_shuffle_ps(a, a, 0xB1)); return _mm_cvtss_f32(_mm_add_ss(a, _mm_movehl_ps(a, a))); }   /* (0 + 1) + (2 + 3) */
INL float v4_hmin(v4 a) { a = _mm_min_ps(a, _mm_movehl_ps(a, a)); return _mm_cvtss_f32(_mm_min_ss(a, _mm_shuffle_ps(a, a, 1))); }
#elif defined(LXA_ISA_NEON)
INL v4 v4_load(const float* p) { return vld1q_f32(p); }
INL v4 v4_set1(float a) { return vdupq_n_f32(a); }
INL v4 v4_abs(v4 a) { return vabsq_f32(a); }
INL float v4_sum02(v4 a) { const float32x2_t s = vadd_f32(vget_low_f32(a), vget_high_f32(a)); return vaddv_f32(s); }
INL float v4_sum01(v4 a) { return vaddvq_f32(a); }
INL float v4_hmin(v4 a) { return vminvq_f32(a); }
#else
INL v4 v4_load(const float* p) { v4 r; memcpy(&r, p, sizeof r); return r; }
INL v4 v4_set1(float a) { const v4 r = {{a, a, a, a}}; return r; }
INL v4 v4_abs(v4 a) { for (int k = 0; k < 4; ++k) a.f[k] = fabsf(a.f[k]); return a; }
INL float v4_sum02(v4 a) { return (a.f[0] + a.f[2]) + (a.f[1] + a.f[3]); }
INL float v4_sum01(v4 a) { return (a.f[0] + a.f[1]) + (a.f[2] + a.f[3]); }
INL float v4_hmin(v4 a) { const float x = a.f[0] < a.f[2] ? a.f[0] : a.f[2], y = a.f[1] < a.f[3] ? a.f[1] : a.f[3]; return x < y ? x : y; }
#endif
INL float v8_sum(v8 a) { return v4_sum02(v8_fold(a)); }
INL float v8_hmin(v8 a) { return v4_hmin(v8_foldmin(a)); }

INL v8 v8_log2(v8 v) {                        /* error < 1e-4 */
    const v8 m = v8_mantissa(v);
    v8 r = v8_set1(-0.025123203f);
    r = v8_fma(r, m, v8_set1(0.270037457f)); r = v8_fma(r, m, v8_set1(-1.247962495f)); r = v8_fma(r, m, v8_set1(3.249466561f));
    r = v8_fma(r, m, v8_set1(-5.301709108f)); r = v8_fma(r, m, v8_set1(6.089895762f)); r = v8_fma(r, m, v8_set1(-3.034602850f));
    return v8_add(r, v8_exponent(v));
}

INL float fast_log2(float v) {
    union { float f; uint32_t u; } w;
    w.f = v;
    const int e = (int)(w.u >> 23) - 127;
    w.u = (w.u & 0x7fffff) | 0x3f800000;
    const float m = w.f;
    return (float)e + -3.034602850f + m * (6.089895762f + m * (-5.301709108f + m * (3.249466561f + m * (-1.247962495f + m * (0.270037457f + m * (-0.025123203f))))));
}
INL int ifloor(float v) { const int i = (int)v; return i - ((float)i > v); }
INL int iceil(float v) { const int i = (int)v; return i + ((float)i < v); }
INL float fast_exp2(float v) {                /* relative error < 1e-6 */
    if (v < -126) return 0;
    const int f = ifloor(v);
    const float m = v - (float)f;
    union { uint32_t u; float f; } w;
    w.u = (uint32_t)(f + 127) << 23;
    return w.f * (1.000000003f + m * (0.693146929f + m * (0.240230502f + m * (0.055480426f + m * (0.009684580f + m * (0.001238782f + m * (0.000218775f)))))));
}
INL v8 v8_exp2(v8 v) {                        /* -126 .. 126, relative error < 1e-6 */
    const v8 w = v8_add(v, v8_set1(127));
    const i8 e = v8_trunc(w);
    const v8 m = v8_sub(w, i8_float(e));
    v8 r = v8_set1(0.000218775f);
    r = v8_fma(r, m, v8_set1(0.001238782f)); r = v8_fma(r, m, v8_set1(0.009684580f)); r = v8_fma(r, m, v8_set1(0.055480426f));
    r = v8_fma(r, m, v8_set1(0.240230502f)); r = v8_fma(r, m, v8_set1(0.693146929f)); r = v8_fma(r, m, v8_set1(1.000000003f));
    return v8_mul(r, v8_power(e));
}
#endif
