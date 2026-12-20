/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "midikar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_err(char *err, int errlen, const char *msg)
{
    if (err && errlen > 0) snprintf(err, (size_t)errlen, "%s", msg);
}

/* ---------------------------------------------------------------- what the tracks hold */
typedef struct { uint32_t tick; uint32_t seq; uint8_t kind, ch, a, b; } rev;      /* a channel event */
typedef struct { uint32_t tick; uint32_t usec; } tempo;
typedef struct { uint32_t tick; int track; int type; uint32_t off, len; } txt;      /* a Lyric (5) or Text (1) event */

typedef struct {
    rev   *r;   size_t nr, cr;
    tempo *t;   size_t nt, ct;
    txt   *x;   size_t nx, cx;
    char  *pool; size_t np, cp;                 /* text bytes */
    char   names[64][64];                       /* track names (first 64 tracks) */
    char   sounds[64];                          /* ... and whether they play notes */
    uint32_t seq;
} acc;

static void *grow(void *p, size_t *cap, size_t need, size_t sz)
{
    if (need <= *cap) return p;
    size_t nc = *cap ? *cap * 2 : 1024;
    while (nc < need) nc *= 2;
    void *q = realloc(p, nc * sz);
    if (!q) return NULL;
    *cap = nc;
    return q;
}

static int add_r(acc *a, uint32_t tick, int kind, int ch, int x, int y)
{
    if (a->nr >= MK_MAX_EVENTS) return 1;                    /* enough: the rest is dropped */
    rev *p = grow(a->r, &a->cr, a->nr + 1, sizeof(rev));
    if (!p) return 0;
    a->r = p;
    a->r[a->nr++] = (rev){ tick, a->seq++, (uint8_t)kind, (uint8_t)ch, (uint8_t)x, (uint8_t)y };
    return 1;
}

static int add_x(acc *a, uint32_t tick, int track, int type, const uint8_t *d, uint32_t len)
{
    txt *p = grow(a->x, &a->cx, a->nx + 1, sizeof(txt));
    if (!p) return 0;
    a->x = p;
    char *q = grow(a->pool, &a->cp, a->np + len + 1, 1);
    if (!q) return 0;
    a->pool = q;
    memcpy(a->pool + a->np, d, len);
    a->x[a->nx++] = (txt){ tick, track, type, (uint32_t)a->np, len };
    a->np += len;
    return 1;
}

static int varlen(const uint8_t *b, size_t n, size_t *i, uint32_t *v)
{
    uint32_t x = 0;
    for (int k = 0; k < 4; k++) {
        if (*i >= n) return 0;
        const uint8_t c = b[(*i)++];
        x = (x << 7) | (c & 0x7F);
        if (!(c & 0x80)) { *v = x; return 1; }
    }
    return 0;
}

