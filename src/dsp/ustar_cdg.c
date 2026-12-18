/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "ustar_cdg.h"
#include "ustar_font.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PPS        300                 /* CD+G packets per second */
#define SCR_W      300
#define TW         6                   /* tile size */
#define TH         12
#define COLS       50
#define ROWS       18
#define VIS_X0     6
#define VIS_X1     294
#define SONG_SI_MAX 4              /* 16 px */
#define MAX_W      (VIS_X1 - VIS_X0 - 4)
#define SLOTS      4
#define MAX_EVENTS 700000

#define I_MEM      1
#define I_BORDER   2
#define I_TILE     6
#define I_TILE_XOR 38
#define I_COLOR_LO 30
enum { BG = 0, WHITE = 1, YELLOW = 2, OUTLINE = 3 };

static const int LINE_ROWS[SLOTS] = { 2, 6, 10, 14 };

/* ---------------------------------------------------------------- text */
/* Latin-1 supplement U+00C0..U+00FF without the accents */
static const char LATIN1[65] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";

void ustar_fold_ascii(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    while (*in && n + 1 < cap) {
        const uint8_t c = (uint8_t)*in;
        uint32_t cp;
        int extra;
        if (c < 0x80) { cp = c; extra = 0; }
        else if ((c >> 5) == 6) { cp = c & 0x1F; extra = 1; }
        else if ((c >> 4) == 14) { cp = c & 0x0F; extra = 2; }
        else if ((c >> 3) == 30) { cp = c & 0x07; extra = 3; }
        else { in++; out[n++] = '?'; continue; }
        in++;
        for (int k = 0; k < extra && ((uint8_t)*in >> 6) == 2; k++, in++) cp = (cp << 6) | ((uint8_t)*in & 63);
        char o;
        if (cp < 32 || cp == 127) o = ' ';
        else if (cp < 127) o = (char)cp;
        else if (cp >= 0xC0 && cp <= 0xFF) o = LATIN1[cp - 0xC0];
        else if (cp == 0x2018 || cp == 0x2019 || cp == 0x2032) o = '\'';
        else if (cp == 0x201C || cp == 0x201D) o = '"';
        else if (cp == 0x2013 || cp == 0x2014) o = '-';
        else if (cp == 0x2026) o = '.';
        else o = '?';
        out[n++] = o;
    }
    out[n] = '\0';
}

static const uf_glyph *glyph(int si, char ch)
{
    const int c = (uint8_t)ch;
    return &uf_glyphs[si][(c >= UF_FIRST && c <= UF_LAST ? c : '?') - UF_FIRST];
}

/* advance of the first n characters, in 1/16 px */
static int adv16(const char *s, int n, int si)
{
    int a = 0;
    for (int i = 0; i < n && s[i]; i++) a += glyph(si, s[i])->adv;
    return a;
}

/* the biggest size that fits the line */
static int pick_size(const char *s)
{
    for (int si = 0; si < UF_SIZES; si++)
        if ((adv16(s, (int)strlen(s), si) + 8) / 16 <= MAX_W) return si;
    return UF_SIZES - 1;
}

/* ---------------------------------------------------------------- strips */
/* A line of text as two masks (letters, and the letters grown by a pixel for the outline),
 * UF_STRIP rows tall, placed at pixel x0 on the screen and at a tile row. */
typedef struct {
    int w, x0, row0, si;
    uint8_t *ink, *out;
    char text[160];                     /* what was drawn (trimmed, ASCII) */
} strip;

static void strip_free(strip *s) { free(s->ink); free(s->out); s->ink = s->out = NULL; }

static int strip_make(strip *s, const char *text, int row0, int min_si)
{
    memset(s, 0, sizeof(*s));
    snprintf(s->text, sizeof(s->text), "%s", text);
    s->si = pick_size(s->text);
    if (s->si < min_si) s->si = min_si;
    int w = (adv16(s->text, (int)strlen(s->text), s->si) + 8) / 16 + 4;
    if (w > VIS_X1 - VIS_X0) w = VIS_X1 - VIS_X0;
    s->w = w;
    s->row0 = row0;
    s->x0 = VIS_X0 + (VIS_X1 - VIS_X0 - w) / 2;
    s->ink = calloc((size_t)w * UF_STRIP, 1);
    s->out = calloc((size_t)w * UF_STRIP, 1);
    if (!s->ink || !s->out) { strip_free(s); return 0; }
    int pen = 0;
    for (const char *p = s->text; *p; p++) {
        const uf_glyph *g = glyph(s->si, *p);
        const int gx = 2 + ((pen + 8) >> 4) + g->x;
        const int stride = (g->w + 7) / 8;
        for (int y = 0; y < g->h; y++)
            for (int x = 0; x < g->w; x++)
                if (uf_pool[g->off + (size_t)y * (size_t)stride + (size_t)(x >> 3)] & (0x80 >> (x & 7))) {
                    const int px = gx + x, py = g->y + y;
                    if (px >= 0 && px < w && py >= 0 && py < UF_STRIP) s->ink[py * w + px] = 1;
                }
        pen += g->adv;
    }
    for (int y = 0; y < UF_STRIP; y++)
        for (int x = 0; x < w; x++) {
            uint8_t v = 0;
            for (int dy = -1; dy <= 1 && !v; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    const int yy = y + dy, xx = x + dx;
                    if (yy >= 0 && yy < UF_STRIP && xx >= 0 && xx < w && s->ink[yy * w + xx]) { v = 1; break; }
                }
            s->out[y * w + x] = v;
        }
    return 1;
}

