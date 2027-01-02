/* SPDX-License-Identifier: MIT */
/* lxaac - turn WAV, FLAC and AIFF files into AAC (.m4a or .aac). */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#include "../include/lxaac.h"
#include "../src/threads.h"
#include "cli.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <shellapi.h>
#else
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#define _stricmp strcasecmp
#endif

static const char help[] =
    "LX-AAC " LXAAC_VERSION " - makes AAC files (.m4a) from WAV, FLAC and AIFF\n"
    "\n"
    "  lxaac song.flac                    -> song.m4a, 128 kbit/s\n"
    "  lxaac -b 192 song.flac             -> 192 kbit/s\n"
    "  lxaac -b 192 Album                 -> every song in the folder \"Album\"\n"
    "  lxaac song.wav -o music.m4a        -> choose the name (.m4a or .aac) or a folder\n"
#ifdef _WIN32
    "  You can also drop files or folders onto lxaac.exe.\n"
#endif
    "\n"
    "Quality\n"
    "  -b, --bitrate N     kbit/s, all channels together (default: 64 per channel)\n"
    "                      stereo: 96 small, 128 good, 192 very good, 256 to be on the safe side\n"
    "  -q, --quality N     1 to 5, also steps like 2.5: constant quality, the bitrate follows the music\n"
    "                      stereo: 1 about 64, 2 96, 3 128, 4 192, 5 256 kbit/s\n"
    "  -s, --slow          better quality at the same bitrate, takes about 3 times as long\n"
    "  --lowpass HZ        cut off everything above, for example 16000\n"
    "                      (default: from the bitrate; stereo: 96 about 17000, from 128 to 256 19500)\n"
    "\n"
    "Files\n"
    "  -o, --output NAME   output file or folder; \"-\" writes to stdout\n"
    "  -y, --overwrite     replace files that exist (they are skipped otherwise)\n"
    "  -                   read from stdin\n"
    "\n"
    "Tags are taken over from the input. To set them yourself:\n"
    "  --title T  --artist A  --album A  --album-artist A  --date D  --genre G\n"
    "  --track 3/12  --disc 1/2  --composer C  --comment C  --cover PICTURE.jpg\n"
    "  --tag NAME=VALUE    any other tag, as often as you like, for example --tag \"MOOD=calm\"\n"
    "  --no-tags           leave all tags out\n"
    "\n"
    "Rarely needed\n"
    "  --rate HZ           sample rate of the output (default: that of the input, at most 48000)\n"
    "  --threads N         CPU threads (default: all but one)\n"
    "  --quiet             only report errors\n"
    "  --version, --help\n"
    "\n"
    "Other formats, through ffmpeg:\n"
    "  ffmpeg -i video.mkv -f wav - | lxaac - -o sound.m4a\n";

/* ------------------------------------------------------------------ system */

static double now(void) { struct timespec t; timespec_get(&t, TIME_UTC); return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec; }

#ifdef _WIN32
static SRWLOCK print_lock = SRWLOCK_INIT;
static void lock(void) { AcquireSRWLockExclusive(&print_lock); }
static void unlock(void) { ReleaseSRWLockExclusive(&print_lock); }

static wchar_t* wide(const char* s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t* w = malloc(sizeof *w * (size_t)(n > 0 ? n : 1));
    if (w) { w[0] = 0; MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n); }
    return w;
}
static char* narrow(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char* s = malloc((size_t)(n > 0 ? n : 1));
    if (s) { s[0] = 0; WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL); }
    return s;
}
static FILE* open_file(const char* name, const char* mode) {
    wchar_t *w = wide(name), *m = wide(mode);
    FILE* f = w && m ? _wfopen(w, m) : NULL;
    free(w); free(m);
    return f;
}
static int file_kind(const char* name) {                      /* 0 missing, 1 file, 2 folder */
    wchar_t* w = wide(name);
    const DWORD a = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
    free(w);
    return a == INVALID_FILE_ATTRIBUTES ? 0 : a & FILE_ATTRIBUTE_DIRECTORY ? 2 : 1;
}
static int move_file(const char* from, const char* to) {
    wchar_t *a = wide(from), *b = wide(to);
    const int ok = a && b && MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING);
    free(a); free(b);
    return ok;
}
static void remove_file(const char* n) { wchar_t* w = wide(n); if (w) _wremove(w); free(w); }
static int make_dir(const char* n) { wchar_t* w = wide(n); const int ok = w && CreateDirectoryW(w, NULL); free(w); return ok; }
#define IS_SEP(c) ((c) == '/' || (c) == '\\')
#else
#include <pthread.h>
static pthread_mutex_t print_lock = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&print_lock); }
static void unlock(void) { pthread_mutex_unlock(&print_lock); }
static FILE* open_file(const char* name, const char* mode) { return fopen(name, mode); }
static int file_kind(const char* name) { struct stat s; return stat(name, &s) ? 0 : S_ISDIR(s.st_mode) ? 2 : 1; }
static int move_file(const char* from, const char* to) { return !rename(from, to); }
static void remove_file(const char* n) { remove(n); }
static int make_dir(const char* n) { return !mkdir(n, 0777); }
#define IS_SEP(c) ((c) == '/')
#endif

