/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "ustar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_err(char *err, int errlen, const char *msg)
{
    if (err && errlen > 0) snprintf(err, (size_t)errlen, "%s", msg);
}

static int ieq(const char *a, const char *b)
{
    for (;; a++, b++) {
        int ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return 0;
        if (!ca) return 1;
    }
}

/* ---- text: UTF-8 whatever the file was written in */
static int valid_utf8(const uint8_t *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        const uint8_t c = s[i];
        const int extra = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        if (extra < 0 || i + (size_t)extra >= n + (size_t)(extra == 0)) return 0;
        for (int k = 1; k <= extra; k++) if ((s[i + (size_t)k] >> 6) != 2) return 0;
        i += (size_t)extra + 1;
    }
    return 1;
}

/* the 0x80-0x9F block of Windows-1252, which Latin-1 leaves as controls */
static const uint16_t CP1252[32] = {
    0x20AC, '?', 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, '?', 0x017D, '?',
    '?', 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, '?', 0x017E, 0x0178 };

static size_t put_utf8(uint8_t *o, uint32_t cp)
{
    if (cp < 0x80) { o[0] = (uint8_t)cp; return 1; }
    if (cp < 0x800) { o[0] = (uint8_t)(0xC0 | (cp >> 6)); o[1] = (uint8_t)(0x80 | (cp & 63)); return 2; }
    o[0] = (uint8_t)(0xE0 | (cp >> 12)); o[1] = (uint8_t)(0x80 | ((cp >> 6) & 63)); o[2] = (uint8_t)(0x80 | (cp & 63));
    return 3;
}

/* a malloc'd UTF-8 copy with a NUL (the BOM dropped; non-UTF-8 files read as Windows-1252) */
static char *to_utf8(const uint8_t *buf, size_t len)
{
    if (len >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF) { buf += 3; len -= 3; }
    char *o = malloc(len * 3 + 1);
    if (!o) return NULL;
    size_t n = 0;
    if (valid_utf8(buf, len)) { memcpy(o, buf, len); n = len; }
    else for (size_t i = 0; i < len; i++) {
        uint32_t cp = buf[i];
        if (cp >= 0x80 && cp < 0xA0) cp = CP1252[cp - 0x80];
        n += put_utf8((uint8_t *)o + n, cp);
    }
    o[n] = '\0';
    return o;
}

/* ---- header lines */
static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = '\0';
    return s;
}

static double to_double(const char *s)
{
    char tmp[48];
    snprintf(tmp, sizeof(tmp), "%s", s);
    for (char *p = tmp; *p; p++) if (*p == ',') *p = '.';
    return atof(tmp);
}

typedef struct { double bpm; long gap; int relative, have_bpm; } hdr_extra;

/* "#KEY:value" into h and x (line is modified) */
static void header_line(char *line, ustar_hdr *h, hdr_extra *x, int *have_audio)
{
    char *colon = strchr(line, ':');
    if (!colon) return;
    *colon = '\0';
    const char *key = trim(line + 1);
    const char *val = trim(colon + 1);
    if (ieq(key, "TITLE")) snprintf(h->title, sizeof(h->title), "%s", val);
    else if (ieq(key, "ARTIST")) snprintf(h->artist, sizeof(h->artist), "%s", val);
    else if (ieq(key, "AUDIO")) { snprintf(h->audio, sizeof(h->audio), "%s", val); *have_audio = 1; }
    else if (ieq(key, "MP3")) { if (!*have_audio) snprintf(h->audio, sizeof(h->audio), "%s", val); }
    else if (ieq(key, "INSTRUMENTAL")) snprintf(h->instrumental, sizeof(h->instrumental), "%s", val);
    else if (ieq(key, "BPM")) { x->bpm = to_double(val); x->have_bpm = x->bpm > 0.0; }
    else if (ieq(key, "GAP")) x->gap = (long)(to_double(val) + 0.5);
    else if (ieq(key, "RELATIVE")) x->relative = ieq(val, "yes") || ieq(val, "true") || !strcmp(val, "1");
}

static int is_note_char(char c) { return c == ':' || c == '*' || c == 'F' || c == 'R' || c == 'G'; }

int ustar_header(const uint8_t *buf, size_t len, ustar_hdr *h)
{
    memset(h, 0, sizeof(*h));
    if (len > 4096) len = 4096;
    char *t = to_utf8(buf, len);
    if (!t) return 0;
    hdr_extra x = { 0.0, 0, 0, 0 };
    int have_audio = 0;
    for (char *p = t; *p;) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        if (*p == '#') header_line(p, h, &x, &have_audio);
        else if (is_note_char(*p)) break;
        if (!nl) break;
        p = nl + 1;
    }
    free(t);
    return x.have_bpm && h->audio[0];
}

/* ---- notes */
typedef struct { ustar_note *n; int count, cap; } note_vec;

static int parse_note(const char *s, long *beat, long *len, long *pitch, const char **text)
{
    char *e;
    const char *p = s + 1;
    while (*p == ' ' || *p == '\t') p++;
    *beat = strtol(p, &e, 10);
    if (e == p) return 0;
    p = e;
    while (*p == ' ' || *p == '\t') p++;
    *len = strtol(p, &e, 10);
    if (e == p) return 0;
    p = e;
    while (*p == ' ' || *p == '\t') p++;
    *pitch = strtol(p, &e, 10);
    if (e == p) return 0;
    p = e;
    if (*p == ' ' || *p == '\t') p++;                 /* one separator, then the syllable as written */
    *text = p;
    return 1;
}