/* One tile's 12 rows of 6 bits (leftmost = bit 5) from a strip mask, only for screen x in [xa, xb). */
static int tile_bits(const strip *s, const uint8_t *mask, int trow, int tcol, int xa, int xb, uint8_t bits[12])
{
    int any = 0;
    for (int j = 0; j < 12; j++) {
        const int sy = trow * TH + j - s->row0 * TH;
        uint8_t v = 0;
        if (sy >= 0 && sy < UF_STRIP)
            for (int i = 0; i < TW; i++) {
                const int x = tcol * TW + i, sx = x - s->x0;
                if (x >= xa && x < xb && sx >= 0 && sx < s->w && mask[sy * s->w + sx]) v |= (uint8_t)(0x20 >> i);
            }
        bits[j] = v;
        any |= v;
    }
    return any;
}

/* ---------------------------------------------------------------- events */
typedef struct { uint32_t want, order; uint8_t pkt[24]; } ev_t;
typedef struct { ev_t *e; size_t n, cap; uint32_t seq; int fail; } evq;

static void ev_add(evq *q, uint32_t want, int flex, int instr, const uint8_t *data, int nd)
{
    if (q->fail) return;
    if (q->n >= MAX_EVENTS) { q->fail = 1; return; }
    if (q->n == q->cap) {
        const size_t nc = q->cap ? q->cap * 2 : 4096;
        ev_t *ne = realloc(q->e, nc * sizeof(ev_t));
        if (!ne) { q->fail = 1; return; }
        q->e = ne;
        q->cap = nc;
    }
    ev_t *e = &q->e[q->n++];
    e->want = want;
    e->order = (flex ? 0x80000000u : 0u) | (q->seq++ & 0x7FFFFFFFu);
    memset(e->pkt, 0, 24);
    e->pkt[0] = 0x09;
    e->pkt[1] = (uint8_t)(instr & 0x3F);
    for (int i = 0; i < nd && i < 16; i++) e->pkt[4 + i] = data[i] & 0x3F;
}

static void ev_tile(evq *q, uint32_t want, int flex, int instr, int c0, int c1, int row, int col, const uint8_t bits[12])
{
    uint8_t d[16] = { (uint8_t)c0, (uint8_t)c1, (uint8_t)row, (uint8_t)col };
    memcpy(d + 4, bits, 12);
    ev_add(q, want, flex, instr, d, 16);
}

static uint32_t slot_of_ms(uint32_t ms) { return (uint32_t)((uint64_t)ms * PPS / 1000u); }

/* a line's tiles: outline colour on the background, then the letters XORed white */
static void draw_strip(evq *q, uint32_t want, const strip *s)
{
    for (int tr = s->row0; tr < s->row0 + UF_STRIP / TH && tr < ROWS; tr++)
        for (int tc = s->x0 / TW; tc <= (s->x0 + s->w) / TW && tc < COLS; tc++) {
            uint8_t ob[12], ib[12];
            if (!tile_bits(s, s->out, tr, tc, 0, SCR_W, ob)) continue;
            ev_tile(q, want, 1, I_TILE, BG, OUTLINE, tr, tc, ob);
            if (tile_bits(s, s->ink, tr, tc, 0, SCR_W, ib)) ev_tile(q, want, 1, I_TILE_XOR, 0, OUTLINE ^ WHITE, tr, tc, ib);
        }
}

static void erase_strip(evq *q, uint32_t want, const strip *s)
{
    static const uint8_t zero[12];
    for (int tr = s->row0; tr < s->row0 + UF_STRIP / TH && tr < ROWS; tr++)
        for (int tc = s->x0 / TW; tc <= (s->x0 + s->w) / TW && tc < COLS; tc++) {
            uint8_t ob[12];
            if (tile_bits(s, s->out, tr, tc, 0, SCR_W, ob)) ev_tile(q, want, 1, I_TILE, BG, BG, tr, tc, zero);
        }
}