static char* text(const char* fmt, ...) {
    va_list a, b;
    va_start(a, fmt); va_copy(b, a);
    const int n = vsnprintf(NULL, 0, fmt, a);
    char* s = malloc((size_t)n + 1);
    if (s) vsnprintf(s, (size_t)n + 1, fmt, b);
    va_end(a); va_end(b);
    if (!s) { fprintf(stderr, "out of memory\n"); exit(1); }
    return s;
}

/* NULL: *err says why */
static uint8_t* read_all(FILE* f, size_t* n, const char** err) {
    size_t cap = 1 << 20, len = 0;
    *err = "out of memory";
#ifdef _WIN32
    if (f != stdin && !_fseeki64(f, 0, SEEK_END)) { const long long z = _ftelli64(f); if (z > 0) cap = (size_t)z + 1; _fseeki64(f, 0, SEEK_SET); }
#else
    if (f != stdin && !fseeko(f, 0, SEEK_END)) { const off_t z = ftello(f); if (z > 0) cap = (size_t)z + 1; fseeko(f, 0, SEEK_SET); }
#endif
    setvbuf(f, NULL, _IONBF, 0);
    uint8_t* d = malloc(cap);
    while (d) {
        if (len == cap) {
            uint8_t* t = cap > ((size_t)-1) / 2 ? NULL : realloc(d, cap * 2);
            if (!t) { free(d); return NULL; }
            d = t; cap *= 2;
        }
        const size_t r = fread(d + len, 1, cap - len, f);
        if (!r) break;
        len += r;
    }
    if (d && ferror(f)) { *err = "cannot read the file"; free(d); return NULL; }
    *n = len;
    return d;
}

/* ------------------------------------------------------------------ list of files */

typedef struct { char *in, *out; int next; } work_item;       /* next: number for the next file that wants this name */
typedef struct { work_item* v; int n, cap, unread; } list;      /* unread: folders that could not be opened */

static void list_add(list* l, char* in) {
    if (l->n == l->cap) {
        l->cap = 2 * l->cap + 16;
        l->v = realloc(l->v, sizeof *l->v * (size_t)l->cap);
        if (!l->v) { fprintf(stderr, "out of memory\n"); exit(1); }
    }
    l->v[l->n].in = in; l->v[l->n].next = 2; l->v[l->n++].out = NULL;
}
static const char* base_name(const char* p) { const char* b = p; for (; *p; ++p) if (IS_SEP(*p)) b = p + 1; return b; }
static const char* extension(const char* p) { const char* e = strrchr(base_name(p), '.'); return e ? e : ""; }
static int is_audio(const char* n) {
    static const char* const e[] = {".wav", ".wave", ".flac", ".aif", ".aiff", ".aifc", ".rf64", ".bw64"};
    for (size_t i = 0; i < sizeof e / sizeof *e; ++i) if (!_stricmp(extension(n), e[i])) return 1;
    return 0;
}
static int by_name(const void* a, const void* b) { return strcmp(((const work_item*)a)->in, ((const work_item*)b)->in); }

static void folder_error(list* l, const char* dir) { fprintf(stderr, "%s: cannot open the folder\n", dir); l->unread++; }

