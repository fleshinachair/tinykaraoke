/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "library.h"
#include "miniz.h"
#include "lrc.h"
#include "midikar.h"
#include "ustar.h"
#include "ustar_cdg.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

int kar_strcasecmp(const char *a, const char *b)
{
    for (;; a++, b++) {
        int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb || !ca) return ca - cb;
    }
}

int kar_has_ext(const char *name, const char *ext)
{
    size_t n = strlen(name), m = strlen(ext);
    return n > m && kar_strcasecmp(name + n - m, ext) == 0;
}

int kar_read_file(const char *path, uint8_t **data, size_t *len, size_t max)
{
    *data = NULL;
    *len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long sz = ftell(f);
    if (sz < 0 || (size_t)sz > max) { fclose(f); return -1; }
    rewind(f);
    uint8_t *buf = malloc(sz > 0 ? (size_t)sz : 1);
    if (!buf) { fclose(f); return -1; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) { free(buf); return -1; }
    *data = buf;
    *len = got;
    return 0;
}

/* ------------------------------------------------------------------ scan */
typedef struct {
    kar_entry *e;
    int n, cap, skipped, skipped_midi;
} scan_t;

static kar_entry *push_entry(scan_t *s)
{
    if (s->n >= KAR_MAX_SONGS) return NULL;
    if (s->n == s->cap) {
        int nc = s->cap ? s->cap * 2 : 256;
        kar_entry *ne = realloc(s->e, (size_t)nc * sizeof(kar_entry));
        if (!ne) return NULL;
        s->e = ne;
        s->cap = nc;
    }
    kar_entry *e = &s->e[s->n++];
    memset(e, 0, sizeof(*e));
    return e;
}

static void stem_of(const char *file, char *out, size_t cap)
{
    snprintf(out, cap, "%s", file);
    char *dot = strrchr(out, '.');
    if (dot && dot != out) *dot = '\0';
}

static int join(char *out, size_t cap, const char *dir, const char *name)
{
    int n = snprintf(out, cap, "%s/%s", dir, name);
    return n > 0 && (size_t)n < cap;
}

static const char *const k_audio_ext[] = { ".mp3", ".ogg", ".flac", ".wav" };
#define N_AUDIO_EXT 4
/* which of them the file is, or -1 */
static int audio_ext(const char *name)
{
    for (int x = 0; x < N_AUDIO_EXT; x++) if (kar_has_ext(name, k_audio_ext[x])) return x;
    return -1;
}

/* the one of the n names called `stem` and ending in ext, or -1 */
static int find_name(char **names, int n, const char *stem, const char *ext)
{
    char other[KAR_NAME_MAX * 2];
    for (int j = 0; j < n; j++) {
        if (!kar_has_ext(names[j], ext)) continue;
        stem_of(names[j], other, sizeof(other));
        if (kar_strcasecmp(stem, other) == 0) return j;
    }
    return -1;
}

static int lrc_ok(const char *path)
{
    uint8_t *b;
    size_t n;
    if (kar_read_file(path, &b, &n, LRC_MAX_FILE) != 0) return 0;
    const int ok = lrc_is(b, n);
    free(b);
    return ok;
}

