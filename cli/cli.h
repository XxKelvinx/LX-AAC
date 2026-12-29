/* SPDX-License-Identifier: MIT */
/* Shared by the parts of the command-line program. None of this is needed by the library. */
#ifndef LXAAC_CLI_H
#define LXAAC_CLI_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ---- tags: names as in FLAC (TITLE, ARTIST ..), UTF-8 values */
typedef struct { char *key, *value; } tag;
typedef struct {
    tag* t;
    int n, cap;
    uint8_t* cover;           /* JPEG or PNG */
    size_t cover_size;
} tags;
void tags_add(tags* t, const char* key, size_t klen, const char* value, size_t vlen);   /* keeps repeated keys */
void tags_set(tags* t, const char* key, const char* value);                             /* replaces; empty value removes */
const char* tags_get(const tags* t, const char* key);
void tags_cover(tags* t, const uint8_t* d, size_t n);                                   /* keeps the first one */
void tags_free(tags* t);
int is_image(const uint8_t* d, size_t n);                                               /* 13 JPEG, 14 PNG, 0 neither */

/* ---- input */
typedef struct {
    const char* kind;         /* "WAV", "AIFF", "FLAC" */
    int rate, channels, bits, format;      /* format: enum lxaac_format */
    unsigned mask;            /* speaker mask as in WAV files, 0 unknown */
    void* pcm;                /* interleaved */
    size_t frames;
    void* mem;                /* what to free */
    tags tag;
    char err[160];
} audio;
int audio_decode(uint8_t* file, size_t size, audio* a);     /* takes over file; 0 = ok, else a->err */
void audio_free(audio* a);
void flac_init(void);                                       /* once, before any thread decodes */
int flac_decode(const uint8_t* d, size_t size, audio* a);
int audio_resample(audio* a, int rate);                     /* 0 = ok */
int audio_layout(audio* a);                                 /* speaker order for the encoder; 0 = ok */

/* ---- output: an MP4 file with one AAC track */
typedef struct {
    int rate, channels, bitrate;
    const uint8_t* asc;
    int asc_size;
    const uint8_t* data;
    size_t size;
    const uint32_t* packet_size;
    size_t packets;
    uint64_t frames;          /* length of the input in samples */
    const tags* tag;
} m4a_track;
int m4a_write(FILE* f, const m4a_track* t);                 /* 0 = ok */

#endif