static void add_folder(list* l, const char* dir, int depth) {
    const int first = l->n;
    if (depth > 32) { folder_error(l, dir); return; }
#ifdef _WIN32
    char* pat = text("%s\\*", dir);
    wchar_t* w = wide(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = w ? FindFirstFileW(w, &fd) : INVALID_HANDLE_VALUE;
    const DWORD e = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    free(pat); free(w);
    if (h == INVALID_HANDLE_VALUE) { if (e != ERROR_FILE_NOT_FOUND) folder_error(l, dir); return; }      /* not found: an empty drive */
    do {
        char *n = narrow(fd.cFileName), *p;
        if (!n || !strcmp(n, ".") || !strcmp(n, "..")) { free(n); continue; }
        p = text("%s\\%s", dir, n);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) add_folder(l, p, depth + 1); free(p); }
        else if (is_audio(n)) list_add(l, p); else free(p);
        free(n);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
#else
    DIR* d = opendir(dir);
    if (!d) { folder_error(l, dir); return; }
    for (struct dirent* e; (e = readdir(d)) != NULL; ) {
        struct stat s;
        if (e->d_name[0] == '.') continue;
        char* p = text("%s/%s", dir, e->d_name);
        if (lstat(p, &s)) { free(p); continue; }
        if (S_ISDIR(s.st_mode)) { add_folder(l, p, depth + 1); free(p); }
        else if (is_audio(e->d_name)) list_add(l, p); else free(p);
    }
    closedir(d);
#endif
    qsort(l->v + first, (size_t)(l->n - first), sizeof *l->v, by_name);
}

/* A name from the command line: file, folder, or on Windows a pattern like *.flac, which other systems expand themselves */
static int add_input(list* l, const char* name) {
    const int k = file_kind(name);
    const int before = l->n;
    if (k == 1) { list_add(l, text("%s", name)); return 1; }
    if (k == 2) {
        size_t n = strlen(name);
        char* d = text("%s", name);
        while (n > 1 && IS_SEP(d[n - 1]) && d[n - 2] != ':') d[--n] = 0;
        add_folder(l, d, 0); free(d);
        if (l->n == before) { fprintf(stderr, "%s: no WAV, FLAC or AIFF files in this folder\n", name); return 0; }
        return 1;
    }
#ifdef _WIN32
    if (strpbrk(name, "*?")) {
        wchar_t* w = wide(name);
        WIN32_FIND_DATAW fd;
        HANDLE h = w ? FindFirstFileW(w, &fd) : INVALID_HANDLE_VALUE;
        free(w);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                char* n = narrow(fd.cFileName);
                if (n && !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) list_add(l, text("%.*s%s", (int)(base_name(name) - name), name, n));
                free(n);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
            qsort(l->v + before, (size_t)(l->n - before), sizeof *l->v, by_name);
        }
        if (l->n > before) return 1;
    }
#endif
    fprintf(stderr, "%s: file not found\n", name);
    return 0;
}

/* Names of the output in a hash table. "A" and "a" count as the same, because they are on many systems. Returns the file
 * that has the name, or -1; then *slot is the place for it. */
static int find_name(const list* l, const int* table, size_t mask, const char* name, size_t* slot) {
    uint32_t h = 2166136261u;
    for (const char* c = name; *c; ++c) h = (h ^ (uint8_t)(*c >= 'A' && *c <= 'Z' ? *c + 32 : *c)) * 16777619u;
    size_t p = h & mask;
    for (; table[p] >= 0; p = (p + 1) & mask) if (!_stricmp(l->v[table[p]].out, name)) return table[p];
    *slot = p;
    return -1;
}

/* ------------------------------------------------------------------ one file */

typedef struct {
    list files;
    int bitrate, slow, lowpass, rate, threads, overwrite, quiet, no_tags;
    float quality;
    tags set;                 /* from the command line; an empty value removes the tag */
    int failed, skipped, done;
    double seconds;
} options;

static void report(options* o, int bad, const char* fmt, ...) {
    va_list a;
    if (o->quiet && !bad) return;
    va_start(a, fmt);
    lock(); vfprintf(stderr, fmt, a); fputc('\n', stderr); fflush(stderr); unlock();
    va_end(a);
}