/* An UltraStar chart names[ti]: add it if its audio is in the folder. Returns the audio's index, or -1. */
static int scan_ustar(scan_t *s, const char *dir, char **names, int nn, int ti)
{
    char tpath[KAR_PATH_MAX];
    if (!join(tpath, sizeof(tpath), dir, names[ti])) return -1;
    struct stat st;
    if (stat(tpath, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || (size_t)st.st_size > USTAR_MAX_FILE) return -1;
    uint8_t *buf;
    size_t len;
    if (kar_read_file(tpath, &buf, &len, USTAR_MAX_FILE) != 0) return -1;
    ustar_hdr h;
    const int ok = ustar_header(buf, len, &h);
    free(buf);
    if (!ok) return -1;
    const char *want = strrchr(h.audio, '/');                  /* the audio sits beside the chart: drop any folder */
    want = want ? want + 1 : h.audio;
    const char *bs = strrchr(want, '\\');
    want = bs ? bs + 1 : want;
    int au = -1;
    for (int j = 0; j < nn && au < 0; j++)
        if (kar_strcasecmp(names[j], want) == 0) au = j;
    if (au < 0) {                                              /* named .mp3 but shipped as .ogg, and the like */
        char stem[KAR_NAME_MAX * 2];
        stem_of(want, stem, sizeof(stem));
        static const char *const ext[] = { ".ogg", ".mp3", ".flac", ".wav" };
        for (int x = 0; x < 4 && au < 0; x++)
            for (int j = 0; j < nn && au < 0; j++) {
                char other[KAR_NAME_MAX * 2];
                if (kar_has_ext(names[j], ext[x])) {
                    stem_of(names[j], other, sizeof(other));
                    if (kar_strcasecmp(stem, other) == 0) au = j;
                }
            }
    }
    if (au < 0) return -1;
    char apath[KAR_PATH_MAX];
    struct stat sa;
    if (!join(apath, sizeof(apath), dir, names[au]) || stat(apath, &sa) != 0 || !S_ISREG(sa.st_mode)) return -1;
    kar_entry *e = push_entry(s);
    if (!e) return au;
    e->kind = KAR_KIND_USTAR;
    e->bytes = (uint32_t)st.st_size + (uint32_t)sa.st_size;
    if (h.artist[0] && h.title[0]) snprintf(e->name, sizeof(e->name), "%s - %s", h.artist, h.title);
    else stem_of(names[ti], e->name, sizeof(e->name));
    snprintf(e->path, sizeof(e->path), "%s", tpath);
    snprintf(e->cdg_path, sizeof(e->cdg_path), "%s", apath);
    return au;
}

/* A MIDI file with lyrics: add it. */
static void scan_midi(scan_t *s, const char *path, const char *file, off_t size)
{
    if (size <= 0 || (size_t)size > MK_MAX_FILE) return;
    uint8_t *buf;
    size_t len;
    if (kar_read_file(path, &buf, &len, MK_MAX_FILE) != 0) return;
    mk_song *m = mk_parse(buf, len, NULL, 0);
    free(buf);
    if (!m) return;
    if (m->lyrics) {
        kar_entry *e = push_entry(s);
        if (e) {
            e->kind = KAR_KIND_MIDI;
            e->bytes = (uint32_t)size;
            char stem[KAR_NAME_MAX];
            stem_of(file, stem, sizeof(stem));
            mk_name(m, stem);
            kar_tidy_name(m->lyrics->hdr.artist);
            kar_tidy_name(m->lyrics->hdr.title);
            const ustar_hdr *h = &m->lyrics->hdr;
            if (h->artist[0] && h->title[0]) snprintf(e->name, sizeof(e->name), "%s - %s", h->artist, h->title);
            else snprintf(e->name, sizeof(e->name), "%s", h->title[0] ? h->title : stem);
            snprintf(e->path, sizeof(e->path), "%s", path);
        }
    } else s->skipped_midi++;
    mk_free(m);
}

static void scan_dir(scan_t *s, const char *dir, int depth)
{
    DIR *d = opendir(dir);
    if (!d) return;
    /* collect names first: loose pairs need to see the whole folder */
    char **names = NULL;
    int nn = 0, cap = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;          /* ., .., hidden files, macOS ._ forks */
        if (nn == cap) {
            int nc = cap ? cap * 2 : 64;
            char **nb = realloc(names, (size_t)nc * sizeof(char *));
            if (!nb) break;
            names = nb;
            cap = nc;
        }
        names[nn] = malloc(strlen(de->d_name) + 1);
        if (!names[nn]) break;
        strcpy(names[nn], de->d_name);
        nn++;
    }
    closedir(d);

    /* UltraStar charts first: the audio they name is theirs, not a loose .mp3 missing its .cdg */
    char *claimed = calloc((size_t)(nn ? nn : 1), 1);
    char path[KAR_PATH_MAX];
    int charts = 0;
    for (int i = 0; i < nn && claimed; i++) {
        if (!kar_has_ext(names[i], ".txt")) continue;
        const int au = scan_ustar(s, dir, names, nn, i);
        if (au >= 0) { claimed[au] = 1; charts++; }
    }
    for (int i = 0; i < nn; i++) {
        const char *nm = names[i];
        if (!join(path, sizeof(path), dir, nm)) continue;
        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < KAR_SCAN_DEPTH) scan_dir(s, path, depth + 1);
            continue;
        }
        if (kar_has_ext(nm, ".zip")) {
            kar_entry *e = push_entry(s);
            if (!e) break;
            e->kind = KAR_KIND_ZIP;
            e->bytes = (uint32_t)st.st_size;
            stem_of(nm, e->name, sizeof(e->name));
            snprintf(e->path, sizeof(e->path), "%s", path);
        } else if (kar_has_ext(nm, ".kar") || kar_has_ext(nm, ".mid") || kar_has_ext(nm, ".midi")) {
            scan_midi(s, path, nm, st.st_size);
        } else if (audio_ext(nm) >= 0) {
            char stem[KAR_NAME_MAX * 2], lpath[KAR_PATH_MAX];
            const int x = audio_ext(nm);
            int twin = 0;                            /* the same song as an .mp3 too: that one is the song */
            stem_of(nm, stem, sizeof(stem));
            for (int y = 0; y < x && !twin; y++) twin = find_name(names, nn, stem, k_audio_ext[y]) >= 0;
            if (twin) continue;
            int found = find_name(names, nn, stem, ".cdg");
            if (found < 0 && (!claimed || !claimed[i])) {
                found = find_name(names, nn, stem, ".lrc");
                if (found >= 0 && (!join(lpath, sizeof(lpath), dir, names[found]) || !lrc_ok(lpath))) found = -1;
            }
            /* beside a chart other audio is likely its instrumental or vocals */
            if (found < 0) { if ((!claimed || !claimed[i]) && (!x || !charts)) s->skipped++; continue; }
            kar_entry *e = push_entry(s);
            if (!e) break;
            e->kind = KAR_KIND_LOOSE;
            e->bytes = (uint32_t)st.st_size;
            snprintf(e->name, sizeof(e->name), "%s", stem);
            snprintf(e->path, sizeof(e->path), "%s", path);
            if (!join(e->cdg_path, sizeof(e->cdg_path), dir, names[found])) s->n--;
        }
    }
    for (int i = 0; i < nn; i++) free(names[i]);
    free(names);
    free(claimed);
}