ustar_song *ustar_parse(const uint8_t *buf, size_t len, char *err, int errlen)
{
    if (len == 0 || len > USTAR_MAX_FILE) { set_err(err, errlen, "not an UltraStar file"); return NULL; }
    char *txt = to_utf8(buf, len);
    ustar_song *u = calloc(1, sizeof(*u));
    if (!txt || !u) { free(txt); free(u); set_err(err, errlen, "out of memory"); return NULL; }
    hdr_extra x = { 0.0, 0, 0, 0 };
    int have_audio = 0;
    size_t cap = 1024, pool_n = 0, pool_cap = 8192;
    u->notes = malloc(cap * sizeof(ustar_note));
    u->line_first = malloc(256 * sizeof(uint32_t));
    u->pool = malloc(pool_cap);
    int line_cap = 256, in_line = 0, player = 1;
    if (!u->notes || !u->line_first || !u->pool) goto oom;

    for (char *p = txt; *p;) {
        char *nl = strchr(p, '\n');
        if (nl) { *nl = '\0'; if (nl > p && nl[-1] == '\r') nl[-1] = '\0'; }
        const char c = *p;
        if (c == '#') header_line(p, &u->hdr, &x, &have_audio);
        else if (c == 'E') break;
        else if (c == 'P' && (p[1] == '1' || p[1] == '2' || ((p[1] == ' ' || p[1] == '\t') && (p[2] == '1' || p[2] == '2')))) {
            player = (p[1] == ' ' || p[1] == '\t') ? p[2] - '0' : p[1] - '0';
            if (player == 2) u->duet = 1;
            in_line = 0;
        } else if (c == '-' && player == 1) in_line = 0;
        else if (is_note_char(c) && player == 1 && x.have_bpm) {
            long beat, nlen, pitch;
            const char *text;
            if (parse_note(p, &beat, &nlen, &pitch, &text) && u->n_notes < USTAR_MAX_NOTES) {
                if (u->n_notes == (int)cap) {
                    cap *= 2;
                    ustar_note *nn = realloc(u->notes, cap * sizeof(ustar_note));
                    if (!nn) goto oom;
                    u->notes = nn;
                }
                const size_t tl = strlen(text) + 1;
                while (pool_n + tl > pool_cap) {
                    pool_cap *= 2;
                    char *np = realloc(u->pool, pool_cap);
                    if (!np) goto oom;
                    u->pool = np;
                }
                if (!in_line) {
                    if (u->n_lines + 2 > line_cap) {
                        line_cap *= 2;
                        uint32_t *nf = realloc(u->line_first, (size_t)line_cap * sizeof(uint32_t));
                        if (!nf) goto oom;
                        u->line_first = nf;
                    }
                    u->line_first[u->n_lines++] = (uint32_t)u->n_notes;
                    in_line = 1;
                }
                ustar_note *n = &u->notes[u->n_notes++];
                const double ms = 15000.0 / x.bpm;
                const double t0 = (double)beat * ms, t1 = (double)(beat + nlen) * ms;
                n->t0 = (uint32_t)((t0 < 0 ? 0 : t0) + (double)x.gap + 0.5);
                n->t1 = (uint32_t)((t1 < 0 ? 0 : t1) + (double)x.gap + 0.5);
                n->pitch = (int16_t)(pitch < -200 ? -200 : pitch > 200 ? 200 : pitch);
                n->kind = c == '*' ? USN_GOLDEN : c == 'F' ? USN_FREE : (c == 'R' || c == 'G') ? USN_RAP : USN_NORMAL;
                n->line = (uint16_t)(u->n_lines - 1);
                n->text = (uint32_t)pool_n;
                memcpy(u->pool + pool_n, text, tl);
                pool_n += tl;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(txt);
    txt = NULL;
    if (!x.have_bpm) { set_err(err, errlen, "no #BPM in the song"); goto bad; }
    if (x.relative) { set_err(err, errlen, "RELATIVE songs aren't supported"); goto bad; }
    if (!have_audio && !u->hdr.audio[0]) { set_err(err, errlen, "no #MP3 in the song"); goto bad; }
    if (u->n_notes == 0) { set_err(err, errlen, "the song has no notes"); goto bad; }
    u->bpm = x.bpm;
    u->gap_ms = (uint32_t)(x.gap < 0 ? 0 : x.gap);
    u->line_first[u->n_lines] = (uint32_t)u->n_notes;
    return u;
oom:
    set_err(err, errlen, "out of memory");
bad:
    free(txt);
    ustar_free(u);
    return NULL;
}

char *ustar_utf8(const uint8_t *buf, size_t len) { return to_utf8(buf, len); }

void ustar_free(ustar_song *u)
{
    if (!u) return;
    free(u->notes);
    free(u->line_first);
    free(u->pool);
    free(u);
}

int ustar_note_at(const ustar_song *u, uint32_t t)
{
    int lo = 0, hi = u->n_notes - 1, at = -1;
    while (lo <= hi) {                                /* the last note that has started */
        const int mid = (lo + hi) / 2;
        if (u->notes[mid].t0 <= t) { at = mid; lo = mid + 1; } else hi = mid - 1;
    }
    for (int i = at; i >= 0 && i > at - 3; i--)        /* a short note inside a longer one: look a little back */
        if (t < u->notes[i].t1) return i;
    return -1;
}
