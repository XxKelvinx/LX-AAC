/* SPDX-License-Identifier: MIT */
/* Encoder core for x86 with AVX2 and FMA. Compile with -mavx2 -mfma (MSVC: /arch:AVX2). */
#if defined(__AVX2__) && (defined(__FMA__) || defined(_MSC_VER))
#define LXA_ISA_AVX2 1
#define LXA_CORE lxa_core_avx2
#define LXA_NAME "AVX2"
#include "core/core.inc"
#else
typedef int lxa_no_avx2;
#endif
