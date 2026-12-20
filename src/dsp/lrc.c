/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "lrc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LINES  4000
#define LETTER_MS  95u              /* a guess at a line's length: so much a letter ... */
#define LINE_MIN   1200u            /* ... but at least this */
#define WRAP       44               /* letters: a longer line becomes two or more (the Move's and a disc's screen hold no more) */

typedef struct { uint32_t t; int order; const char *text; } stamp;       /* text: into the UTF-8 copy, not yet cut at words */

static int dig(char c) { return c >= '0' && c <= '9'; }

/* "mm:ss", "mm:ss.x", ".xx", ".xxx" or "mm:ss:xx" between two brackets; the length with them, 0 if it isn't a time */
static int time_tag(const char *s, char open, char close, uint32_t *ms)
{
    if (s[0] != open) return 0;
    const char *p = s + 1;
    uint32_t m = 0, sec = 0, f = 0, unit = 100;
    if (!dig(*p)) return 0;
    for (int i = 0; dig(*p); p++) if (++i > 4) return 0; else m = m * 10 + (uint32_t)(*p - '0');
    if (*p++ != ':' || !dig(*p)) return 0;
    for (int i = 0; dig(*p); p++) if (++i > 2) return 0; else sec = sec * 10 + (uint32_t)(*p - '0');
    if (*p == '.' || *p == ':' || *p == ',') for (p++; dig(*p); p++, unit /= 10) f += (uint32_t)(*p - '0') * unit;
    if (*p != close) return 0;
    *ms = m * 60000u + sec * 1000u + f;
    return (int)(p + 1 - s);
}

/* anything there but blanks, word times, notes and dashes? */
static int has_words(const char *s)
{
    uint32_t t;
    while (*s) {
        const int k = time_tag(s, '<', '>', &t);
        if (k) { s += k; continue; }
        if (!strncmp(s, "\xE2\x99", 2) && s[2]) { s += 3; continue; }                 /* the note signs */
        if (!strchr(" \t.-_*~#", *s)) return 1;
        s++;
    }
    return 0;
}

static int by_time(const void *a, const void *b)
{
    const stamp *x = a, *y = b;
    return x->t < y->t ? -1 : x->t > y->t ? 1 : x->order - y->order;
}

/* "[key:value]" into out, trimmed */
static int id_tag(const char *s, const char *key, char *out, size_t cap)
{
    const size_t n = strlen(key);
    if (s[0] != '[') return 0;
    for (size_t i = 0; i < n; i++) if ((s[1 + i] | 32) != key[i]) return 0;
    if (s[1 + n] != ':') return 0;
    const char *v = s + n + 2, *e = strrchr(v, ']');
    if (!e) return 0;
    while (*v == ' ') v++;
    while (e > v && e[-1] == ' ') e--;
    snprintf(out, cap, "%.*s", (int)(e - v), v);
    return 1;
}

/* every timed line of the text (t is cut into lines): malloc'd and in order */
static stamp *stamps(char *t, int *n, ustar_hdr *h, long *shift)
{
    stamp *a = malloc(MAX_LINES * sizeof(*a));
    char off[16] = "";
    *n = 0;
    if (!a) return NULL;
    for (char *p = t; *p;) {
        char *nl = p + strcspn(p, "\r\n"), *next = *nl ? nl + 1 : nl;
        *nl = '\0';
        while (*p == ' ' || *p == '\t') p++;
        uint32_t ms;
        int k, m = *n;
        while ((k = time_tag(p, '[', ']', &ms)) > 0) {
            if (*n < MAX_LINES) { a[*n].t = ms; a[*n].order = *n; (*n)++; }
            for (p += k; *p == ' ' || *p == '\t'; p++) {}
        }
        for (; m < *n; m++) a[m].text = p;
        if (h && !id_tag(p, "ar", h->artist, sizeof(h->artist)) && !id_tag(p, "ti", h->title, sizeof(h->title))) id_tag(p, "offset", off, sizeof(off));
        p = next;
    }
    const long o = strtol(off, NULL, 10);
    if (shift) *shift = o;
    for (int i = 0; i < *n; i++) a[i].t = (long)a[i].t > o ? (uint32_t)((long)a[i].t - o) : 0u;
    qsort(a, (size_t)*n, sizeof(*a), by_time);
    return a;
}