/* one MTrk's events (b, n: just its data) */
static int read_track(acc *a, const uint8_t *b, size_t n, int track)
{
    size_t i = 0;
    uint32_t tick = 0;
    int status = 0;
    while (i < n) {
        uint32_t dt;
        if (!varlen(b, n, &i, &dt)) return 1;                 /* truncated: keep what we have */
        tick += dt;
        if (i >= n) return 1;
        int st = b[i];
        if (st & 0x80) { i++; if (st < 0xF0) status = st; }
        else if (status) st = status;
        else return 1;
        if (st == 0xFF) {                                     /* meta */
            if (i >= n) return 1;
            const int type = b[i++];
            uint32_t len;
            if (!varlen(b, n, &i, &len) || i + len > n) return 1;
            if (type == 0x51 && len == 3) {
                tempo *p = grow(a->t, &a->ct, a->nt + 1, sizeof(tempo));
                if (!p) return 0;
                a->t = p;
                a->t[a->nt++] = (tempo){ tick, ((uint32_t)b[i] << 16) | ((uint32_t)b[i + 1] << 8) | b[i + 2] };
            } else if (type == 0x05 || type == 0x01) {
                if (!add_x(a, tick, track, type, b + i, len)) return 0;
            } else if (type == 0x03 && track < 64 && !a->names[track][0]) {
                const uint32_t m = len < 63 ? len : 63;
                memcpy(a->names[track], b + i, m);
                a->names[track][m] = '\0';
            }
            i += len;
            if (type == 0x2F) return 1;
        } else if (st == 0xF0 || st == 0xF7) {                /* sysex: skipped */
            uint32_t len;
            if (!varlen(b, n, &i, &len) || i + len > n) return 1;
            i += len;
        } else {
            const int ch = st & 15, hi = st & 0xF0;
            const int need = (hi == 0xC0 || hi == 0xD0) ? 1 : 2;
            if (i + (size_t)need > n) return 1;
            const int d1 = b[i] & 0x7F, d2 = need == 2 ? b[i + 1] & 0x7F : 0;
            i += (size_t)need;
            int ok = 1;
            if (hi == 0x90) { if (d2 && track < 64) a->sounds[track] = 1; ok = add_r(a, tick, d2 ? MK_NOTE_ON : MK_NOTE_OFF, ch, d1, d2); }
            else if (hi == 0x80) ok = add_r(a, tick, MK_NOTE_OFF, ch, d1, d2);
            else if (hi == 0xC0) ok = add_r(a, tick, MK_PROGRAM, ch, d1, 0);
            else if (hi == 0xB0) ok = add_r(a, tick, MK_CONTROL, ch, d1, d2);
            else if (hi == 0xE0) ok = add_r(a, tick, MK_BEND, ch, d1, d2);
            if (!ok) return 0;
            status = st;
        }
    }
    return 1;
}

/* ---------------------------------------------------------------- time */
static int cmp_tempo(const void *x, const void *y)
{
    const tempo *a = x, *b = y;
    return a->tick < b->tick ? -1 : a->tick > b->tick;
}

typedef struct { uint32_t tick; double ms; double us_per_tick; } seg;

/* the tempo map as segments; tempos at one tick: the last wins */
static size_t make_segs(acc *a, int tpq, seg *s)
{
    if (a->nt > 1) qsort(a->t, a->nt, sizeof(tempo), cmp_tempo);
    size_t n = 0;
    uint32_t cur = 500000;                                     /* 120 BPM until told */
    s[n++] = (seg){ 0, 0.0, (double)cur / tpq };
    for (size_t i = 0; i < a->nt; i++) {
        const seg *l = &s[n - 1];
        const double ms = l->ms + (double)(a->t[i].tick - l->tick) * l->us_per_tick / 1000.0;
        if (a->t[i].tick == l->tick) { s[n - 1].us_per_tick = (double)a->t[i].usec / tpq; continue; }
        s[n++] = (seg){ a->t[i].tick, ms, (double)a->t[i].usec / tpq };
    }
    return n;
}

static uint32_t ms_at(const seg *s, size_t n, uint32_t tick)
{
    size_t lo = 0, hi = n - 1;
    while (lo < hi) {
        const size_t mid = (lo + hi + 1) / 2;
        if (s[mid].tick <= tick) lo = mid; else hi = mid - 1;
    }
    return (uint32_t)(s[lo].ms + (double)(tick - s[lo].tick) * s[lo].us_per_tick / 1000.0 + 0.5);
}

static int order(const rev *e)
{
    return e->kind == MK_NOTE_OFF ? 1 : e->kind == MK_NOTE_ON ? 2 : 0;
}

static int cmp_rev(const void *x, const void *y)
{
    const rev *a = x, *b = y;
    if (a->tick != b->tick) return a->tick < b->tick ? -1 : 1;
    const int oa = order(a), ob = order(b);
    if (oa != ob) return oa < ob ? -1 : 1;
    return a->seq < b->seq ? -1 : a->seq > b->seq;
}