/* 0 done, 1 skipped, -1 failed */
static int encode_file(options* o, const work_item* it, int threads) {
    const char *in = it->in, *out = it->out, *show = strcmp(in, "-") ? in : "stdin";
    const int to_stdout = !strcmp(out, "-"), adts = to_stdout || !_stricmp(extension(out), ".aac");
    const double t0 = now();
    const int kind = to_stdout ? 0 : file_kind(out);
    if (kind == 2) { report(o, 1, "%s: is a folder", out); return -1; }
    if (kind && !o->overwrite) { report(o, 0, "%s: exists already, skipped (-y replaces it)", out); return 1; }

    FILE* f = strcmp(in, "-") ? open_file(in, "rb") : stdin;
    size_t size = 0;
    const char* why;
#ifdef _WIN32
    if (f == stdin) _setmode(_fileno(stdin), _O_BINARY);
#endif
    if (!f) { report(o, 1, "%s: cannot open the file", show); return -1; }
    uint8_t* d = read_all(f, &size, &why);
    if (f != stdin) fclose(f);
    if (!d) { report(o, 1, "%s: %s", show, why); return -1; }
    audio a;
    if (audio_decode(d, size, &a)) {
        report(o, 1, "%s: %s%s", show, a.err, strstr(a.err, "not a WAV") ? "\n  Convert it with ffmpeg first:  ffmpeg -i INPUT -f wav - | lxaac - -o OUTPUT.m4a" : "");
        return -1;
    }
    /* above 48 kHz there is nothing to hear; odd rates do not exist in AAC */
    static const int rates[] = {48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000};
    int rate = o->rate;
    if (!rate) {
        rate = a.rate > 48000 ? (a.rate % 11025 == 0 ? 44100 : 48000) : a.rate;
        for (int i = 8; i >= 0; --i) if (rates[i] >= rate) { rate = rates[i]; break; }
    }
    const int rate_in = a.rate;
    if (audio_layout(&a) || audio_resample(&a, rate)) { report(o, 1, "%s: %s", show, a.err); audio_free(&a); return -1; }

    lxaac_config cfg;
    lxaac_config_init(&cfg, a.rate, a.channels);
    cfg.format = a.format; cfg.slow = o->slow; cfg.lowpass = o->lowpass; cfg.quality = o->quality; cfg.adts = adts; cfg.threads = threads;
    if (o->bitrate) cfg.bitrate = o->bitrate;
    lxaac_stream s;
    lxaac_info info;
    const int e = lxaac_encode_all(&cfg, a.pcm, a.frames, &s, &info);
    const uint64_t frames = a.frames;
    free(a.mem); a.mem = a.pcm = NULL;
    if (e) { report(o, 1, "%s: %s", show, lxaac_strerror(e)); audio_free(&a); return -1; }

    if (o->no_tags) tags_free(&a.tag);
    tags_set(&a.tag, "ENCODER", ""); tags_set(&a.tag, "ENCODED-BY", "");               /* these spoke of the input */
    for (int i = 0; i < o->set.n; ++i) {
        const char* k = o->set.t[i].key;
        tags_set(&a.tag, k, "");
        if (!strcmp(k, "ALBUMARTIST")) tags_set(&a.tag, "ALBUM ARTIST", "");       /* other names of the same tag */
        if (!strcmp(k, "DATE")) tags_set(&a.tag, "YEAR", "");
        if (!strcmp(k, "TRACKTOTAL")) tags_set(&a.tag, "TOTALTRACKS", "");
        if (!strcmp(k, "DISCTOTAL")) tags_set(&a.tag, "TOTALDISCS", "");
    }
    for (int i = 0; i < o->set.n; ++i) tags_add(&a.tag, o->set.t[i].key, strlen(o->set.t[i].key), o->set.t[i].value, strlen(o->set.t[i].value));
    if (o->set.cover) { free(a.tag.cover); a.tag.cover = NULL; tags_cover(&a.tag, o->set.cover, o->set.cover_size); }

    /* written under another name first, so a broken file never looks like a finished one */
    char* part = to_stdout ? NULL : text("%s.part", out);
    f = to_stdout ? stdout : open_file(part, "wb");
    int ok = f != NULL;
    const double secs = (double)frames / a.rate, kbps = (double)s.size * 8 * a.rate / LXAAC_FRAME_SIZE / (double)s.packets / 1000;
    if (ok && adts) ok = fwrite(s.data, 1, s.size, f) == s.size;
    else if (ok) {
        const m4a_track t = {a.rate, a.channels, (int)(kbps * 1000), info.asc, info.asc_size, s.data, s.size, s.packet_size, s.packets, frames, &a.tag};
        ok = !m4a_write(f, &t);
    }
    if (f) ok &= !fflush(f);
    if (f && !to_stdout) ok &= !fclose(f);
    if (ok && !to_stdout) ok = move_file(part, out);
    if (!ok) { report(o, 1, "%s: cannot write the file", to_stdout ? "stdout" : out); if (part) remove_file(part); }
    else {
        char extra[48] = "";
        if (rate_in != a.rate) snprintf(extra, sizeof extra, ", %g -> %g kHz", rate_in / 1000.0, a.rate / 1000.0);
        report(o, 0, "%s -> %s  (%d:%02d, %.0f kbit/s%s, %.1f MB, %.2f s)", base_name(show), to_stdout ? "stdout" : base_name(out), (int)(secs / 60), (int)secs % 60, kbps, extra,
               (double)s.size / 1e6, now() - t0);
        lock(); o->seconds += secs; unlock();
    }
    lxaac_stream_free(&s); audio_free(&a); free(part);
    return ok ? 0 : -1;
}