int lrc_is(const uint8_t *buf, size_t len)
{
    if (!len || len > LRC_MAX_FILE) return 0;
    char *t = ustar_utf8(buf, len);
    int n = 0, ok = 0;
    stamp *a = t ? stamps(t, &n, NULL, NULL) : NULL;
    for (int i = 0; i < n && !ok; i++) ok = has_words(a[i].text);
    free(a);
    free(t);
    return ok;
}

/* the letters of a line without its word times */
static uint32_t sung_letters(const char *s)
{
    uint32_t k = 0, t;
    while (*s) {
        const int g = time_tag(s, '<', '>', &t);
        if (g) { s += g; continue; }
        k += ((uint8_t)*s++ & 0xC0) != 0x80;
    }
    return k;
}

static int letters(const char *s, size_t n) { int k = 0; for (size_t i = 0; i < n && s[i]; i++) k += ((uint8_t)s[i] & 0xC0) != 0x80; return k; }

/* one word (with the blank after it) */
static void put(ustar_song *u, size_t *pool, const char *s, size_t n, uint32_t t0, uint32_t t1)
{
    if (u->n_notes >= USTAR_MAX_NOTES) return;
    ustar_note *o = &u->notes[u->n_notes++];
    *o = (ustar_note){ .t0 = t0, .t1 = t1 > t0 ? t1 : t0 + 1u, .kind = USN_FREE, .line = (uint16_t)(u->n_lines - 1), .text = (uint32_t)*pool };
    memcpy(u->pool + *pool, s, n);
    u->pool[*pool + n] = '\0';
    *pool += n + 1;
}
static void new_line(ustar_song *u) { u->line_first[u->n_lines++] = (uint32_t)u->n_notes; }

/* the next word of s with the blanks after it: its length in bytes */
static size_t word(const char *s)
{
    size_t n = strcspn(s, " \t");
    return n + strspn(s + n, " \t");
}

/* a line whose words have no times: sung from t0 to t1 evenly, cut where it is too long for a screen */
static void plain_line(ustar_song *u, size_t *pool, const char *s, uint32_t t0, uint32_t t1)
{
    const int all = letters(s, strlen(s)), parts = (all + WRAP - 1) / WRAP, each = all / (parts > 0 ? parts : 1);
    int at = 0, in = 0;
    new_line(u);
    while (*s) {
        const size_t n = word(s);
        const int k = letters(s, n);
        if (in && parts > 1 && in + k / 2 > each) { new_line(u); in = 0; }
        put(u, pool, s, n, t0 + (uint32_t)((uint64_t)(t1 - t0) * (uint32_t)at / (uint32_t)all), t0 + (uint32_t)((uint64_t)(t1 - t0) * (uint32_t)(at + k) / (uint32_t)all));
        at += k;
        in += k;
        s += n;
    }
}

/* a line with <mm:ss.xx> before its words */
static void timed_line(ustar_song *u, size_t *pool, const char *s, uint32_t t0, uint32_t t1, long off)
{
    uint32_t from = t0, next;
    int in = 0, k;
    new_line(u);
    while (*s) {
        if ((k = time_tag(s, '<', '>', &next)) > 0) { next = (long)next > off ? (uint32_t)((long)next - off) : 0u; if (next > from) from = next; s += k; continue; }
        const char *e = s;
        while (*e && !time_tag(e, '<', '>', &next)) e++;
        uint32_t to = t1;
        if (*e) to = (long)next > off ? (uint32_t)((long)next - off) : 0u;
        while (in == 0 && *s == ' ') s++;
        if (e > s) {
            const int c = letters(s, (size_t)(e - s));
            if (in && in + c > WRAP) { new_line(u); in = 0; }
            if (!*e && to < from + 250u) to = from + 250u;
            put(u, pool, s, (size_t)(e - s), from, to);
            in += c;
        }
        s = e;
    }
    if (u->line_first[u->n_lines - 1] == (uint32_t)u->n_notes) u->n_lines--;
}