/* s starts with label (case aside), then a colon: how many bytes to drop with the spaces after it, else 0 */
static size_t label_len(const char *s, const char *label)
{
    size_t n = 0;
    while (label[n] && (s[n] | 32) == label[n]) n++;
    if (label[n] || s[n] != ':') return 0;
    n++;
    while (s[n] == ' ') n++;
    return s[n] ? n : 0;                                          /* a label with nothing after it stays */
}

static size_t rtrim_to(const char *s, size_t n) { while (n && s[n - 1] == ' ') n--; return n; }
static int is_year(const char *p)
{
    return ((p[0] == '1' && p[1] == '9') || (p[0] == '2' && p[1] == '0')) && isdigit((unsigned char)p[2]) && isdigit((unsigned char)p[3]);
}
/* where the last word starts: after a space or a closing bracket */
static size_t word_start(const char *s, size_t n)
{
    while (n && s[n - 1] != ' ' && s[n - 1] != ')' && s[n - 1] != ']') n--;
    return n;
}
/* a key as a tune's tag gives it ("C", "Am", "F#", "Db") or a karaoke tag ("K1") */
static int is_tag(const char *p, size_t len)
{
    if (len == 2 && p[0] == 'K' && isdigit((unsigned char)p[1])) return 1;
    if (len < 1 || len > 3 || p[0] < 'A' || p[0] > 'G') return 0;
    size_t i = 1;
    if (i < len && (p[i] == '#' || p[i] == 'b')) i++;
    if (i < len && p[i] == 'm') i++;
    return i == len;
}
/* the text before a year that ends at n (in brackets, or bare after a space or a bracket): its length, or SIZE_MAX */
static size_t before_year(const char *s, size_t n)
{
    n = rtrim_to(s, n);
    if (n >= 6 && ((s[n - 1] == ')' && s[n - 6] == '(') || (s[n - 1] == ']' && s[n - 6] == '[')) && is_year(s + n - 5)) return rtrim_to(s, n - 6);
    if (n >= 5 && is_year(s + n - 4) && (s[n - 5] == ' ' || s[n - 5] == ')' || s[n - 5] == ']')) return s[n - 5] == ' ' ? rtrim_to(s, n - 5) : n - 4;
    return SIZE_MAX;
}

void kar_tidy_name(char *name)
{
    /* underscores are spaces, spaces are single and not at the ends; "Artist- Title" is "Artist - Title" when nothing else splits it */
    {
        char *w = name;
        int sp = 1;
        for (const char *r = name; *r; r++) {
            const char c = *r == '_' ? ' ' : *r;
            if (c == ' ') { if (!sp) *w++ = ' '; sp = 1; } else { *w++ = c; sp = 0; }
        }
        while (w > name && w[-1] == ' ') w--;
        *w = '\0';
    }
    if (!strstr(name, " - ")) {
        char *d = strstr(name, "- ");
        if (d && d > name && isalnum((unsigned char)d[-1]) && strlen(name) < 90) {                 /* every buffer given is 96 or more */
            memmove(d + 2, d + 1, strlen(d + 1) + 1);
            d[0] = ' ';
            d[1] = '-';
        }
    }
    char *part = name;
    for (;;) {                                                    /* "Artist:" and "Title:" labels */
        char *dash = strstr(part, " - ");
        size_t drop = label_len(part, "artist") + label_len(part, "title");
        if (drop) memmove(part, part + drop, strlen(part + drop) + 1);
        if (dash) dash = strstr(part, " - ");
        if (!dash) break;
        part = dash + 3;
    }
    /* a year at the very end, in brackets or bare, with a key or karaoke tag after it ("(1978) Am", "2021 F", "(2020)C", "1983 Db 1") */
    size_t n = rtrim_to(name, strlen(name)), cut = n;
    size_t t = word_start(name, n);
    if (n - t == 1 && isdigit((unsigned char)name[t])) {
        const size_t m = rtrim_to(name, t), u = word_start(name, m);
        if (is_tag(name + u, m - u)) cut = u;
    } else if (is_tag(name + t, n - t)) cut = t;
    const size_t y = before_year(name, cut);
    if (y != SIZE_MAX && y && name[y - 1] != '-') name[y] = '\0';  /* "Abba - (1974)": the year is the title */
}