/* ---------------------------------------------------------------- lyrics */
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

typedef struct { uint32_t tick; uint32_t off; int brk; } syl;     /* a syllable; brk: a new line starts before it */

static int low(char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* what karaoke templates come with, left as it was */
static int placeholder(const char *s)
{
    static const char *const w[] = { "song title", "title", "song name", "artist", "artist name", "copyright" };
    while (*s == ' ') s++;
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') n--;
    for (size_t i = 0; i < sizeof(w) / sizeof(w[0]); i++) {
        size_t k = 0;
        while (k < n && w[i][k] && low(s[k]) == w[i][k]) k++;
        if (k == n && !w[i][k]) return 1;
    }
    return 0;
}

/* who made the file, not who sings */
static int credit(const char *s)
{
    static const char *const w[] = { "kar by", "kar file", "karaoke", "midi", "sequence", "arrange", "copyright", "(c)", "words ", "words &", "music by",
                                     "lyrics", "written by", "generated", "made ", "by ", "www.", "http" };
    for (size_t i = 0; i < sizeof(w) / sizeof(w[0]); i++) {
        size_t k = 0;
        while (w[i][k] && low(s[k]) == w[i][k]) k++;
        if (!w[i][k]) return 1;
    }
    return 0;
}

/* how many letters and digits of name there are, if stem starts with them all; else 0 */
static int starts(const char *stem, const char *name)
{
    int n = 0;
    for (;; name++) {
        const int c = low(*name);
        if (!c) return n;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) continue;
        while (*stem && !((low(*stem) >= 'a' && low(*stem) <= 'z') || (*stem >= '0' && *stem <= '9'))) stem++;
        if (low(*stem) != c) return 0;
        stem++;
        n++;
    }
}

void mk_name(mk_song *m, const char *stem)
{
    if (!m || !m->lyrics) return;
    char *title = m->lyrics->hdr.title, *artist = m->lyrics->hdr.artist;
    const size_t cap = sizeof(m->lyrics->hdr.title);
    if (placeholder(title)) title[0] = '\0';
    if (placeholder(artist) || credit(artist)) artist[0] = '\0';
    char *dash = strstr(title, " - ");
    if (!artist[0] && dash && dash > title) {
        *dash = '\0';
        snprintf(artist, sizeof(m->lyrics->hdr.artist), "%s", title);
        memmove(title, dash + 3, strlen(dash + 3) + 1);
    }
    if (title[0] || !stem) return;
    int best = 0, words = 0;
    for (int i = 0; i < 64; i++) {
        const char *s = m->names[i];
        const int n = starts(stem, s);
        int sp = 0;
        for (const char *p = s; *p; p++) sp += *p == ' ';
        if (n < 3 || ieq(s, "words") || ieq(s, "lyrics") || n < best || (n == best && sp <= words)) continue;
        best = n;
        words = sp;
        char *u = ustar_utf8((const uint8_t *)s, strlen(s));
        if (u) snprintf(title, cap, "%s", u);
        free(u);
    }
}

