/* SPDX-License-Identifier: MIT */
/* MP4 file with one AAC track: index in front (plays while loading), gapless information as an edit list and in iTunes'
 * way, tags and cover as iTunes writes them. */
#include "../include/lxaac.h"
#include "cli.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint8_t* d; size_t n, cap; int bad; } buf;

static void put(buf* b, const void* p, size_t n) {
    if (b->bad) return;
    if (b->cap - b->n < n) {
        const size_t cap = 2 * (b->n + n) + 1024;
        uint8_t* t = realloc(b->d, cap);
        if (!t) { b->bad = 1; return; }
        b->d = t; b->cap = cap;
    }
    if (n) memcpy(b->d + b->n, p, n);
    b->n += n;
}
static void u8(buf* b, unsigned v) { const uint8_t c = (uint8_t)v; put(b, &c, 1); }
static void u16(buf* b, unsigned v) { u8(b, v >> 8); u8(b, v); }
static void u32(buf* b, uint32_t v) { u16(b, v >> 16); u16(b, v & 0xFFFF); }
static void u64(buf* b, uint64_t v) { u32(b, (uint32_t)(v >> 32)); u32(b, (uint32_t)v); }
static void zero(buf* b, int n) { while (n--) u8(b, 0); }
static void str(buf* b, const char* s) { put(b, s, strlen(s)); }
static size_t box(buf* b, const char* name) { const size_t at = b->n; u32(b, 0); put(b, name, 4); return at; }
static size_t fullbox(buf* b, const char* name, uint32_t version_flags) { const size_t at = box(b, name); u32(b, version_flags); return at; }
static void patch32(buf* b, size_t at, uint32_t v) { if (!b->bad) for (int k = 0; k < 4; ++k) b->d[at + (size_t)k] = (uint8_t)(v >> (24 - 8 * k)); }
static void end(buf* b, size_t at) { patch32(b, at, (uint32_t)(b->n - at)); }

static void desc(buf* b, int id, int len) { u8(b, (unsigned)id); u8(b, 0x80); u8(b, 0x80); u8(b, 0x80); u8(b, (unsigned)len); }

/* ------------------------------------------------------------------ tags */

static void item(buf* b, const char* name, int type, const void* p, size_t n) {
    const size_t i = box(b, name), d = box(b, "data");
    u32(b, (uint32_t)type); u32(b, 0); put(b, p, n);
    end(b, d); end(b, i);
}
static void freeform(buf* b, const char* name, const char* value) {
    const size_t i = box(b, "----");
    size_t s = fullbox(b, "mean", 0); str(b, "com.apple.iTunes"); end(b, s);
    s = fullbox(b, "name", 0); str(b, name); end(b, s);
    s = box(b, "data"); u32(b, 1); u32(b, 0); str(b, value); end(b, s);
    end(b, i);
}
static void number_pair(buf* b, const char* name, const char* a, const char* total, int bytes) {      /* "3/12" or two tags */
    const char* sl = a ? strchr(a, '/') : NULL;
    const int n = a ? atoi(a) : 0, m = sl ? atoi(sl + 1) : total ? atoi(total) : 0;
    if (n <= 0 && m <= 0) return;
    const uint8_t v[8] = {0, 0, (uint8_t)(n >> 8), (uint8_t)n, (uint8_t)(m >> 8), (uint8_t)m, 0, 0};
    item(b, name, 0, v, (size_t)bytes);
}

