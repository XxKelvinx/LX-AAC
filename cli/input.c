/* SPDX-License-Identifier: MIT */
/* Reading WAV (RIFF, RF64) and AIFF files with their tags, and choosing the reader. Samples stay where they are in the
 * file buffer if the encoder understands them. */
#include "../include/lxaac.h"
#include "cli.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ tags */

static char* dup_n(const char* s, size_t n) { char* d = malloc(n + 1); if (d) { memcpy(d, s, n); d[n] = 0; } return d; }

void tags_add(tags* t, const char* key, size_t klen, const char* value, size_t vlen) {
    while (vlen && (value[vlen - 1] == 0 || value[vlen - 1] == ' ')) --vlen;
    if (!klen || !vlen) return;
    if (t->n == t->cap) {
        tag* p = realloc(t->t, sizeof *p * (size_t)(t->cap + 32));
        if (!p) return;
        t->t = p; t->cap += 32;
    }
    tag g = {dup_n(key, klen), dup_n(value, vlen)};
    if (!g.key || !g.value) { free(g.key); free(g.value); return; }
    for (char* c = g.key; *c; ++c) *c = (char)toupper((unsigned char)*c);
    t->t[t->n++] = g;
}
void tags_set(tags* t, const char* key, const char* value) {
    int m = 0;
    for (int i = 0; i < t->n; ++i)
        if (!strcmp(t->t[i].key, key)) { free(t->t[i].key); free(t->t[i].value); } else t->t[m++] = t->t[i];
    t->n = m;
    tags_add(t, key, strlen(key), value, strlen(value));
}
const char* tags_get(const tags* t, const char* key) {
    for (int i = 0; i < t->n; ++i) if (!strcmp(t->t[i].key, key)) return t->t[i].value;
    return NULL;
}
int is_image(const uint8_t* d, size_t n) {
    return n > 8 && d[0] == 0xFF && d[1] == 0xD8 ? 13 : n > 8 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8) ? 14 : 0;
}
void tags_cover(tags* t, const uint8_t* d, size_t n) {
    if (t->cover || !is_image(d, n)) return;
    t->cover = malloc(n);
    if (t->cover) { memcpy(t->cover, d, n); t->cover_size = n; }
}
void tags_free(tags* t) {
    for (int i = 0; i < t->n; ++i) { free(t->t[i].key); free(t->t[i].value); }
    free(t->t); free(t->cover);
    memset(t, 0, sizeof *t);
}

static int utf8_put(char* o, uint32_t c) {
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) { o[0] = (char)(0xE0 | c >> 12); o[1] = (char)(0x80 | (c >> 6 & 63)); o[2] = (char)(0x80 | (c & 63)); return 3; }
    o[0] = (char)(0xF0 | c >> 18); o[1] = (char)(0x80 | (c >> 12 & 63)); o[2] = (char)(0x80 | (c >> 6 & 63)); o[3] = (char)(0x80 | (c & 63));
    return 4;
}
static int utf8_valid(const uint8_t* s, size_t n) {
    for (size_t i = 0; i < n; ) {
        const int k = s[i] < 0x80 ? 0 : s[i] >= 0xC2 && s[i] < 0xE0 ? 1 : s[i] >= 0xE0 && s[i] < 0xF0 ? 2 : s[i] >= 0xF0 && s[i] < 0xF5 ? 3 : -1;
        if (k < 0 || i + (size_t)k >= n) return 0;
        for (int j = 1; j <= k; ++j) if ((s[i + (size_t)j] & 0xC0) != 0x80) return 0;
        i += 1 + (size_t)k;
    }
    return 1;
}
/* enc as in ID3v2: 0 Latin-1, 1 UTF-16 with BOM, 2 UTF-16BE, 3 UTF-8. Returns a malloc'ed string. */
static char* to_utf8(const uint8_t* s, size_t n, int enc) {
    char* o = malloc(2 * n + 4);
    size_t m = 0;
    if (!o) return NULL;
    if (enc == 1 || enc == 2) {
        int be = enc == 2;
        if (n >= 2 && s[0] == 0xFE && s[1] == 0xFF) { be = 1; s += 2; n -= 2; }
        else if (n >= 2 && s[0] == 0xFF && s[1] == 0xFE) { be = 0; s += 2; n -= 2; }
        for (size_t i = 0; i + 2 <= n; i += 2) {
            uint32_t c = be ? (uint32_t)s[i] << 8 | s[i + 1] : (uint32_t)s[i + 1] << 8 | s[i];
            if (c >= 0xD800 && c < 0xDC00 && i + 4 <= n) {
                const uint32_t d = be ? (uint32_t)s[i + 2] << 8 | s[i + 3] : (uint32_t)s[i + 3] << 8 | s[i + 2];
                if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i += 2; }
            }
            if (!c) break;
            m += (size_t)utf8_put(o + m, c);
        }
    } else {
        const int u8 = enc == 3 || utf8_valid(s, n);
        for (size_t i = 0; i < n && s[i]; ++i) if (u8) o[m++] = (char)s[i]; else m += (size_t)utf8_put(o + m, s[i]);
    }
    o[m] = 0;
    return o;
}
static void add_text(tags* t, const char* key, const uint8_t* s, size_t n, int enc) {
    char* v = to_utf8(s, n, enc);
    if (v) tags_add(t, key, strlen(key), v, strlen(v));
    free(v);
}