static ustar_song *make_lyrics(acc *a, const seg *sg, size_t ns, char *title, size_t tcap, char *artist, size_t acap)
{
    /* Lyric events (type 5) if any; else the Text events (type 1) of the "Words" track, else of the track with most of them.
     * Text starting with '@' is information: "@T" is the title, then the artist; "@L" the language; "@K" the file kind. */
    int n5 = 0;
    for (size_t i = 0; i < a->nx; i++) n5 += a->x[i].type == 5;
    int want_track = -1;
    if (!n5) {
        int count[64] = { 0 };
        for (size_t i = 0; i < a->nx; i++) {
            const txt *t = &a->x[i];
            if (t->type != 1 || t->track >= 64 || (t->len && a->pool[t->off] == '@')) continue;
            count[t->track]++;
        }
        int best = 0;
        for (int k = 0; k < 64; k++) {
            if (ieq(a->names[k], "words") && count[k]) { want_track = k; break; }
            if (count[k] > best) { best = count[k]; want_track = k; }
        }
    }
    int titles = 0;
    for (size_t i = 0; i < a->nx; i++) {                      /* the "@T" lines */
        const txt *t = &a->x[i];
        if (t->type != 1 || t->len < 3 || a->pool[t->off] != '@' || a->pool[t->off + 1] != 'T') continue;
        char *u = ustar_utf8((const uint8_t *)a->pool + t->off + 2, t->len - 2);
        if (!u) continue;
        char *s = u;
        while (*s == ' ' || *s == '\t') s++;
        if (titles == 0) snprintf(title, tcap, "%s", s);
        else if (titles == 1) snprintf(artist, acap, "%s", s);
        titles++;
        free(u);
    }

    size_t cap = a->nx + 1, n = 0;
    syl *sy = malloc(cap * sizeof(syl));
    char *pool = malloc(a->np * 3 + a->nx + 8);
    if (!sy || !pool) { free(sy); free(pool); return NULL; }
    size_t pn = 0;
    int brk = 0;
    for (size_t i = 0; i < a->nx; i++) {
        const txt *t = &a->x[i];
        if (n5 ? t->type != 5 : (t->type != 1 || t->track != want_track)) continue;
        if (!n5 && t->len && a->pool[t->off] == '@') continue;
        char *u = ustar_utf8((const uint8_t *)a->pool + t->off, t->len);
        if (!u) continue;
        char *p = u;
        char clean[512];
        size_t cn = 0;
        int lead = 0, trail = 0;
        for (; *p && cn + 1 < sizeof(clean); p++) {
            if (*p == '\r' || *p == '\n' || *p == '/' || *p == '\\') { if (cn == 0) lead = 1; else trail = 1; continue; }
            if ((unsigned char)*p < 0x20) continue;
            clean[cn++] = *p;
        }
        clean[cn] = '\0';
        free(u);
        if (!n && cn && placeholder(clean)) { brk = 1; continue; }
        if (lead) brk = 1;
        if (!cn) { if (lead || trail) brk = 1; continue; }
        sy[n].tick = t->tick;
        sy[n].off = (uint32_t)pn;
        sy[n].brk = brk;
        memcpy(pool + pn, clean, cn + 1);
        pn += cn + 1;
        n++;
        brk = trail;
    }
    if (!n) { free(sy); free(pool); return NULL; }

    ustar_song *u = calloc(1, sizeof(*u));
    if (!u) { free(sy); free(pool); return NULL; }
    u->notes = calloc(n, sizeof(ustar_note));
    u->line_first = calloc(n + 2, sizeof(uint32_t));
    if (!u->notes || !u->line_first) { ustar_free(u); free(sy); free(pool); return NULL; }
    u->pool = pool;
    int line = 0;
    for (size_t i = 0; i < n; i++) {
        if (sy[i].brk && i) u->line_first[++line] = (uint32_t)i;
        ustar_note *nn = &u->notes[i];
        nn->t0 = ms_at(sg, ns, sy[i].tick);
        nn->kind = USN_NORMAL;
        nn->line = (uint16_t)line;
        nn->text = sy[i].off;
        nn->pitch = 0;
    }
    for (size_t i = 0; i < n; i++) {                           /* a syllable lasts until the next (at most 1.5 s) */
        uint32_t end = i + 1 < n ? u->notes[i + 1].t0 : u->notes[i].t0 + 1000;
        if (end > u->notes[i].t0 + 1500) end = u->notes[i].t0 + 1500;
        if (end < u->notes[i].t0 + 80) end = u->notes[i].t0 + 80;
        u->notes[i].t1 = end;
    }
    u->n_notes = (int)n;
    u->n_lines = line + 1;
    u->line_first[u->n_lines] = (uint32_t)n;
    u->bpm = a->nt ? 60000000.0 / a->t[0].usec : 120.0;
    snprintf(u->hdr.title, sizeof(u->hdr.title), "%s", title);
    snprintf(u->hdr.artist, sizeof(u->hdr.artist), "%s", artist);
    free(sy);
    return u;
}