static int up(char c) { return c >= 'A' && c <= 'Z'; }
static int dig(char c) { return c >= '0' && c <= '9'; }

const char *kar_sort_name(const char *name)
{
    /* the disc code, as ui.js's splitName has it: two capitals or more, a number somewhere, then " - " */
    const char *p = name;
    while (up(*p)) p++;
    if (p - name >= 2) {
        int num = 0;
        for (; up(*p) || dig(*p); p++) num |= dig(*p);
        if (*p && strchr("-_. ", *p) && dig(p[1])) for (p++, num = 1; up(*p) || dig(*p); p++) {}
        while (*p == ' ') p++;
        if (num && p[0] == '-' && p[1] == ' ') {
            for (p++; *p == ' '; p++) {}
            if (strstr(p, " - ")) name = p;
        }
    }
    if ((name[0] | 32) == 't' && (name[1] | 32) == 'h' && (name[2] | 32) == 'e' && name[3] == ' ' && name[4]) name += 4;
    return name;
}

/* 0 before a, 1-26 the letter, 27 after z (other alphabets): rises with the sort */
static int letter(const kar_entry *e)
{
    const int c = tolower((unsigned char)kar_sort_name(e->name)[0]);
    return c < 'a' ? 0 : c > 'z' ? 27 : c - 'a' + 1;
}

/* the first song whose letter is l or later */
static int letter_at(const kar_library *lib, int l)
{
    int lo = 0, hi = lib->count;
    while (lo < hi) { const int m = (lo + hi) / 2; if (letter(&lib->e[m]) < l) lo = m + 1; else hi = m; }
    return lo;
}

int kar_letter_jump(const kar_library *lib, int i, int dir)
{
    if (i < 0 || i >= lib->count) return i;
    const int l = letter(&lib->e[i]);
    if (dir > 0) { const int n = letter_at(lib, l + 1); return n < lib->count ? n : i; }
    const int own = letter_at(lib, l);
    return own < i || !own ? own : letter_at(lib, letter(&lib->e[own - 1]));
}

static int cmp_entry(const void *a, const void *b)
{
    const kar_entry *x = a, *y = b;
    int c = kar_strcasecmp(kar_sort_name(x->name), kar_sort_name(y->name));
    if (!c) c = kar_strcasecmp(x->name, y->name);
    return c ? c : strcmp(x->path, y->path);
}

int kar_json_escape(char *out, int cap, const char *s)
{
    int n = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (n + 3 > cap) { if (cap > 0) out[cap - 1] = '\0'; return -1; }
        if (c == '"' || c == '\\') out[n++] = '\\';
        out[n++] = c < 0x20 ? ' ' : (char)c;
    }
    if (n >= cap) return -1;
    out[n] = '\0';
    return n;
}

static void build_list(kar_library *lib)
{
    lib->list = malloc(KAR_LIST_MAX);
    if (!lib->list) return;
    int n = 0;
    for (int i = 0; i < lib->count; i++) {
        char one[KAR_NAME_MAX * 2 + 1];
        int len = kar_json_escape(one, (int)sizeof(one), lib->e[i].name);
        if (len < 0 || n + len + 3 > KAR_LIST_MAX) break;
        if (i) { lib->list[n++] = '\\'; lib->list[n++] = 'n'; }
        memcpy(lib->list + n, one, (size_t)len);
        n += len;
    }
    lib->list[n] = '\0';
    lib->list_len = n;
}

kar_library *kar_library_scan(const char *const *dirs, int ndirs)
{
    scan_t s = {0};
    for (int i = 0; i < ndirs; i++) if (dirs[i] && dirs[i][0]) scan_dir(&s, dirs[i], 1);
    for (int i = 0; i < s.n; i++) kar_tidy_name(s.e[i].name);
    if (s.n > 1) qsort(s.e, (size_t)s.n, sizeof(kar_entry), cmp_entry);
    kar_library *lib = calloc(1, sizeof(*lib));
    if (!lib) { free(s.e); return NULL; }
    lib->count = s.n;
    lib->skipped_mp3 = s.skipped;
    lib->skipped_midi = s.skipped_midi;
    lib->e = s.e;
    lib->keys = malloc((size_t)(s.n ? s.n : 1) * sizeof(*lib->keys));
    if (!lib->keys) { free(s.e); free(lib); return NULL; }
    for (int i = 0; i < s.n; i++) {
        atomic_init(&lib->keys[i], (signed char)KAR_KEY_UNKNOWN);
        uint64_t h = 14695981039346656037ull;                    /* FNV-1a of the path, then the size */
        for (const char *p = s.e[i].path; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ull; }
        for (int b = 0; b < 4; b++) { h ^= s.e[i].bytes >> (8 * b) & 255u; h *= 1099511628211ull; }
        s.e[i].id = h;
    }
    build_list(lib);
    return lib;
}