/* ID3v2.2 to 2.4, as found in WAV and AIFF files */
static void id3(const uint8_t* d, size_t n, tags* t) {
    static const char* const map[][3] = {
        {"TIT2", "TT2", "TITLE"}, {"TPE1", "TP1", "ARTIST"}, {"TALB", "TAL", "ALBUM"}, {"TPE2", "TP2", "ALBUMARTIST"}, {"TCOM", "TCM", "COMPOSER"},
        {"TDRC", "TYE", "DATE"}, {"TYER", "TYE", "DATE"}, {"TCON", "TCO", "GENRE"}, {"TRCK", "TRK", "TRACKNUMBER"}, {"TPOS", "TPA", "DISCNUMBER"},
        {"TCOP", "TCR", "COPYRIGHT"}, {"TBPM", "TBP", "BPM"}, {"TSRC", "TRC", "ISRC"}, {"TCMP", "TCP", "COMPILATION"}, {"TIT1", "TT1", "GROUPING"}};
    if (n < 10 || memcmp(d, "ID3", 3) || d[3] < 2 || d[3] > 4) return;
    const int v = d[3], hl = v == 2 ? 6 : 10, il = v == 2 ? 3 : 4;
    size_t end = 10 + ((size_t)d[6] << 21 | (size_t)d[7] << 14 | (size_t)d[8] << 7 | d[9]), p = 10;
    if (end > n) end = n;
    if (d[5] & 0x80) return;                              /* unsynchronised: rare */
    if (d[5] & 0x40 && v > 2 && end - p >= 4)
        p += v == 4 ? (size_t)d[10] << 21 | (size_t)d[11] << 14 | (size_t)d[12] << 7 | d[13] : 4 + ((size_t)d[10] << 24 | (size_t)d[11] << 16 | (size_t)d[12] << 8 | d[13]);
    while (p < end && end - p > (size_t)hl && d[p]) {
        const uint8_t *h = d + p, *b = h + hl;
        const size_t len = v == 2 ? (size_t)h[3] << 16 | (size_t)h[4] << 8 | h[5]
                         : v == 3 ? (size_t)h[4] << 24 | (size_t)h[5] << 16 | (size_t)h[6] << 8 | h[7]
                                  : (size_t)h[4] << 21 | (size_t)h[5] << 14 | (size_t)h[6] << 7 | h[7];
        p += (size_t)hl;
        if (len > end - p) return;
        p += len;
        if (len < 2) continue;
        const int enc = b[0];
        if (h[0] == 'T') {
            for (size_t k = 0; k < sizeof map / sizeof *map; ++k)
                if (!memcmp(h, map[k][v == 2], (size_t)il)) { if (!tags_get(t, map[k][2])) add_text(t, map[k][2], b + 1, len - 1, enc); break; }
        } else if (!memcmp(h, v == 2 ? "COM" : "COMM", (size_t)il) && len > 5) {
            size_t q = 4;                                  /* language, description, text */
            if (enc == 1 || enc == 2) { while (q + 1 < len && (b[q] || b[q + 1])) q += 2; q += 2; } else { while (q < len && b[q]) ++q; ++q; }
            if (q < len && !tags_get(t, "COMMENT")) add_text(t, "COMMENT", b + q, len - q, enc);
        } else if (!memcmp(h, v == 2 ? "PIC" : "APIC", (size_t)il)) {
            for (size_t q = 1; q + 8 < len; ++q) if (is_image(b + q, len - q)) { tags_cover(t, b + q, len - q); break; }
        }
    }
}