static void write_tags(buf* b, const tags* t, const char* gapless) {
    static const char* const map[][2] = {
        {"TITLE", "\251nam"}, {"ARTIST", "\251ART"}, {"ALBUM", "\251alb"}, {"ALBUMARTIST", "aART"}, {"COMPOSER", "\251wrt"}, {"DATE", "\251day"},
        {"GENRE", "\251gen"}, {"COMMENT", "\251cmt"}, {"DESCRIPTION", "\251cmt"}, {"COPYRIGHT", "cprt"}, {"LYRICS", "\251lyr"}, {"UNSYNCEDLYRICS", "\251lyr"},
        {"GROUPING", "\251grp"}, {"TITLESORT", "sonm"}, {"ARTISTSORT", "soar"}, {"ALBUMSORT", "soal"}, {"ALBUMARTISTSORT", "soaa"}, {"COMPOSERSORT", "soco"}};
    static const char* const skip[] = {"TRACKNUMBER", "TRACKTOTAL", "TOTALTRACKS", "DISCNUMBER", "DISCTOTAL", "TOTALDISCS", "BPM", "COMPILATION", "ENCODER",
                                       "ALBUM ARTIST", "YEAR", "METADATA_BLOCK_PICTURE", "WAVEFORMATEXTENSIBLE_CHANNEL_MASK"};
    enum { NM = sizeof map / sizeof *map };
    const size_t udta = box(b, "udta"), meta = fullbox(b, "meta", 0), h = fullbox(b, "hdlr", 0);
    u32(b, 0); str(b, "mdir"); str(b, "appl"); zero(b, 9);
    end(b, h);
    const size_t ilst = box(b, "ilst");
    int used[NM] = {0};
    for (int k = 0; k < NM; ++k) {
        const char* v = tags_get(t, map[k][0]);
        if (!v && !strcmp(map[k][0], "ALBUMARTIST")) v = tags_get(t, "ALBUM ARTIST");
        if (!v && !strcmp(map[k][0], "DATE")) v = tags_get(t, "YEAR");
        for (int q = 0; q < k; ++q) if (used[q] && !strcmp(map[q][1], map[k][1])) v = NULL;
        if (!v) continue;
        /* repeated tags (several artists) become one, separated by "; " */
        buf s = {0};
        for (int i = 0, n = 0; i < t->n; ++i) if (!strcmp(t->t[i].key, map[k][0])) { if (n++) put(&s, "; ", 2); str(&s, t->t[i].value); }
        if (s.n && !s.bad) item(b, map[k][1], 1, s.d, s.n); else item(b, map[k][1], 1, v, strlen(v));
        free(s.d); used[k] = 1;
    }
    number_pair(b, "trkn", tags_get(t, "TRACKNUMBER"), tags_get(t, "TRACKTOTAL") ? tags_get(t, "TRACKTOTAL") : tags_get(t, "TOTALTRACKS"), 8);
    number_pair(b, "disk", tags_get(t, "DISCNUMBER"), tags_get(t, "DISCTOTAL") ? tags_get(t, "DISCTOTAL") : tags_get(t, "TOTALDISCS"), 6);
    const char* v = tags_get(t, "BPM");
    if (v && atoi(v) > 0) { const uint8_t x[2] = {(uint8_t)(atoi(v) >> 8), (uint8_t)atoi(v)}; item(b, "tmpo", 21, x, 2); }
    v = tags_get(t, "COMPILATION");
    if (v && atoi(v) > 0) { const uint8_t x = 1; item(b, "cpil", 21, &x, 1); }
    v = tags_get(t, "ENCODER");
    if (!v) v = "LX-AAC " LXAAC_VERSION;
    item(b, "\251too", 1, v, strlen(v));
    if (t->cover) item(b, "covr", is_image(t->cover, t->cover_size), t->cover, t->cover_size);
    freeform(b, "iTunSMPB", gapless);
    for (int i = 0; i < t->n; ++i) {                          /* everything else, ReplayGain for example, under its own name */
        int known = 0;
        for (int k = 0; k < NM; ++k) known |= !strcmp(t->t[i].key, map[k][0]);
        for (size_t k = 0; k < sizeof skip / sizeof *skip; ++k) known |= !strcmp(t->t[i].key, skip[k]);
        if (!known && strlen(t->t[i].value) < 65536) freeform(b, t->t[i].key, t->t[i].value);
    }
    end(b, ilst); end(b, meta); end(b, udta);
}

/* ------------------------------------------------------------------ file */

