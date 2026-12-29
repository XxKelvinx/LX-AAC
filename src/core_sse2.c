/* SPDX-License-Identifier: MIT */
/* Encoder core for x86 with SSE2 (every x86-64 CPU). */
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define LXA_ISA_SSE2 1
#define LXA_CORE lxa_core_sse2
#define LXA_NAME "SSE2"
#include "core/core.inc"
#else
typedef int lxa_no_sse2;
#endif
