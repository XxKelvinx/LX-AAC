/* SPDX-License-Identifier: MIT */
/* The encoder core. Included once per instruction set by core_*.c, which define LXA_ISA_* and LXA_CORE. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../internal.h"
#include "simd.h"

#include "mdct.h"
#include "huffman.h"
#include "fear.h"
#include "psy.h"
#include "quant.h"
#include "bitstream.h"
#include "stereo.h"
#include "tns.h"
#include "noise.h"
#include "analysis.h"

static void core_init(void) {
    mdct_init(); huffman_init(); fear_init(); quant_init(); tns_init();
}

const lxa_core LXA_CORE = {LXA_NAME, core_init, attack_energy, attack_window, analyse, frame_bits, write_element, plan_costs, plan_groups, from_s16};