int m4a_write(FILE* f, const m4a_track* t) {
    enum { PER_CHUNK = 20 };
    static const uint32_t matrix[9] = {0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000};
    buf B = {0}, *b = &B;
    const uint64_t media = LXAAC_DELAY + t->frames, full = (uint64_t)t->packets * LXAAC_FRAME_SIZE;
    const int wide = media > 0xFFFFFFFFu;
    const uint32_t ver = wide ? 1u << 24 : 0;
    const size_t chunks = (t->packets + PER_CHUNK - 1) / PER_CHUNK;
    const int big = t->size > 0xF0000000u;
    uint32_t largest = 0;
    char gapless[160];
#define UW(v) do { if (wide) u64(b, v); else u32(b, (uint32_t)(v)); } while (0)
    for (size_t i = 0; i < t->packets; ++i) if (t->packet_size[i] > largest) largest = t->packet_size[i];
    snprintf(gapless, sizeof gapless, " 00000000 %08X %08X %016llX 00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000",
             (unsigned)LXAAC_DELAY, (unsigned)(full - media), (unsigned long long)t->frames);

    size_t s = box(b, "ftyp");
    str(b, "M4A "); u32(b, 512); str(b, "M4A isomiso2mp42"); end(b, s);
    const size_t moov = box(b, "moov");
    s = fullbox(b, "mvhd", ver);
    UW(0); UW(0); u32(b, (uint32_t)t->rate); UW(t->frames); u32(b, 0x10000); u16(b, 0x100); zero(b, 10);
    for (int i = 0; i < 9; ++i) u32(b, matrix[i]);
    zero(b, 24); u32(b, 2); end(b, s);
    const size_t trak = box(b, "trak");
    s = fullbox(b, "tkhd", ver | 3);
    UW(0); UW(0); u32(b, 1); u32(b, 0); UW(t->frames); zero(b, 8); u16(b, 0); u16(b, 1); u16(b, 0x100); u16(b, 0);
    for (int i = 0; i < 9; ++i) u32(b, matrix[i]);
    zero(b, 8); end(b, s);
    const size_t edts = box(b, "edts");                       /* skip the encoder delay */
    s = fullbox(b, "elst", ver); u32(b, 1); UW(t->frames); UW(LXAAC_DELAY); u32(b, 0x10000); end(b, s);
    end(b, edts);
    const size_t mdia = box(b, "mdia");
    s = fullbox(b, "mdhd", ver); UW(0); UW(0); u32(b, (uint32_t)t->rate); UW(media); u16(b, 0x55C4); u16(b, 0); end(b, s);
    s = fullbox(b, "hdlr", 0); u32(b, 0); str(b, "soun"); zero(b, 12); str(b, "SoundHandler"); u8(b, 0); end(b, s);
    const size_t minf = box(b, "minf");
    s = fullbox(b, "smhd", 0); u32(b, 0); end(b, s);
    const size_t dinf = box(b, "dinf"), dref = fullbox(b, "dref", 0);
    u32(b, 1); s = fullbox(b, "url ", 1); end(b, s); end(b, dref); end(b, dinf);
    const size_t stbl = box(b, "stbl"), stsd = fullbox(b, "stsd", 0);
    u32(b, 1);
    const size_t mp4a = box(b, "mp4a");
    zero(b, 6); u16(b, 1); zero(b, 8); u16(b, (unsigned)t->channels); u16(b, 16); u32(b, 0); u16(b, t->rate < 65536 ? (unsigned)t->rate : 0); u16(b, 0);
    s = fullbox(b, "esds", 0);
    desc(b, 3, 3 + 5 + 13 + 5 + t->asc_size + 5 + 1); u16(b, 1); u8(b, 0);                      /* ES */
    desc(b, 4, 13 + 5 + t->asc_size); u8(b, 0x40); u8(b, 0x15);                                 /* AAC, audio */
    u8(b, 0); u16(b, (unsigned)(6144 * t->channels / 8));                                       /* decoder buffer, 24 bits */
    u32(b, (uint32_t)((uint64_t)largest * 8 * (uint64_t)t->rate / LXAAC_FRAME_SIZE)); u32(b, (uint32_t)t->bitrate);
    desc(b, 5, t->asc_size); put(b, t->asc, (size_t)t->asc_size);
    desc(b, 6, 1); u8(b, 2); end(b, s);
    end(b, mp4a); end(b, stsd);
    s = fullbox(b, "stts", 0);                                /* the last packet is as short as the input ends */
    if (full == media) { u32(b, 1); u32(b, (uint32_t)t->packets); u32(b, LXAAC_FRAME_SIZE); }
    else {
        u32(b, t->packets > 1 ? 2 : 1);
        if (t->packets > 1) { u32(b, (uint32_t)t->packets - 1); u32(b, LXAAC_FRAME_SIZE); }
        u32(b, 1); u32(b, (uint32_t)(media + LXAAC_FRAME_SIZE - full));
    }
    end(b, s);
    const size_t last = t->packets - (chunks - 1) * PER_CHUNK;
    s = fullbox(b, "stsc", 0);
    if (chunks > 1 && last != PER_CHUNK) { u32(b, 2); u32(b, 1); u32(b, PER_CHUNK); u32(b, 1); u32(b, (uint32_t)chunks); u32(b, (uint32_t)last); u32(b, 1); }
    else { u32(b, 1); u32(b, 1); u32(b, chunks > 1 ? PER_CHUNK : (uint32_t)last); u32(b, 1); }
    end(b, s);
    s = fullbox(b, "stsz", 0); u32(b, 0); u32(b, (uint32_t)t->packets);
    for (size_t i = 0; i < t->packets; ++i) u32(b, t->packet_size[i]);
    end(b, s);
    s = fullbox(b, big ? "co64" : "stco", 0); u32(b, (uint32_t)chunks);
    const size_t table = b->n;                                /* filled in when the size of the index is known */
    zero(b, (int)(chunks * (big ? 8 : 4)));
    end(b, s);
    /* every packet needs the one before it to decode */
    s = fullbox(b, "sgpd", 1u << 24); str(b, "roll"); u32(b, 2); u32(b, 1); u16(b, 0xFFFF); end(b, s);
    s = fullbox(b, "sbgp", 0); str(b, "roll"); u32(b, 1); u32(b, (uint32_t)t->packets); u32(b, 1); end(b, s);
    end(b, stbl); end(b, minf); end(b, mdia); end(b, trak);
    write_tags(b, t->tag, gapless);
    end(b, moov);
    uint64_t pos = b->n + (big ? 16 : 8);
    if (big) { u32(b, 1); str(b, "mdat"); u64(b, (uint64_t)t->size + 16); } else { u32(b, (uint32_t)t->size + 8); str(b, "mdat"); }
    if (b->bad) { free(b->d); return -1; }
    for (size_t c = 0, i = 0; c < chunks; ++c) {
        if (big) { patch32(b, table + 8 * c, (uint32_t)(pos >> 32)); patch32(b, table + 8 * c + 4, (uint32_t)pos); } else patch32(b, table + 4 * c, (uint32_t)pos);
        for (int k = 0; k < PER_CHUNK && i < t->packets; ++k) pos += t->packet_size[i++];
    }
    const int ok = fwrite(b->d, 1, b->n, f) == b->n && fwrite(t->data, 1, t->size, f) == t->size;
    free(b->d);
    return ok ? 0 : -1;
}
