/* SPDX-License-Identifier: MIT */
/* Encoder core for 64-bit ARM (NEON is always there). */
#if defined(__aarch64__) || defined(_M_ARM64)
#define LXA_ISA_NEON 1
#define LXA_CORE lxa_core_neon
#define LXA_NAME "NEON"
#include "core/core.inc"
#else
typedef int lxa_no_neon;
#endif
