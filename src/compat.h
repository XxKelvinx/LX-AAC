/* SPDX-License-Identifier: MIT */
/* What differs between compilers. */
#ifndef LXAAC_COMPAT_H
#define LXAAC_COMPAT_H
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define INL static __forceinline
#define NOINL __declspec(noinline)
#define LXA_ALIGN(n) __declspec(align(n))
static __forceinline int lxa_ctz(unsigned v) { unsigned long i; _BitScanForward(&i, v); return (int)i; }
#else
#define INL static inline __attribute__((always_inline, unused))
#define NOINL __attribute__((noinline))
#define LXA_ALIGN(n) __attribute__((aligned(n)))
INL int lxa_ctz(unsigned v) { return __builtin_ctz(v); }
#endif
#endif