void kar_library_free(kar_library *lib)
{
    if (!lib) return;
    free(lib->e);
    free(lib->list);
    free((void *)lib->keys);
    free(lib);
}

/* ------------------------------------------------------------------ song files */
static void set_err(char *err, int errlen, const char *msg)
{
    if (err && errlen > 0) snprintf(err, (size_t)errlen, "%s", msg);
}

static int zip_extract(mz_zip_archive *z, int idx, uint8_t **out, size_t *len)
{
    size_t n = 0;
    void *p = mz_zip_reader_extract_to_heap(z, (mz_uint)idx, &n, 0);
    if (!p) return -1;
    /* hand back a malloc() block so every caller frees the same way */
    uint8_t *b = malloc(n ? n : 1);
    if (!b) { mz_free(p); return -1; }
    memcpy(b, p, n);
    mz_free(p);
    *out = b;
    *len = n;
    return 0;
}

/* The CD+G for an UltraStar chart (and what's wrong with it, if it can't be used). */
static char *words_json(const ustar_song *u);

static void take_words(kar_extra *x, const ustar_song *u)
{
    x->words = words_json(u);
    x->lines = malloc((size_t)(u->n_lines ? u->n_lines : 1) * sizeof(*x->lines));
    for (int l = 0; l < u->n_lines && x->lines; l++) {
        const uint32_t a = u->line_first[l], b = u->line_first[l + 1];
        if (b <= a) continue;
        x->lines[x->n_lines][0] = u->notes[a].t0;
        x->lines[x->n_lines++][1] = u->notes[b - 1].t1 > u->notes[a].t0 ? u->notes[b - 1].t1 : u->notes[a].t0;
    }
}

void kar_extra_free(kar_extra *x)
{
    free(x->words);
    free(x->notes);
    free(x->lines);
    memset(x, 0, sizeof(*x));
    x->melody_ch = -1;
}

/* The CD+G for a .lrc; path: the song's, whose name says what the text doesn't. */
static const char *base_of(const char *path);
static int lrc_cdg_of(const char *path, const uint8_t *txt, size_t len, uint8_t **cdg, size_t *cdg_len, kar_extra *x, char *err, int errlen)
{
    char stem[KAR_NAME_MAX];
    stem_of(base_of(path), stem, sizeof(stem));
    ustar_song *u = lrc_parse(txt, len, stem, err, errlen);
    if (!u) return -1;
    *cdg = ustar_make_cdg(u, cdg_len);
    if (*cdg && x) take_words(x, u);
    ustar_free(u);
    if (!*cdg) { set_err(err, errlen, "can't make lyrics from the .lrc"); return -1; }
    return 0;
}

static int ustar_cdg_of(const uint8_t *txt, size_t txt_len, uint8_t **cdg, size_t *cdg_len, kar_extra *x, char *err, int errlen)
{
    char why[80] = "";
    ustar_song *u = ustar_parse(txt, txt_len, why, sizeof(why));
    if (!u) { set_err(err, errlen, why[0] ? why : "can't read the chart"); return -1; }
    *cdg = ustar_make_cdg(u, cdg_len);
    if (*cdg && x) { take_words(x, u); x->notes = kn_from_ustar(u, &x->n_notes); }
    ustar_free(u);
    if (!*cdg) { set_err(err, errlen, "can't make lyrics from the chart"); return -1; }
    return 0;
}

static const char *base_of(const char *path)
{
    const char *a = strrchr(path, '/'), *b = strrchr(path, '\\');
    const char *m = a > b ? a : b;
    return m ? m + 1 : path;
}