/* ---------------------------------------------------------------- the file */
static uint32_t be32(const uint8_t *b) { return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3]; }

int mk_is_midi(const uint8_t *buf, size_t len) { return len >= 14 && memcmp(buf, "MThd", 4) == 0; }

void mk_free(mk_song *m)
{
    if (!m) return;
    free(m->ev);
    ustar_free(m->lyrics);
    free(m);
}

mk_song *mk_parse(const uint8_t *buf, size_t len, char *err, int errlen)
{
    if (len > MK_MAX_FILE) { set_err(err, errlen, "the MIDI file is too big"); return NULL; }
    if (!mk_is_midi(buf, len) || be32(buf + 4) < 6) { set_err(err, errlen, "not a MIDI file"); return NULL; }
    const int ntrk = (buf[10] << 8) | buf[11];
    const int div = (buf[12] << 8) | buf[13];
    if (div & 0x8000 || div == 0) { set_err(err, errlen, "MIDI timecode files aren't supported"); return NULL; }
    acc *a = calloc(1, sizeof(*a));
    if (!a) { set_err(err, errlen, "out of memory"); return NULL; }
    size_t i = 8 + be32(buf + 4);
    int track = 0, ok = 1;
    while (ok && track < ntrk && i + 8 <= len) {
        const uint32_t tl = be32(buf + i + 4);
        const size_t body = i + 8, end = body + tl > len ? len : body + tl;
        if (memcmp(buf + i, "MTrk", 4) == 0) ok = read_track(a, buf + body, end - body, track++);
        i = end;
    }
    mk_song *m = NULL;
    if (ok && a->nr) {
        seg *sg = malloc((a->nt + 2) * sizeof(seg));
        m = calloc(1, sizeof(*m));
        if (sg && m) {
            const size_t ns = make_segs(a, div, sg);
            qsort(a->r, a->nr, sizeof(rev), cmp_rev);
            m->ev = malloc(a->nr * sizeof(mk_ev));
            if (m->ev) {
                uint32_t last_end = 0;
                for (size_t k = 0; k < a->nr; k++) {
                    const rev *r = &a->r[k];
                    m->ev[k] = (mk_ev){ ms_at(sg, ns, r->tick), r->kind, r->ch, r->a, r->b };
                    if (r->kind != MK_CONTROL && r->kind != MK_PROGRAM && m->ev[k].t_ms > last_end) last_end = m->ev[k].t_ms;
                }
                m->n_ev = (int)a->nr;
                m->dur_ms = last_end + 2500;
                char title[96] = "", artist[96] = "";
                for (int k = 0; k < 64; k++) if (!a->sounds[k]) {
                    size_t e = strlen(a->names[k]);
                    while (e && a->names[k][e - 1] == ' ') a->names[k][--e] = '\0';
                    memcpy(m->names[k], a->names[k], sizeof(m->names[k]));
                }
                m->lyrics = make_lyrics(a, sg, ns, title, sizeof(title), artist, sizeof(artist));
                if (m->lyrics && m->lyrics->notes[m->lyrics->n_notes - 1].t1 + 500 > m->dur_ms)
                    m->dur_ms = m->lyrics->notes[m->lyrics->n_notes - 1].t1 + 500;
            } else { free(m); m = NULL; }
        } else { free(m); m = NULL; }
        free(sg);
    }
    if (!m) set_err(err, errlen, ok ? (a->nr ? "out of memory" : "the MIDI file has no notes") : "out of memory");
    free(a->r); free(a->t); free(a->x); free(a->pool); free(a);
    return m;
}