ustar_song *lrc_parse(const uint8_t *buf, size_t len, const char *stem, char *err, int errlen)
{
    if (err && errlen > 0) snprintf(err, (size_t)errlen, "%s", "no timed lines in the .lrc");
    if (!len || len > LRC_MAX_FILE) return NULL;
    char *t = ustar_utf8(buf, len);
    ustar_song *u = calloc(1, sizeof(*u));
    int n = 0;
    long off = 0;
    stamp *a = t && u ? stamps(t, &n, &u->hdr, &off) : NULL;
    size_t need = 1, words = 1, pool = 0;
    for (int i = 0; i < n; i++) {
        char *e = (char *)a[i].text + strlen(a[i].text);
        while (e > a[i].text && (e[-1] == ' ' || e[-1] == '\t')) *--e = '\0';
        const size_t l = strlen(a[i].text);                  /* a word a letter at the very most, each with its NUL */
        need += 2 * l + 2;
        words += l / 2 + 2;
    }
    if (words > USTAR_MAX_NOTES) words = USTAR_MAX_NOTES;
    if (a) {
        u->notes = malloc(words * sizeof(*u->notes));
        u->line_first = malloc((words + 2) * sizeof(*u->line_first));
        u->pool = malloc(need);
    }
    if (!a || !u->notes || !u->line_first || !u->pool) { free(a); free(t); ustar_free(u); return NULL; }
    u->whole = 1;
    for (int i = 0; i < n; i++) {
        if (!has_words(a[i].text) || (i && a[i].t == a[i - 1].t && has_words(a[i - 1].text))) continue;     /* a translation under its line: the first will do */
        int j = i + 1;
        while (j < n && a[j].t == a[i].t) j++;
        const uint32_t t0 = a[i].t, room = j < n ? a[j].t - t0 : 0xffffffffu;
        uint32_t guess = LETTER_MS * sung_letters(a[i].text);
        if (guess < LINE_MIN) guess = LINE_MIN;
        /* to just before the next time, unless that is far off: then a pause comes after the line */
        uint32_t dur = room / 100u * 92u < guess * 2u ? room / 100u * 92u : guess * 13u / 10u;
        if (dur < 50u) dur = room < 50u ? room : 50u;
        if (words - (size_t)u->n_notes < strlen(a[i].text) / 2 + 2) break;
        if (strchr(a[i].text, '<') && strstr(a[i].text, ">")) {
            uint32_t w;
            const char *c = strchr(a[i].text, '<');
            while (c && !time_tag(c, '<', '>', &w)) c = strchr(c + 1, '<');
            if (c) { u->whole = 0; timed_line(u, &pool, a[i].text, t0, t0 + dur, off); continue; }
        }
        plain_line(u, &pool, a[i].text, t0, t0 + dur);
    }
    free(a);
    free(t);
    if (!u->n_notes) { ustar_free(u); return NULL; }
    u->line_first[u->n_lines] = (uint32_t)u->n_notes;
    if (!u->hdr.title[0]) {
        const char *d = strstr(stem, " - ");
        if (d && !u->hdr.artist[0]) { snprintf(u->hdr.artist, sizeof(u->hdr.artist), "%.*s", (int)(d - stem), stem); stem = d + 3; }
        snprintf(u->hdr.title, sizeof(u->hdr.title), "%s", stem);
    }
    if (err && errlen > 0) err[0] = '\0';
    return u;
}