/* An UltraStar chart inside the .zip: 1 and the audio and CD+G, 0 if the zip holds no chart, -1 with err. */
static int zip_ustar(mz_zip_archive *z, uint8_t **audio, size_t *audio_len, uint8_t **cdg, size_t *cdg_len,
                     kar_extra *x, char *err, int errlen)
{
    const int n = (int)mz_zip_reader_get_num_files(z);
    for (int i = 0; i < n; i++) {
        char nm[512];
        if (mz_zip_reader_is_file_a_directory(z, (mz_uint)i)) continue;
        mz_zip_reader_get_filename(z, (mz_uint)i, nm, sizeof(nm));
        const char *base = base_of(nm);
        if (base[0] == '.' || strncmp(nm, "__MACOSX/", 9) == 0 || !kar_has_ext(base, ".txt")) continue;
        mz_zip_archive_file_stat fs;
        if (!mz_zip_reader_file_stat(z, (mz_uint)i, &fs) || fs.m_uncomp_size > USTAR_MAX_FILE) continue;
        uint8_t *txt;
        size_t txt_len;
        if (zip_extract(z, i, &txt, &txt_len) != 0) continue;
        ustar_hdr h;
        const int ok = ustar_header(txt, txt_len, &h);
        if (!ok) { free(txt); continue; }
        int ai = -1;
        for (int j = 0; j < n && ai < 0; j++) {
            if (mz_zip_reader_is_file_a_directory(z, (mz_uint)j)) continue;
            char an[512];
            mz_zip_reader_get_filename(z, (mz_uint)j, an, sizeof(an));
            if (kar_strcasecmp(base_of(an), base_of(h.audio)) == 0) ai = j;
        }
        if (ai < 0) {                                          /* named .mp3 but shipped as .ogg, and the like */
            char stem[KAR_NAME_MAX * 2];
            stem_of(base_of(h.audio), stem, sizeof(stem));
            static const char *const ext[] = { ".ogg", ".mp3", ".flac", ".wav" };
            for (int x = 0; x < 4 && ai < 0; x++)
                for (int j = 0; j < n && ai < 0; j++) {
                    char an[512], other[KAR_NAME_MAX * 2];
                    if (mz_zip_reader_is_file_a_directory(z, (mz_uint)j)) continue;
                    mz_zip_reader_get_filename(z, (mz_uint)j, an, sizeof(an));
                    if (!kar_has_ext(an, ext[x])) continue;
                    stem_of(base_of(an), other, sizeof(other));
                    if (kar_strcasecmp(stem, other) == 0) ai = j;
                }
        }
        if (ai < 0) { free(txt); set_err(err, errlen, "the chart's audio isn't in the .zip"); return -1; }
        const int rc = ustar_cdg_of(txt, txt_len, cdg, cdg_len, x, err, errlen);
        free(txt);
        if (rc != 0) return -1;
        if (zip_extract(z, ai, audio, audio_len) != 0) {
            free(*cdg);
            *cdg = NULL;
            set_err(err, errlen, "can't unpack the .zip");
            return -1;
        }
        return 1;
    }
    return 0;
}

/* The CD+G of a MIDI file's lyrics; the file itself is the "audio". */
static int midi_cdg_of(const char *path, const uint8_t *buf, size_t len, uint8_t **cdg, size_t *cdg_len, kar_extra *x, char *err, int errlen)
{
    char why[80] = "";
    mk_song *m = mk_parse(buf, len, why, sizeof(why));
    if (!m) { set_err(err, errlen, why[0] ? why : "can't read the MIDI file"); return -1; }
    if (!m->lyrics) { mk_free(m); set_err(err, errlen, "no lyrics in the MIDI file"); return -1; }
    {   /* the title card says what the song list does */
        const char *f = strrchr(path, '/');
        char stem[KAR_NAME_MAX];
        stem_of(f ? f + 1 : path, stem, sizeof(stem));
        mk_name(m, stem);
        kar_tidy_name(m->lyrics->hdr.artist);
        kar_tidy_name(m->lyrics->hdr.title);
        if (!m->lyrics->hdr.title[0]) snprintf(m->lyrics->hdr.title, sizeof(m->lyrics->hdr.title), "%.95s", stem);
    }
    *cdg = ustar_make_cdg(m->lyrics, cdg_len);
    if (*cdg && x) { take_words(x, m->lyrics); x->notes = kn_from_midi(m, &x->n_notes, &x->melody_ch); }
    mk_free(m);
    if (!*cdg) { set_err(err, errlen, "can't make lyrics from the MIDI file"); return -1; }
    return 0;
}

static int zip_midi(const char *path, mz_zip_archive *z, uint8_t **audio, size_t *audio_len, uint8_t **cdg, size_t *cdg_len,
                    kar_extra *x, char *err, int errlen)
{
    const int n = (int)mz_zip_reader_get_num_files(z);
    for (int i = 0; i < n; i++) {
        char nm[512];
        if (mz_zip_reader_is_file_a_directory(z, (mz_uint)i)) continue;
        mz_zip_reader_get_filename(z, (mz_uint)i, nm, sizeof(nm));
        const char *base = base_of(nm);
        if (base[0] == '.' || strncmp(nm, "__MACOSX/", 9) == 0) continue;
        if (!kar_has_ext(base, ".kar") && !kar_has_ext(base, ".mid") && !kar_has_ext(base, ".midi")) continue;
        mz_zip_archive_file_stat fs;
        if (!mz_zip_reader_file_stat(z, (mz_uint)i, &fs) || fs.m_uncomp_size > MK_MAX_FILE) continue;
        if (zip_extract(z, i, audio, audio_len) != 0) continue;
        if (midi_cdg_of(path, *audio, *audio_len, cdg, cdg_len, x, err, errlen) == 0) return 1;
        free(*audio);
        *audio = NULL;
    }
    return 0;
}