static void task(void* v, int w, int i) {
    options* o = v;
    (void)w;
    const int r = encode_file(o, &o->files.v[i], o->threads);
    lock(); if (r < 0) o->failed++; else if (r) o->skipped++; else o->done++; unlock();
}

/* ------------------------------------------------------------------ command line */

static int number(const char* s, double* v) { char* e; *v = strtod(s, &e); if (*e == 'k' || *e == 'K') ++e; return e != s && !*e; }

/* "NAME=VALUE" -> the name as FLAC files have it, or NULL */
static char* tag_name(const char* s) {
    static const char* const same[][2] = {{"YEAR", "DATE"}, {"ALBUM ARTIST", "ALBUMARTIST"}, {"TOTALTRACKS", "TRACKTOTAL"}, {"TOTALDISCS", "DISCTOTAL"}};
    const char* eq = strchr(s, '=');
    if (!eq || eq == s) return NULL;
    char* n = text("%.*s", (int)(eq - s), s);
    for (char* c = n; *c; ++c) {
        if (*c < 32 || *c > 126) { free(n); return NULL; }
        if (*c >= 'a' && *c <= 'z') *c -= 32;
    }
    for (size_t k = 0; k < sizeof same / sizeof *same; ++k) if (!strcmp(n, same[k][0])) { free(n); return text("%s", same[k][1]); }
    return n;
}

