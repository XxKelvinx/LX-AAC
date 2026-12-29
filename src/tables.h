/* SPDX-License-Identifier: MIT */
/* Fixed tables of AAC-LC (ISO/IEC 14496-3): sample rates and scalefactor bands. */
#ifndef LXAAC_TABLES_H
#define LXAAC_TABLES_H
#include <stdint.h>

static const int lxa_rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};

static const int16_t lxa_sfb96L[] = {0,4,8,12,16,20,24,28,32,36,40,44,48,52,56,64,72,80,88,96,108,120,132,144,156,172,
    188,212,240,276,320,384,448,512,576,640,704,768,832,896,960,1024};
static const int16_t lxa_sfb96S[] = {0,4,8,12,16,20,24,32,40,48,64,92,128};
static const int16_t lxa_sfb64L[] = {0,4,8,12,16,20,24,28,32,36,40,44,48,52,56,64,72,80,88,100,112,124,140,156,172,192,
    216,240,268,304,344,384,424,464,504,544,584,624,664,704,744,784,824,864,904,944,984,1024};
static const int16_t lxa_sfb48L[] = {0,4,8,12,16,20,24,28,32,36,40,48,56,64,72,80,88,96,108,120,132,144,160,176,196,216,
    240,264,292,320,352,384,416,448,480,512,544,576,608,640,672,704,736,768,800,832,864,896,928,1024};
static const int16_t lxa_sfb48S[] = {0,4,8,12,16,20,28,36,44,56,68,80,96,112,128};
static const int16_t lxa_sfb32L[] = {0,4,8,12,16,20,24,28,32,36,40,48,56,64,72,80,88,96,108,120,132,144,160,176,196,216,
    240,264,292,320,352,384,416,448,480,512,544,576,608,640,672,704,736,768,800,832,864,896,928,960,992,1024};
static const int16_t lxa_sfb24L[] = {0,4,8,12,16,20,24,28,32,36,40,44,52,60,68,76,84,92,100,108,116,124,136,148,160,172,
    188,204,220,240,260,284,308,336,364,396,432,468,508,552,600,652,704,768,832,896,960,1024};
static const int16_t lxa_sfb24S[] = {0,4,8,12,16,20,24,28,36,44,52,64,76,92,108,128};
static const int16_t lxa_sfb16L[] = {0,8,16,24,32,40,48,56,64,72,80,88,100,112,124,136,148,160,172,184,196,212,228,244,
    260,280,300,320,344,368,396,424,456,492,532,572,616,664,716,772,832,896,960,1024};
static const int16_t lxa_sfb16S[] = {0,4,8,12,16,20,24,28,32,40,48,60,72,88,108,128};
static const int16_t lxa_sfb8L[]  = {0,12,24,36,48,60,72,84,96,108,120,132,144,156,172,188,204,220,236,252,268,288,308,
    328,348,372,396,420,448,476,508,544,580,620,664,712,764,820,880,944,1024};
static const int16_t lxa_sfb8S[]  = {0,4,8,12,16,20,24,28,36,44,52,60,72,88,108,128};

typedef struct { const int16_t* lon; int nlong; const int16_t* sh; int nshort; } sfb_table;

static const int lxa_tns_max_bands[13] = {31, 31, 34, 40, 42, 51, 46, 46, 42, 42, 42, 39, 39};   /* long blocks */

static inline sfb_table lxa_sfb(int sri) {
    sfb_table t;
    switch (sri) {
    case 0: case 1: t.lon = lxa_sfb96L; t.nlong = 41; t.sh = lxa_sfb96S; t.nshort = 12; break;
    case 2:         t.lon = lxa_sfb64L; t.nlong = 47; t.sh = lxa_sfb96S; t.nshort = 12; break;
    case 3: case 4: t.lon = lxa_sfb48L; t.nlong = 49; t.sh = lxa_sfb48S; t.nshort = 14; break;
    case 5:         t.lon = lxa_sfb32L; t.nlong = 51; t.sh = lxa_sfb48S; t.nshort = 14; break;
    case 6: case 7: t.lon = lxa_sfb24L; t.nlong = 47; t.sh = lxa_sfb24S; t.nshort = 15; break;
    case 8: case 9: case 10: t.lon = lxa_sfb16L; t.nlong = 43; t.sh = lxa_sfb16S; t.nshort = 15; break;
    default:        t.lon = lxa_sfb8L; t.nlong = 40; t.sh = lxa_sfb8S; t.nshort = 15; break;
    }
    return t;
}

static inline int lxa_rate_index(int sr) {
    for (int i = 0; i < 13; ++i) if (lxa_rates[i] == sr) return i;
    return -1;
}

#endif