static int song_zip(const kar_entry *e, uint8_t **mp3, size_t *mp3_len,
                    uint8_t **cdg, size_t *cdg_len, kar_extra *x, char *err, int errlen)
{
    uint8_t *zbuf;
    size_t zlen;
    if (kar_read_file(e->path, &zbuf, &zlen, KAR_MAX_FILE) != 0) { set_err(err, errlen, "can't read the .zip"); return -1; }
    mz_zip_archive z;
    memset(&z, 0, sizeof(z));
    if (!mz_zip_reader_init_mem(&z, zbuf, zlen, 0)) { free(zbuf); set_err(err, errlen, "not a valid .zip"); return -1; }
    {
        *mp3 = *cdg = NULL;
        const int us = zip_ustar(&z, mp3, mp3_len, cdg, cdg_len, x, err, errlen);
        if (us != 0) {
            mz_zip_reader_end(&z);
            free(zbuf);
            return us > 0 ? 0 : -1;
        }
    }
    {
        const int mi = zip_midi(e->path, &z, mp3, mp3_len, cdg, cdg_len, x, err, errlen);
        if (mi > 0) {
            mz_zip_reader_end(&z);
            free(zbuf);
            return 0;
        }
    }
    int n = (int)mz_zip_reader_get_num_files(&z);
    int i_mp3 = -1, i_cdg = -1;
    char stem_mp3[512] = "", stem_cdg[512];
    int best = N_AUDIO_EXT, match = 0;
    for (int i = 0; i < n; i++) {
        char nm[512];
        if (mz_zip_reader_is_file_a_directory(&z, (mz_uint)i)) continue;
        mz_zip_reader_get_filename(&z, (mz_uint)i, nm, sizeof(nm));
        const char *base = strrchr(nm, '/');
        base = base ? base + 1 : nm;
        if (base[0] == '.') continue;                         /* __MACOSX/._song.mp3 and friends */
        if (strncmp(nm, "__MACOSX/", 9) == 0) continue;
        const int x = audio_ext(base);
        if (x >= 0 && x < best) { best = x; i_mp3 = i; stem_of(base, stem_mp3, sizeof(stem_mp3)); }     /* an .mp3 before the others */
    }
    int lrc = 0;
    for (int pass = 0; pass < 2 && i_cdg < 0; pass++)         /* a .cdg before a .lrc */
    for (int i = 0; i < n; i++) {
        char nm[512];
        if (mz_zip_reader_is_file_a_directory(&z, (mz_uint)i)) continue;
        mz_zip_reader_get_filename(&z, (mz_uint)i, nm, sizeof(nm));
        const char *base = strrchr(nm, '/');
        base = base ? base + 1 : nm;
        if (base[0] == '.' || strncmp(nm, "__MACOSX/", 9) == 0 || !kar_has_ext(base, pass ? ".lrc" : ".cdg")) continue;
        stem_of(base, stem_cdg, sizeof(stem_cdg));
        const int same = kar_strcasecmp(stem_cdg, stem_mp3) == 0;
        if (i_cdg < 0 || (same && !match)) { i_cdg = i; match = same; lrc = pass; }   /* prefer the matching name */
    }
    int rc = 0;
    *mp3 = *cdg = NULL;
    if (i_mp3 < 0) { set_err(err, errlen, "no audio in the .zip"); rc = -1; }
    else if (i_cdg < 0) { set_err(err, errlen, "no .cdg or .lrc in the .zip"); rc = -1; }
    else if (zip_extract(&z, i_mp3, mp3, mp3_len) != 0 || zip_extract(&z, i_cdg, cdg, cdg_len) != 0) {
        set_err(err, errlen, "can't unpack the .zip");
        free(*mp3);
        *mp3 = NULL;
        rc = -1;
    } else if (lrc) {
        uint8_t *txt = *cdg;
        *cdg = NULL;
        rc = lrc_cdg_of(e->path, txt, *cdg_len, cdg, cdg_len, x, err, errlen);
        free(txt);
        if (rc != 0) { free(*mp3); *mp3 = NULL; }
    }
    mz_zip_reader_end(&z);
    free(zbuf);
    return rc;
}