/* letters in screen x [xa, xb) turn from white to yellow */
static void wipe_strip(evq *q, uint32_t want, const strip *s, int xa, int xb)
{
    for (int tc = xa / TW; tc < (xb + TW - 1) / TW && tc < COLS; tc++)
        for (int tr = s->row0; tr < s->row0 + UF_STRIP / TH && tr < ROWS; tr++) {
            uint8_t ib[12];
            if (tile_bits(s, s->ink, tr, tc, xa, xb, ib)) ev_tile(q, want, 0, I_TILE_XOR, 0, WHITE ^ YELLOW, tr, tc, ib);
        }
}

static int cmp_ev(const void *a, const void *b)
{
    const ev_t *x = a, *y = b;
    if ((x->order >> 31) != (y->order >> 31)) return (x->order >> 31) < (y->order >> 31) ? -1 : 1;
    if (x->want != y->want) return x->want < y->want ? -1 : 1;
    return x->order < y->order ? -1 : x->order > y->order;
}

/* ---------------------------------------------------------------- the song */
static void line_text(const ustar_song *u, int line, char *out, size_t cap)
{
    char one[160];
    size_t n = 0;
    out[0] = '\0';
    for (uint32_t i = u->line_first[line]; i < u->line_first[line + 1]; i++) {
        ustar_fold_ascii(ustar_text(u, &u->notes[i]), one, sizeof(one));
        for (const char *p = one; *p && n + 1 < cap; p++) out[n++] = *p;
    }
    out[n] = '\0';
}