static int run(int argc, char** argv) {
    static const struct { const char *opt, *key; } tag_opt[] = {
        {"--title", "TITLE"}, {"--artist", "ARTIST"}, {"--album", "ALBUM"}, {"--album-artist", "ALBUMARTIST"}, {"--date", "DATE"}, {"--year", "DATE"},
        {"--genre", "GENRE"}, {"--track", "TRACKNUMBER"}, {"--disc", "DISCNUMBER"}, {"--composer", "COMPOSER"}, {"--comment", "COMMENT"}};
    static options O, *o = &O;
    const char* output = NULL;
    int missing = 0, only_files = 0, inputs = 0, folders = 0;
    memset(o, 0, sizeof *o);
    if (argc < 2) { fputs(help, stdout); return 2; }
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        double v = 0;
        int k = 0;
#define IS(s, l) (!strcmp(a, s) || !strcmp(a, l))
        if (only_files || a[0] != '-' || !a[1]) {
            if (!strcmp(a, "-")) list_add(&o->files, text("-")); else { folders += file_kind(a) == 2; missing += !add_input(&o->files, a); }
            ++inputs;
            continue;
        }
        if (!strcmp(a, "--")) { only_files = 1; continue; }
        if (IS("-h", "--help")) { fputs(help, stdout); return 0; }
        if (IS("-V", "--version")) { printf("LX-AAC %s\n", lxaac_version()); return 0; }
        if (IS("-s", "--slow")) { o->slow = 1; continue; }
        if (IS("-y", "--overwrite")) { o->overwrite = 1; continue; }
        if (!strcmp(a, "--quiet")) { o->quiet = 1; continue; }
        if (!strcmp(a, "--no-tags")) { o->no_tags = 1; continue; }
        char opt[32];
        const char* eq = a[1] == '-' ? strchr(a, '=') : NULL;       /* --option=value is the same as --option value */
        if (eq) { snprintf(opt, sizeof opt, "%.*s", (int)(eq - a), a); a = opt; }
        while (k < (int)(sizeof tag_opt / sizeof *tag_opt) && strcmp(a, tag_opt[k].opt)) ++k;
        const int is_tag = k < (int)(sizeof tag_opt / sizeof *tag_opt);
        const int is_num = IS("-b", "--bitrate") || !strcmp(a, "--kbps") || IS("-q", "--quality") || !strcmp(a, "--lowpass") || !strcmp(a, "--rate") || !strcmp(a, "--threads");
        if (!is_tag && !is_num && !IS("-o", "--output") && strcmp(a, "--cover") && strcmp(a, "--tag") && strcmp(a, "--cpu")) { fprintf(stderr, "unknown option: %s   (lxaac --help shows all)\n", a); return 2; }
        if (!eq && i + 1 >= argc) { fprintf(stderr, "%s needs a value   (lxaac --help shows an example)\n", a); return 2; }
        const char* x = eq ? eq + 1 : argv[++i];
        if (is_num && !number(x, &v)) { fprintf(stderr, "%s: \"%s\" is not a number\n", a, x); return 2; }
        if (is_tag || !strcmp(a, "--tag")) {
            char* name = is_tag ? text("%s", tag_opt[k].key) : tag_name(x);
            if (!name) { fprintf(stderr, "--tag: give NAME=VALUE, for example --tag \"MOOD=calm\"; the name in plain letters\n"); return 2; }
            tag* t = realloc(o->set.t, sizeof *t * (size_t)(o->set.n + 1));
            if (!t) return 1;
            o->set.t = t; t[o->set.n].key = name; t[o->set.n++].value = text("%s", is_tag ? x : strchr(x, '=') + 1);
        } else if (IS("-o", "--output")) output = x;
        else if (!strcmp(a, "--cpu")) { if (!lxaac_set_cpu(x)) { fprintf(stderr, "--cpu %s: not available here\n", x); return 2; } }
        else if (!strcmp(a, "--cover")) {
            FILE* f = open_file(x, "rb");
            const char* why;
            uint8_t* d = f ? read_all(f, &o->set.cover_size, &why) : NULL;
            if (f) fclose(f);
            if (!d || !is_image(d, o->set.cover_size)) { fprintf(stderr, "--cover: \"%s\" is not a readable JPEG or PNG file\n", x); return 2; }
            o->set.cover = d;
        } else if (IS("-q", "--quality")) {
            if (v < 1 || v > 5) { fprintf(stderr, "-q: the quality goes from 1 (small) to 5 (best)\n"); return 2; }
            o->quality = (float)v; o->bitrate = 0;
        } else if (!strcmp(a, "--lowpass")) { if (v < 500 || v > 48000) { fprintf(stderr, "--lowpass: give a frequency in Hz, for example 16000\n"); return 2; } o->lowpass = (int)v; }
        else if (!strcmp(a, "--threads")) { if (v < 1) { fprintf(stderr, "--threads: at least 1\n"); return 2; } o->threads = (int)(v > 256 ? 256 : v); }
        else if (!strcmp(a, "--rate")) {
            static const int ok[] = {48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 88200, 96000, 64000};
            for (int q = 0; q < 12; ++q) if (ok[q] == (int)v) o->rate = ok[q];
            if (!o->rate) { fprintf(stderr, "--rate: AAC has 8000 11025 12000 16000 22050 24000 32000 44100 48000 64000 88200 96000 Hz\n"); return 2; }
        } else {
            if (v > 2000) v /= 1000;                          /* somebody gave bit/s */
            if (v < 8 || v > 1700) { fprintf(stderr, "-b: give the bitrate in kbit/s, for example 128\n"); return 2; }
            o->bitrate = (int)(v * 1000 + 0.5); o->quality = 0;
        }
    }
    if (!inputs) { fprintf(stderr, "no input file   (example: lxaac song.flac)\n"); return 2; }

    const int out_dir = output && strcmp(output, "-") && (file_kind(output) == 2 || (*output && IS_SEP(output[strlen(output) - 1])) || ((o->files.n > 1 || folders) && !*extension(output)));
    if (output && !out_dir && o->files.n > 1) { fprintf(stderr, "-o: with several input files, give a folder\n"); return 2; }
    if (out_dir && file_kind(output) != 2 && !make_dir(output)) { fprintf(stderr, "-o: cannot create the folder %s\n", output); return 1; }
    if (output && !out_dir && strcmp(output, "-") && _stricmp(extension(output), ".m4a") && _stricmp(extension(output), ".mp4") && _stricmp(extension(output), ".aac")) {
        fprintf(stderr, "-o: the name must end in .m4a or .aac\n"); return 2;
    }
    size_t names = 16, slot = 0;
    while (names < 2 * (size_t)o->files.n) names *= 2;
    int* table = malloc(names * sizeof *table);
    if (!table) { fprintf(stderr, "out of memory\n"); return 1; }
    for (size_t i = 0; i < names; ++i) table[i] = -1;
    for (int i = 0; i < o->files.n; ++i) {
        work_item* w = &o->files.v[i];
        const char *n = strcmp(w->in, "-") ? w->in : "stdin", *b = out_dir ? base_name(n) : n;
        if (output && !out_dir) { w->out = text("%s", output); continue; }
        if (!output && !strcmp(w->in, "-")) { w->out = text("-"); continue; }
        const int stem = (int)(strlen(b) - strlen(extension(b)));
        const char *dir = out_dir ? output : "", *sep = out_dir && !IS_SEP(output[strlen(output) - 1]) ? "/" : "";
        w->out = text("%s%s%.*s.m4a", dir, sep, stem, b);
        if (find_name(&o->files, table, names - 1, w->out, &slot) >= 0) {        /* taken: keep the extension, then count */
            free(w->out);
            w->out = text("%s%s%s.m4a", dir, sep, b);
            const int first = find_name(&o->files, table, names - 1, w->out, &slot);
            for (int j = first; j >= 0; j = find_name(&o->files, table, names - 1, w->out, &slot)) {
                free(w->out);
                w->out = text("%s%s%s (%d).m4a", dir, sep, b, o->files.v[first].next++);
            }
        }
        table[slot] = i;
    }
    free(table);
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    const double t0 = now();
    int threads = o->threads ? o->threads : lxa_cpu_count() - 1;
    if (threads < 1) threads = 1;
    const int jobs = threads < o->files.n ? threads : o->files.n > 0 ? o->files.n : 1;       /* files at the same time */
    o->threads = threads / jobs;
    flac_init();
    lxa_pool* p = lxa_pool_new(jobs);
    if (!p) { fprintf(stderr, "out of memory\n"); return 1; }
    lxa_parallel(p, o->files.n, 1, task, o);
    lxa_pool_free(p);
    if (o->files.n > 1 && !o->quiet) {
        fprintf(stderr, "%d of %d files done", o->done, o->files.n);
        if (o->skipped) fprintf(stderr, ", %d skipped", o->skipped);
        if (o->failed) fprintf(stderr, ", %d failed", o->failed);
        const double t = now() - t0;
        fprintf(stderr, " (%.1f s", t);
        if (o->done && t > 0) fprintf(stderr, ", %.0f times faster than playing them", o->seconds / t);
        fprintf(stderr, ")\n");
    }
    for (int i = 0; i < o->files.n; ++i) { free(o->files.v[i].in); free(o->files.v[i].out); }
    free(o->files.v); tags_free(&o->set);
    return o->failed || missing || o->files.unread ? 1 : 0;
}

int main(int argc, char** argv) {
#ifdef _WIN32
    int n = 0;
    LPWSTR* w = CommandLineToArgvW(GetCommandLineW(), &n);
    char** u = w ? calloc((size_t)n + 1, sizeof *u) : NULL;
    if (u) { for (int i = 0; i < n; ++i) u[i] = narrow(w[i]); argc = n; argv = u; }
    const UINT cp = GetConsoleOutputCP();
    SetConsoleOutputCP(CP_UTF8);
    const int r = run(argc, argv);
    DWORD pid[2];
    if (GetConsoleProcessList(pid, 2) == 1 && _isatty(_fileno(stdin))) {      /* started by a double click or by dropping files on it */
        fprintf(stderr, "\nPress Enter to close this window.");
        getchar();
    }
    if (cp) SetConsoleOutputCP(cp);
    if (u) for (int i = 0; i < n; ++i) free(u[i]);
    free(u); if (w) LocalFree(w);
    return r;
#else
    return run(argc, argv);
#endif
}