/* the lyrics as text, for the phones: [[t0,t1,[[t0,t1,"syl"],..]],..] (a line whose words' times are guesses is one piece) */
static char *words_json(const ustar_song *u)
{
    size_t cap = 64, n = 0;
    for (int i = 0; i < u->n_notes; i++) cap += 48 + 6 * strlen(ustar_text(u, &u->notes[i]));
    cap += (size_t)u->n_lines * 48;
    char *o = malloc(cap);
    if (!o) return NULL;
    o[n++] = '[';
    for (int l = 0, some = 0; l < u->n_lines; l++) {
        const int a = (int)u->line_first[l], b = (int)u->line_first[l + 1];
        if (b <= a) continue;
        n += (size_t)snprintf(o + n, cap - n, "%s[%u,%u,[", some++ ? "," : "", (unsigned)u->notes[a].t0, (unsigned)u->notes[b - 1].t1);
        if (u->whole) n += (size_t)snprintf(o + n, cap - n, "[%u,%u,\"", (unsigned)u->notes[a].t0, (unsigned)u->notes[b - 1].t1);
        for (int i = a; i < b; i++) {
            if (!u->whole) n += (size_t)snprintf(o + n, cap - n, "%s[%u,%u,\"", i > a ? "," : "", (unsigned)u->notes[i].t0, (unsigned)u->notes[i].t1);
            const int w = kar_json_escape(o + n, (int)(cap - n), ustar_text(u, &u->notes[i]));
            if (w > 0) n += (size_t)w;
            if (!u->whole || i == b - 1) n += (size_t)snprintf(o + n, cap - n, "\"]");
        }
        n += (size_t)snprintf(o + n, cap - n, "]]");
    }
    n += (size_t)snprintf(o + n, cap - n, "]");
    return o;
}

static int song_files(const kar_entry *e, uint8_t **mp3, size_t *mp3_len, uint8_t **cdg, size_t *cdg_len,
                      kar_extra *x, char *err, int errlen)
{    *mp3 = *cdg = NULL;
    *mp3_len = *cdg_len = 0;
    if (e->kind == KAR_KIND_ZIP) return song_zip(e, mp3, mp3_len, cdg, cdg_len, x, err, errlen);
    if (e->kind == KAR_KIND_MIDI) {
        if (kar_read_file(e->path, mp3, mp3_len, MK_MAX_FILE) != 0) { set_err(err, errlen, "can't read the MIDI file"); return -1; }
        if (midi_cdg_of(e->path, *mp3, *mp3_len, cdg, cdg_len, x, err, errlen) != 0) { free(*mp3); *mp3 = NULL; return -1; }
        return 0;
    }
    if (e->kind == KAR_KIND_USTAR) {
        uint8_t *txt;
        size_t txt_len;
        if (kar_read_file(e->path, &txt, &txt_len, USTAR_MAX_FILE) != 0) { set_err(err, errlen, "can't read the chart"); return -1; }
        const int rc = ustar_cdg_of(txt, txt_len, cdg, cdg_len, x, err, errlen);
        free(txt);
        if (rc != 0) return -1;
        if (kar_read_file(e->cdg_path, mp3, mp3_len, KAR_MAX_FILE) != 0) {
            free(*cdg);
            *cdg = NULL;
            set_err(err, errlen, "can't read the audio");
            return -1;
        }
        return 0;
    }
    if (kar_read_file(e->path, mp3, mp3_len, KAR_MAX_FILE) != 0) { set_err(err, errlen, "can't read the audio file"); return -1; }
    if (kar_has_ext(e->cdg_path, ".lrc")) {
        uint8_t *txt;
        size_t n;
        int rc = kar_read_file(e->cdg_path, &txt, &n, LRC_MAX_FILE);
        if (rc != 0) set_err(err, errlen, "can't read the .lrc");
        else { rc = lrc_cdg_of(e->path, txt, n, cdg, cdg_len, x, err, errlen); free(txt); }
        if (rc != 0) { free(*mp3); *mp3 = NULL; }
        return rc;
    }
    if (kar_read_file(e->cdg_path, cdg, cdg_len, KAR_MAX_FILE) != 0) {
        free(*mp3);
        *mp3 = NULL;
        set_err(err, errlen, "can't read the .cdg");
        return -1;
    }
    return 0;
}

int kar_song_files_words(const kar_entry *e, uint8_t **mp3, size_t *mp3_len, uint8_t **cdg, size_t *cdg_len,
                         kar_extra *x, char *err, int errlen)
{
    if (x) { memset(x, 0, sizeof(*x)); x->melody_ch = -1; }
    const int rc = song_files(e, mp3, mp3_len, cdg, cdg_len, x, err, errlen);
    if (rc != 0 && x) kar_extra_free(x);
    return rc;
}

int kar_song_files(const kar_entry *e, uint8_t **mp3, size_t *mp3_len,
                   uint8_t **cdg, size_t *cdg_len, char *err, int errlen)
{
    return kar_song_files_words(e, mp3, mp3_len, cdg, cdg_len, NULL, err, errlen);
}