uint8_t *ustar_make_cdg(const ustar_song *u, size_t *len)
{
    evq q = { 0 };
    *len = 0;
    static const uint8_t pal[16] = { (1 << 2) | (2 >> 2), ((2 & 3) << 4) | 7,  (15 << 2) | (15 >> 2), ((15 & 3) << 4) | 15,
                                     (15 << 2) | (13 >> 2), ((13 & 3) << 4) | 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    const uint8_t bg[2] = { BG, 0 };
    ev_add(&q, 0, 0, I_COLOR_LO, pal, 16);
    ev_add(&q, 0, 0, I_MEM, bg, 2);
    ev_add(&q, 0, 0, I_BORDER, bg, 1);

    /* the title card: the title wipes yellow about a second in, as discs do */
    char title[160], artist[160];
    ustar_fold_ascii(u->hdr.title[0] ? u->hdr.title : "Untitled", title, sizeof(title));
    ustar_fold_ascii(u->hdr.artist[0] ? u->hdr.artist : "Unknown", artist, sizeof(artist));
    {
        strip t, a;
        const int tok = strip_make(&t, title, 6, 0), aok = strip_make(&a, artist, 10, 0);
        if (tok && aok) {
            draw_strip(&q, slot_of_ms(20), &t);
            draw_strip(&q, slot_of_ms(20), &a);
            wipe_strip(&q, slot_of_ms(1200), &t, 0, SCR_W);
        }
        strip_free(&t);
        strip_free(&a);
        if (!tok || !aok) { free(q.e); return NULL; }
    }
    const uint32_t first = u->notes[0].t0;
    const uint32_t t0 = first > 4000 + 2000 ? first - 4000 : 2000;
    ev_add(&q, slot_of_ms(t0), 0, I_MEM, bg, 2);                 /* title card off */

    /* one size for the whole song where the longest line allows it (not below SONG_SI_MAX), so the
     * text doesn't jump about; a longer line shrinks alone */
    int song_si = 0;
    for (int i = 0; i < u->n_lines; i++) {
        char raw[400];
        line_text(u, i, raw, sizeof(raw));
        const char *tp = raw;
        while (*tp == ' ') tp++;
        const int si = pick_size(tp);
        if (si > song_si) song_si = si;
    }
    if (song_si > SONG_SI_MAX) song_si = SONG_SI_MAX;
    strip old[SLOTS];
    memset(old, 0, sizeof(old));
    uint32_t slot_free[SLOTS];
    for (int s = 0; s < SLOTS; s++) slot_free[s] = t0 + 10;
    uint32_t last_end = t0;
    for (int i = 0; i < u->n_lines && !q.fail; i++) {
        const int s = i % SLOTS;
        char raw[400];
        line_text(u, i, raw, sizeof(raw));
        const char *tp = raw;
        int lead = 0;
        while (*tp == ' ') { tp++; lead++; }
        char text[160];
        snprintf(text, sizeof(text), "%s", tp);
        for (size_t n = strlen(text); n && text[n - 1] == ' '; n--) text[n - 1] = '\0';
        const uint32_t when_ms = slot_free[s];
        if (old[s].ink) { erase_strip(&q, slot_of_ms(when_ms), &old[s]); strip_free(&old[s]); }
        if (!text[0]) { slot_free[s] = when_ms; continue; }
        strip st;
        if (!strip_make(&st, text, LINE_ROWS[s], song_si)) { q.fail = 1; break; }
        draw_strip(&q, slot_of_ms(when_ms + 1), &st);
        /* the wipes, syllable by syllable, in steps of ~2 px */
        int consumed = 0;
        for (uint32_t k = u->line_first[i]; k < u->line_first[i + 1]; k++) {
            const ustar_note *n = &u->notes[k];
            char syl[160];
            ustar_fold_ascii(ustar_text(u, n), syl, sizeof(syl));
            const int from = consumed - lead, to = consumed + (int)strlen(syl) - lead;
            consumed += (int)strlen(syl);
            const int tl = (int)strlen(st.text);
            const int ca = from < 0 ? 0 : from > tl ? tl : from, cb = to < 0 ? 0 : to > tl ? tl : to;
            const int a = st.x0 + 2 + (adv16(st.text, ca, st.si) + 8) / 16, b = st.x0 + 2 + (adv16(st.text, cb, st.si) + 8) / 16;
            if (b <= a) continue;
            const int steps = (b - a + 1) / 2 > 1 ? (b - a + 1) / 2 : 1;
            const uint32_t dur = n->t1 > n->t0 ? n->t1 - n->t0 : 50;
            for (int j = 0; j < steps; j++) {
                const int xa = a + (b - a) * j / steps, xb = a + (b - a) * (j + 1) / steps;
                wipe_strip(&q, slot_of_ms(n->t0 + dur * (uint32_t)(j + 1) / (uint32_t)steps), &st, xa, xb);
            }
        }
        old[s] = st;
        const uint32_t end = u->notes[u->line_first[i + 1] - 1].t1;
        slot_free[s] = end + 300;
        if (end > last_end) last_end = end;
    }
    /* a slot no later line comes to keeps its sung (yellow) line: clear it as the others are cleared (the
     * song's last line stays a little longer), so old lines don't sit under the ones being sung */
    for (int s = 0; s < SLOTS && !q.fail; s++) {
        if (!old[s].ink) continue;
        uint32_t when_ms = slot_free[s];
        if (when_ms - 300 >= last_end) when_ms += 1200;
        erase_strip(&q, slot_of_ms(when_ms), &old[s]);
    }
    for (int s = 0; s < SLOTS; s++) strip_free(&old[s]);
    if (q.fail) { free(q.e); return NULL; }

    /* pack into 300 packets a second: wipes and clears at their time, drawing into the first free
     * slots after it (in order, so normal tiles come before the XOR that follows them) */
    qsort(q.e, q.n, sizeof(ev_t), cmp_ev);
    size_t cap = (size_t)slot_of_ms(last_end) + 6u * PPS, used_n = 0;
    uint8_t *used = calloc(cap, 1);
    if (!used) { free(q.e); return NULL; }
    uint8_t *out = NULL;
    uint32_t nxt = 0;
    size_t top = 0;
    for (size_t k = 0; k < q.n; k++) {
        const ev_t *e = &q.e[k];
        const int flex = (int)(e->order >> 31);
        size_t i = flex && e->want < nxt ? nxt : e->want;
        for (;; i++) {
            if (i >= cap) {
                const size_t nc = cap + 4u * PPS;
                uint8_t *nu = realloc(used, nc);
                if (!nu) { free(used); free(q.e); return NULL; }
                memset(nu + cap, 0, nc - cap);
                used = nu;
                cap = nc;
            }
            if (!used[i]) break;
        }
        used[i] = 1;
        used_n++;
        if (flex) nxt = (uint32_t)i + 1;
        if (i + 1 > top) top = i + 1;
        /* the stream is built after sorting out the slots: remember where each packet goes */
        ((ev_t *)e)->want = (uint32_t)i;
    }
    (void)used_n;
    size_t total = top + 3u * PPS;
    out = calloc(total, 24);
    if (!out) { free(used); free(q.e); return NULL; }
    for (size_t k = 0; k < q.n; k++) memcpy(out + (size_t)q.e[k].want * 24, q.e[k].pkt, 24);
    free(used);
    free(q.e);
    *len = total * 24;
    return out;
}