static void wav_info(const uint8_t* d, size_t n, tags* t) {
    static const char* const map[][2] = {{"INAM", "TITLE"}, {"IART", "ARTIST"}, {"IPRD", "ALBUM"}, {"ICRD", "DATE"}, {"IGNR", "GENRE"},
                                         {"ITRK", "TRACKNUMBER"}, {"IPRT", "TRACKNUMBER"}, {"ICMT", "COMMENT"}, {"ICOP", "COPYRIGHT"}};
    for (size_t p = 4; p + 8 <= n; ) {
        const size_t len = (size_t)d[p + 4] | (size_t)d[p + 5] << 8 | (size_t)d[p + 6] << 16 | (size_t)d[p + 7] << 24;
        if (len > n - p - 8) return;
        for (size_t k = 0; k < sizeof map / sizeof *map; ++k)
            if (!memcmp(d + p, map[k][0], 4) && !tags_get(t, map[k][1])) add_text(t, map[k][1], d + p + 8, len, 0);
        p += 8 + len + (len & 1);
    }
}

/* ------------------------------------------------------------------ WAV and AIFF */

static int fail(audio* a, const char* s) { snprintf(a->err, sizeof a->err, "%s", s); return -1; }
static unsigned le16(const uint8_t* p) { return p[0] | (unsigned)p[1] << 8; }
static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static unsigned be16(const uint8_t* p) { return (unsigned)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

enum { K_UNSIGNED, K_SIGNED, K_FLOAT };

/* Samples of `bytes` bytes at data (inside the file buffer) -> a format of the encoder, in place */
static int samples(audio* a, uint8_t* data, uint64_t bytes_total, int bytes, int big, int kind) {
    const uint64_t frames = bytes_total / ((uint64_t)bytes * (uint64_t)a->channels);
    const size_t n = (size_t)frames * (size_t)a->channels;
    a->frames = (size_t)frames;
    if (big && bytes > 1)
        for (size_t i = 0; i < n; ++i) for (int l = 0, r = bytes - 1; l < r; ++l, --r) { uint8_t* p = data + i * (size_t)bytes; const uint8_t t = p[l]; p[l] = p[r]; p[r] = t; }
    a->pcm = data;
    if (kind == K_FLOAT && bytes == 8) {
        float* o = (float*)a->mem;                            /* fits: the header is in front, and floats are shorter */
        for (size_t i = 0; i < n; ++i) { double v; memcpy(&v, data + 8 * i, 8); const float f = (float)v; memcpy(o + i, &f, 4); }
        a->pcm = o; a->format = LXAAC_F32;
    } else if (kind == K_FLOAT) a->format = LXAAC_F32;
    else if (bytes == 1) {
        int16_t* o = malloc(2 * n + 2);
        if (!o) return fail(a, "out of memory");
        for (size_t i = 0; i < n; ++i) o[i] = (int16_t)((kind == K_UNSIGNED ? data[i] - 128 : (int8_t)data[i]) * 256);
        free(a->mem); a->mem = a->pcm = o; a->format = LXAAC_S16;
    } else a->format = bytes == 2 ? LXAAC_S16 : bytes == 3 ? LXAAC_S24 : LXAAC_S32;
    return 0;
}

static int check(audio* a, int bytes, int kind) {
    if (a->channels < 1 || a->channels > 64 || a->rate < 1) return fail(a, "damaged header");
    if (kind == K_FLOAT ? bytes != 4 && bytes != 8 : bytes < 1 || bytes > 4) return fail(a, "unsupported sample size");
    return 0;
}

/* Only whole chunks up to the end of the file? Then an empty "data" chunk really is empty. */
static int only_chunks(const uint8_t* d, size_t size) {
    while (size >= 8) {
        for (int i = 0; i < 4; ++i) if (d[i] < 32 || d[i] > 126) return 0;
        const uint64_t n = le32(d + 4), all = 8 + n + (n & 1);
        if (all >= size) return 8 + n == size || all == size;
        d += all; size -= (size_t)all;
    }
    return size == 0;
}

static int wav(uint8_t* d, size_t size, audio* a) {
    const uint32_t riff = le32(d + 4);
    unsigned fmt = 0, align = 0;
    uint64_t ds64 = 0, len = 0;
    uint8_t* data = NULL;
    size_t pos = 12;
    a->kind = "WAV";
    while (size - pos >= 8) {
        const uint8_t* id = d + pos;
        uint64_t n = le32(d + pos + 4);
        pos += 8;
        const uint64_t avail = size - pos;
        uint8_t* c = d + pos;
        if (!memcmp(id, "data", 4) && !data) {                /* written to a pipe: the length may be open */
            if (n == 0xFFFFFFFFu) n = ds64 ? ds64 : avail;
            else if (n == 0 && (riff == 0 || riff == 0xFFFFFFFFu || !only_chunks(c, size - pos))) n = avail;
            if (n > avail) n = avail;
            data = c; len = n;
        } else {
            if (n > avail) n = avail;
            if (!memcmp(id, "ds64", 4) && n >= 24) ds64 = le32(c + 8) | (uint64_t)le32(c + 12) << 32;
            else if (!memcmp(id, "fmt ", 4) && n >= 16) {
                fmt = le16(c); a->channels = (int)le16(c + 2); a->rate = (int)le32(c + 4); align = le16(c + 12); a->bits = (int)le16(c + 14);
                if (fmt == 0xFFFE && n >= 40) { fmt = le16(c + 24); a->mask = le32(c + 20); }
            } else if (!memcmp(id, "LIST", 4) && n >= 4 && !memcmp(c, "INFO", 4)) wav_info(c, (size_t)n, &a->tag);
            else if (!memcmp(id, "id3 ", 4) || !memcmp(id, "ID3 ", 4)) id3(c, (size_t)n, &a->tag);
        }
        if (n + (n & 1) >= size - pos) break;
        pos += (size_t)(n + (n & 1));
    }
    if (!fmt) return fail(a, "no format information in the WAV file");
    if (!data) return fail(a, "no audio in the WAV file");
    if (fmt != 1 && fmt != 3) return fail(a, "compressed WAV files are not supported, only PCM and float");
    const int bytes = a->channels > 0 && align % (unsigned)a->channels == 0 && align ? (int)align / a->channels : (a->bits + 7) / 8, kind = fmt == 3 ? K_FLOAT : bytes == 1 ? K_UNSIGNED : K_SIGNED;
    if (check(a, bytes, kind)) return -1;
    return samples(a, data, len, bytes, 0, kind);
}

static int aiff(uint8_t* d, size_t size, audio* a) {
    const int aifc = d[11] == 'C';
    int big = 1, kind = K_SIGNED, have = 0;
    uint64_t frames = 0, len = 0;
    uint8_t* data = NULL;
    size_t pos = 12;
    a->kind = "AIFF";
    while (size - pos >= 8) {
        const uint8_t* id = d + pos;
        uint64_t n = be32(d + pos + 4);
        pos += 8;
        uint8_t* c = d + pos;
        if (!memcmp(id, "SSND", 4) && n == 0 && be32(d + 4) == 0) n = size - pos;
        if (n > size - pos) n = size - pos;
        if (!memcmp(id, "COMM", 4) && n >= 18) {
            a->channels = (int)be16(c); frames = be32(c + 2); a->bits = (int)be16(c + 6);
            const double r = ldexp((double)((uint64_t)be32(c + 10) << 32 | be32(c + 14)), (int)(be16(c + 8) & 0x7FFF) - 16383 - 63);
            a->rate = r >= 1 && r < 1e8 ? (int)(r + 0.5) : 0;
            if (aifc && n >= 22) {
                const char* t = (const char*)c + 18;
                if (!memcmp(t, "sowt", 4)) big = 0;
                else if (!memcmp(t, "raw ", 4)) kind = K_UNSIGNED;
                else if (!memcmp(t, "fl32", 4) || !memcmp(t, "FL32", 4) || !memcmp(t, "fl64", 4) || !memcmp(t, "FL64", 4)) kind = K_FLOAT;
                else if (memcmp(t, "NONE", 4) && memcmp(t, "twos", 4) && memcmp(t, "in24", 4) && memcmp(t, "in32", 4)) return fail(a, "compressed AIFF files are not supported");
            }
            have = 1;
        } else if (!memcmp(id, "SSND", 4) && n >= 8 && !data) {
            const uint64_t o = be32(c) < n - 8 ? be32(c) : n - 8;
            data = c + 8 + o; len = n - 8 - o;
        } else if (!memcmp(id, "NAME", 4)) add_text(&a->tag, "TITLE", c, (size_t)n, 0);
        else if (!memcmp(id, "AUTH", 4)) add_text(&a->tag, "ARTIST", c, (size_t)n, 0);
        else if (!memcmp(id, "ID3 ", 4) || !memcmp(id, "id3 ", 4)) id3(c, (size_t)n, &a->tag);
        if (n + (n & 1) >= size - pos) break;
        pos += (size_t)(n + (n & 1));
    }
    if (!have) return fail(a, "no format information in the AIFF file");
    if (!data) return fail(a, "no audio in the AIFF file");
    const int bytes = (a->bits + 7) / 8;
    if (check(a, bytes, kind)) return -1;
    const uint64_t want = frames * (uint64_t)bytes * (uint64_t)a->channels;
    return samples(a, data, want && want < len ? want : len, bytes, big, kind);
}

int audio_decode(uint8_t* d, size_t size, audio* a) {
    memset(a, 0, sizeof *a);
    size_t skip = 0;
    int r;
    if (size > 10 && !memcmp(d, "ID3", 3) && !((d[6] | d[7] | d[8] | d[9]) & 0x80)) {           /* some programs put ID3 in front of FLAC */
        const size_t n = 10 + ((size_t)d[6] << 21 | (size_t)d[7] << 14 | (size_t)d[8] << 7 | d[9]);
        if (n + 4 < size && !memcmp(d + n, "fLaC", 4)) skip = n;
    }
    if (size - skip >= 4 && !memcmp(d + skip, "fLaC", 4)) { r = flac_decode(d + skip, size - skip, a); free(d); }
    else {
        a->mem = d;
        if (size >= 12 && (!memcmp(d, "RIFF", 4) || !memcmp(d, "RF64", 4) || !memcmp(d, "BW64", 4)) && !memcmp(d + 8, "WAVE", 4)) r = wav(d, size, a);
        else if (size >= 12 && !memcmp(d, "FORM", 4) && (!memcmp(d + 8, "AIFF", 4) || !memcmp(d + 8, "AIFC", 4))) r = aiff(d, size, a);
        else r = fail(a, "not a WAV, FLAC or AIFF file");
    }
    if (!r && !a->frames) r = fail(a, "the file contains no audio");
    if (r) { free(a->mem); a->mem = a->pcm = NULL; tags_free(&a->tag); }
    return r;
}

void audio_free(audio* a) { free(a->mem); a->mem = a->pcm = NULL; tags_free(&a->tag); }

/* The encoder wants L R C LFE Ls Rs and its smaller subsets L R C, L R C Cs and L R C Ls Rs. Whatever is missing (the centre
 * of quadraphonic sound, the surround speakers of 2.1) stays silent. */
int audio_layout(audio* a) {
    static const unsigned usual[7] = {0, 0, 0, 0x7, 0x33, 0x37, 0x3F};
    static const int8_t place[11] = {0, 1, 2, 3, 4, 5, -1, -1, 6, 4, 5};      /* bits of the mask -> L R C LFE Ls Rs Cs */
    int at[7] = {-1, -1, -1, -1, -1, -1, -1}, from[6], n = a->channels, bits = 0, ok = 1;
    if (n > 6) return fail(a, "more than 6 channels are not supported (mix down to 5.1 or stereo first)");
    if (n < 3) return 0;
    for (unsigned m = a->mask; m; m &= m - 1) ++bits;
    const unsigned mask = bits == n ? a->mask : usual[n];
    for (int i = 0, c = 0; i < 32; ++i) if (mask >> i & 1) {
        if (i > 10 || place[i] < 0 || at[place[i]] >= 0) ok = 0; else at[place[i]] = c;
        ++c;
    }
    if (!ok || at[0] < 0 || at[1] < 0 || (at[6] >= 0 && (at[3] >= 0 || at[4] >= 0 || at[5] >= 0)))
        return fail(a, "AAC does not have this speaker layout (convert to 5.1 or stereo first)");
    n = at[3] >= 0 ? 6 : at[4] >= 0 || at[5] >= 0 ? 5 : at[6] >= 0 ? 4 : 3;
    for (int c = 0; c < n; ++c) from[c] = n == 6 || c < 3 ? at[c] : n == 5 ? at[c + 1] : at[6];
    for (int c = 0; c < n; ++c) ok &= from[c] == c;
    if (ok && n == a->channels) return 0;
    const size_t b = a->format == LXAAC_S16 ? 2 : a->format == LXAAC_S24 ? 3 : 4, in = b * (size_t)a->channels;
    uint8_t *o = calloc(a->frames, b * (size_t)n), *q = o;
    if (!o) return fail(a, "out of memory");
    for (size_t i = 0; i < a->frames; ++i) for (int c = 0; c < n; ++c, q += b) if (from[c] >= 0) memcpy(q, (const uint8_t*)a->pcm + i * in + (size_t)from[c] * b, b);
    free(a->mem); a->mem = a->pcm = o; a->channels = n;
    return 0;
}

/* ------------------------------------------------------------------ sample rate */

static double bessel0(double x) { double s = 1, t = 1; for (int k = 1; k < 60; ++k) { t *= x / (2 * k) * (x / (2 * k)); s += t; if (t < 1e-14 * s) break; } return s; }

/* Polyphase filter with Kaiser window: flat to 20 kHz (or 0.907 of half the lower rate), images and aliases down by
 * 110 dB. Aliasing is allowed only above the passband, where the encoder has nothing. */
/* Continue the sound past its end by linear prediction (Burg), so that songs that follow each other without a gap still do
 * after resampling. x: last known sample, dir: direction, have: number of known samples, n: samples wanted */
static void extend(float* x, int dir, size_t have, int n) {
    enum { ORDER = 32, SPAN = 2048 };
    double f[SPAN], b[SPAN], c[ORDER + 1] = {1}, e = 0;
    const int len = have < SPAN ? (int)have : SPAN, order = len / 4 < ORDER ? len / 4 : ORDER;
    for (int i = 0; i < len; ++i) { f[i] = b[i] = x[-dir * (len - 1 - i)]; e += f[i] * f[i]; }
    if (!(e > 1e-12) || order < 1) return;
    for (int m = 1; m <= order; ++m) {
        double num = 0, den = 1e-12 * e, t[ORDER + 1];
        for (int i = m; i < len; ++i) { num += f[i] * b[i - 1]; den += f[i] * f[i] + b[i - 1] * b[i - 1]; }
        const double k = -2 * num / den;
        for (int i = len - 1; i >= m; --i) { const double u = f[i], v = b[i - 1]; f[i] = u + k * v; b[i] = v + k * u; }
        memcpy(t, c, sizeof t);
        for (int i = 1; i <= m; ++i) c[i] = t[i] + k * t[m - i];
    }
    for (int i = 1; i <= n; ++i) {
        double s = 0;
        for (int k = 1; k <= order; ++k) s -= c[k] * x[dir * (i - k)];
        x[dir * i] = (float)s;
    }
}

int audio_resample(audio* a, int rate) {
    if (rate == a->rate) return 0;
    int g = a->rate, h = rate;
    while (h) { const int t = g % h; g = h; h = t; }
    const int L = rate / g, M = a->rate / g, nch = a->channels;
    const double lo = rate < a->rate ? rate : a->rate, pass = 0.4535 * lo, stop = lo - pass, fc = 0.5 * lo / a->rate, beta = 0.1102 * (110 - 8.7);
    int taps = (int)ceil((110 - 8) / (2.285 * 2 * 3.14159265358979323846 * (stop - pass) / a->rate));
    taps = (taps + 15) & ~7;
    if ((double)L * taps > 5e7) return fail(a, "unusual sample rate; please convert to 44100 or 48000 Hz first");
    const uint64_t out64 = ((uint64_t)a->frames * (uint64_t)L + (uint64_t)M - 1) / (uint64_t)M, most = SIZE_MAX / 2 / sizeof(float);
    if (out64 > most / (uint64_t)nch || a->frames > most - 2 * (size_t)taps) return fail(a, "out of memory");
    const size_t out = (size_t)out64;
    float *co = malloc(sizeof(float) * (size_t)L * (size_t)taps), *x = calloc(a->frames + 2 * (size_t)taps, sizeof(float)), *o = malloc(sizeof(float) * out * (size_t)nch);
    if (!co || !x || !o) { free(co); free(x); free(o); return fail(a, "out of memory"); }
    const double i0 = bessel0(beta), half = taps / 2.0;
    for (int p = 0; p < L; ++p) {
        double s = 0;
        float* c = co + (size_t)p * (size_t)taps;
        for (int k = 0; k < taps; ++k) {
            const double t = k - (taps / 2 - 1) - (double)p / L, u = t / half, y = 2 * fc * t * 3.14159265358979323846;
            const double v = fabs(u) < 1 ? (fabs(y) < 1e-9 ? 1 : sin(y) / y) * bessel0(beta * sqrt(1 - u * u)) / i0 : 0;
            c[k] = (float)v; s += v;
        }
        for (int k = 0; k < taps; ++k) c[k] = (float)(c[k] / s);
    }
    const size_t b = a->format == LXAAC_S16 ? 2 : a->format == LXAAC_S24 ? 3 : 4;
    for (int ch = 0; ch < nch; ++ch) {
        const uint8_t* q = (const uint8_t*)a->pcm + (size_t)ch * b;
        for (size_t i = 0; i < a->frames; ++i, q += b * (size_t)nch) {
            float v;
            if (a->format == LXAAC_F32) memcpy(&v, q, 4);
            else {
                const uint32_t u = b == 2 ? (uint32_t)q[0] << 16 | (uint32_t)q[1] << 24 : b == 3 ? (uint32_t)q[0] << 8 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 24 : le32(q);
                v = (float)(int32_t)u * (1.0f / 2147483648.0f);
            }
            x[(size_t)taps + i] = v;
        }
        if (a->frames) {
            extend(x + taps, -1, a->frames, taps / 2);
            extend(x + (size_t)taps + a->frames - 1, 1, a->frames, taps / 2 + 1);
        }
        size_t n = 0;
        int p = 0;
        for (size_t i = 0; i < out; ++i) {
            const float *c = co + (size_t)p * (size_t)taps, *z = x + (size_t)taps + n - (size_t)(taps / 2 - 1);
            float s[8] = {0};
            for (int k = 0; k < taps; k += 8) for (int j = 0; j < 8; ++j) s[j] += c[k + j] * z[k + j];
            o[i * (size_t)nch + (size_t)ch] = ((s[0] + s[4]) + (s[2] + s[6])) + ((s[1] + s[5]) + (s[3] + s[7]));
            p += M; n += (size_t)(p / L); p %= L;
        }
    }
    free(co); free(x); free(a->mem);
    a->mem = a->pcm = o; a->format = LXAAC_F32; a->frames = out; a->rate = rate;
    return 0;
}
