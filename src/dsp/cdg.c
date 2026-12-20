/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "cdg.h"

#include <string.h>

#define CMD_CDG          0x09
#define I_MEMORY_PRESET  1
#define I_BORDER_PRESET  2
#define I_TILE           6
#define I_SCROLL_PRESET  20
#define I_SCROLL_COPY    24
#define I_TRANSPARENT    28
#define I_COLORS_LOW     30
#define I_COLORS_HIGH    31
#define I_TILE_XOR       38

#define INK_CONTRAST     8            /* a channel this far (of 15) from the background reads as text */
#define LINE_GAP_PKTS    150          /* recolours further apart than 0.5 s start a new line */
#define WIPE_FRESH_PKTS  (CDG_RATE * 4) /* follow a wipe for 4 s after it last moved */


/* Text is a colour with one channel far from the background's: white or yellow
 * on blue, and also dark blue on black (a sung colour on some discs, though
 * barely brighter). Outlines and shadows sit close to the background. */
static void update_ink(cdg_t *c)
{
    const int b = c->pal[c->bg];
    for (int i = 0; i < 16; i++) {
        int far = 0;
        for (int sh = 0; sh <= 8; sh += 4) {
            int d = ((c->pal[i] >> sh) & 15) - ((b >> sh) & 15);
            if (d < 0) d = -d;
            if (d > far) far = d;
        }
        c->ink[i] = far >= INK_CONTRAST;
    }
}

void cdg_reset(cdg_t *c)
{
    memset(c, 0, sizeof(*c));
    c->hl = -1;
    for (int i = 0; i < 16; i++) c->pal[i] = 0;
    update_ink(c);
}

/* Is the line at screen pixel (x, y) words? Discs also colour in a row of dashes (one a second) or a
 * solid bar to count an instrumental break down. Dashes are far less tall than letters; a bar is all
 * ink, where letters leave gaps. */
#define WORDS_REACH  60               /* look this far to each side */
#define WORDS_MIN_H  7
#define WORDS_MAX_H  40
#define BAR_MIN_W    48
static int is_words(const cdg_t *c, int x, int y)
{
    const int x0 = x > WORDS_REACH ? x - WORDS_REACH : 0, x1 = x + WORDS_REACH < CDG_W ? x + WORDS_REACH : CDG_W - 1;
    int lo = CDG_W, hi = -1, ink = 0, ya = y, yb = y;
    for (int dir = -1; dir <= 1; dir += 2) {
        for (int r = dir < 0 ? y : y + 1, gap = 0; r >= 0 && r < CDG_H && gap < 3 && yb - ya < WORDS_MAX_H; r += dir) {
            int n = 0;
            for (int i = x0; i <= x1; i++) if (c->ink[c->px[r][i]]) { n++; if (i < lo) lo = i; if (i > hi) hi = i; }
            if (!n) { gap++; continue; }
            gap = 0;
            ink += n;
            if (r < ya) ya = r;
            if (r > yb) yb = r;
        }
    }
    const int w = hi - lo + 1, h = yb - ya + 1;
    if (h < WORDS_MIN_H) return 0;
    return w < BAR_MIN_W || ink * 10 < w * h * 9;
}

static void note_recolour(cdg_t *c, int x, int y, int row, int colour)
{
    const uint32_t now = c->pkt + 1;                /* never 0: 0 means "no wipe yet" */
    const int lo = row < c->wipe_row_lo ? row : c->wipe_row_lo;
    const int hi = row > c->wipe_row_hi ? row : c->wipe_row_hi;
    /* the same line: recent, beside its rows, at most 3 tile rows (36 px) tall, not back at the left */
    const int same = c->wipe_pkt && now - c->wipe_pkt < LINE_GAP_PKTS &&
                     row >= c->wipe_row_lo - 1 && row <= c->wipe_row_hi + 1 && hi - lo < 3 && x + 30 >= c->wipe_x;
    if (same) {
        c->wipe_row_lo = lo;
        c->wipe_row_hi = hi;
        if (x > c->wipe_x) c->wipe_x = x;            /* a line is coloured in left to right */
    } else {
        c->wipe_row_lo = c->wipe_row_hi = row;
        c->wipe_x = x;
    }
    c->wipe_pkt = now;
    if (is_words(c, x, y)) c->sing_pkt = now;
    c->hl = colour;
}

static void tile(cdg_t *c, const uint8_t *d, int xor_mode)
{
    const int c0 = d[0] & 15, c1 = d[1] & 15;
    const int row = d[2] & 31, col = d[3] & 63;
    if (row >= 18 || col >= 50) return;
    const int x0 = col * 6, y0 = row * 12;
    int recol = 0, rx = -1, ry = 0, rc = -1;
    for (int y = 0; y < 12; y++) {
        const int bits = d[4 + y] & 63;
        uint8_t *line = c->px[y0 + y] + x0;
        for (int i = 0; i < 6; i++) {
            const int on = (bits >> (5 - i)) & 1;
            const int old = line[i];
            const int nw = xor_mode ? (old ^ (on ? c1 : c0)) & 15 : (on ? c1 : c0);
            if (nw == old) continue;
            line[i] = (uint8_t)nw;
            if (c->ink[old] && c->ink[nw]) { recol++; if (x0 + i > rx) { rx = x0 + i; ry = y0 + y; } rc = nw; }
        }
    }
    if (recol) note_recolour(c, rx, ry, row, rc);
}

static void scroll(cdg_t *c, const uint8_t *d, int copy)
{
    const int colour = d[0] & 15;
    const int hs = d[1] & 63, vs = d[2] & 63;
    const int hcmd = (hs >> 4) & 3, vcmd = (vs >> 4) & 3;
    c->h_off = hs & 7;
    if (c->h_off > 5) c->h_off = 5;
    c->v_off = vs & 15;
    if (c->v_off > 11) c->v_off = 11;
    const int dx = hcmd == 1 ? 6 : hcmd == 2 ? -6 : 0;
    const int dy = vcmd == 1 ? 12 : vcmd == 2 ? -12 : 0;
    if (!dx && !dy) return;
    /* rows: move by whole rows through a 12-row stash (copy wraps, preset fills) */
    static uint8_t stash[12][CDG_W];                /* worker thread only */
    if (dy) {
        const int n = dy > 0 ? dy : -dy;
        if (dy > 0) {                                /* down: the bottom n rows come in at the top */
            memcpy(stash, c->px[CDG_H - n], (size_t)n * CDG_W);
            memmove(c->px[n], c->px[0], (size_t)(CDG_H - n) * CDG_W);
            if (copy) memcpy(c->px[0], stash, (size_t)n * CDG_W); else memset(c->px[0], colour, (size_t)n * CDG_W);
        } else {
            memcpy(stash, c->px[0], (size_t)n * CDG_W);
            memmove(c->px[0], c->px[n], (size_t)(CDG_H - n) * CDG_W);
            if (copy) memcpy(c->px[CDG_H - n], stash, (size_t)n * CDG_W); else memset(c->px[CDG_H - n], colour, (size_t)n * CDG_W);
        }
    }
    if (dx) {
        const int n = dx > 0 ? dx : -dx;
        for (int y = 0; y < CDG_H; y++) {
            uint8_t *r = c->px[y], keep[6];
            if (dx > 0) {
                memcpy(keep, r + CDG_W - n, (size_t)n);
                memmove(r + n, r, (size_t)(CDG_W - n));
                if (copy) memcpy(r, keep, (size_t)n); else memset(r, colour, (size_t)n);
            } else {
                memcpy(keep, r, (size_t)n);
                memmove(r, r + n, (size_t)(CDG_W - n));
                if (copy) memcpy(r + CDG_W - n, keep, (size_t)n); else memset(r + CDG_W - n, colour, (size_t)n);
            }
        }
    }
    /* the wipe moved with the picture */
    if (c->wipe_pkt) {
        c->wipe_x += dx;
        c->wipe_row_lo += dy / 12;
        c->wipe_row_hi += dy / 12;
    }
}

void cdg_packet(cdg_t *c, const uint8_t *p)
{
    if ((p[0] & 63) == CMD_CDG) {
        const uint8_t *d = p + 4;
        switch (p[1] & 63) {
        case I_MEMORY_PRESET:
            c->bg = d[0] & 15;
            memset(c->px, c->bg, sizeof(c->px));
            c->wipe_pkt = c->sing_pkt = 0;           /* a new page: nothing being sung yet */
            c->hl = -1;
            update_ink(c);
            break;
        case I_BORDER_PRESET: {
            const uint8_t b = (uint8_t)(d[0] & 15);
            for (int y = 0; y < CDG_H; y++) {
                if (y < CDG_VIS_Y || y >= CDG_VIS_Y + CDG_VIS_H) { memset(c->px[y], b, CDG_W); continue; }
                memset(c->px[y], b, CDG_VIS_X);
                memset(c->px[y] + CDG_VIS_X + CDG_VIS_W, b, CDG_W - CDG_VIS_X - CDG_VIS_W);
            }
            break;
        }
        case I_TILE:          tile(c, d, 0); break;
        case I_TILE_XOR:      tile(c, d, 1); break;
        case I_SCROLL_PRESET: scroll(c, d, 0); break;
        case I_SCROLL_COPY:   scroll(c, d, 1); break;
        case I_COLORS_LOW:
        case I_COLORS_HIGH: {
            const int base = (p[1] & 63) == I_COLORS_HIGH ? 8 : 0;
            for (int i = 0; i < 8; i++) {
                const int hi = d[2 * i] & 63, lo = d[2 * i + 1] & 63;
                const int r = (hi >> 2) & 15, g = ((hi & 3) << 2) | ((lo >> 4) & 3), b = lo & 15;
                c->pal[base + i] = (uint16_t)((r << 8) | (g << 4) | b);
            }
            update_ink(c);
            break;
        }
        default: break;                              /* Transparent colour and the rest: nothing to show */
        }
    }
    c->pkt++;
}

uint32_t cdg_run(cdg_t *c, const uint8_t *data, uint32_t len, uint32_t upto, uint32_t budget)
{
    const uint32_t total = len / CDG_PACKET;
    if (upto > total) upto = total;
    uint32_t n = 0;
    while (c->pkt < upto && n < budget) {
        cdg_packet(c, data + (size_t)c->pkt * CDG_PACKET);
        n++;
    }
    return n;
}

void cdg_view_reset(cdg_view *v)
{
    memset(v, 0, sizeof(*v));
    v->cur = -1;
    v->prog = -1;
}

/* ---------------------------------------------------------------- the OLED window
 * Text lines are found from the ink itself: rows of the visible area with ink,
 * gaps of up to LINE_JOIN rows closed. The line being sung goes at the top,
 * then the lines after it while they fit, all at one zoom (k screen pixels per
 * OLED pixel, never closer than K_MIN) so the widest of them fills the width. */
#define LINE_JOIN   3
#define MAX_LINES   18
#define K_MIN_X100  140          /* at most 1 OLED pixel per 1.4 screen pixels */
#define LINE_GAP    3            /* OLED rows between lines */
#define UL_ROWS     3            /* under the sung line: a gap and a 2-row underline */
#define TOP_ROWS    1            /* margin above the first line */
#define TALL_ROWS   22           /* the sung line is stretched upwards to at most this, where the width keeps it small */
#define TALL_MAX    2            /* ... and to at most this many times its height */
#define TALL_ON     48           /* % of a pixel's footprint with ink that turns it on, stretched */

typedef struct { int y0, y1, x0, x1; } band;

static int ink_at(const cdg_t *c, int dx, int dy)
{
    const int sx = CDG_VIS_X + dx + c->h_off, sy = CDG_VIS_Y + dy + c->v_off;
    return sx < CDG_W && sy < CDG_H && c->ink[c->px[sy][sx]];
}

static int find_bands(const cdg_t *c, band *b)
{
    int n = 0, gap = 0;
    for (int dy = 0; dy < CDG_VIS_H; dy++) {
        int x0 = CDG_VIS_W, x1 = -1;
        for (int dx = 0; dx < CDG_VIS_W; dx++)
            if (ink_at(c, dx, dy)) { if (dx < x0) x0 = dx; x1 = dx; }
        if (x1 < 0) { gap++; continue; }
        if (n && gap <= LINE_JOIN) {
            band *t = &b[n - 1];
            t->y1 = dy;
            if (x0 < t->x0) t->x0 = x0;
            if (x1 > t->x1) t->x1 = x1;
        } else if (n < MAX_LINES) {
            b[n].y0 = b[n].y1 = dy; b[n].x0 = x0; b[n].x1 = x1;
            n++;
        }
        gap = 0;
    }
    return n;
}

/* zoom (x100) that fits these lines across the screen, each no taller than it */
static int zoom_for(const band *b, int from, int to)
{
    int k = K_MIN_X100;
    for (int i = from; i <= to; i++) {
        const int kw = ((b[i].x1 - b[i].x0 + 1) * 100 + CDG_OLED_W - 3) / (CDG_OLED_W - 2);
        const int kh = ((b[i].y1 - b[i].y0 + 1) * 100 + CDG_OLED_H - TOP_ROWS - UL_ROWS - 1) / (CDG_OLED_H - TOP_ROWS - UL_ROWS);
        if (kw > k) k = kw;
        if (kh > k) k = kh;
    }
    return k;
}

static int rows_for(const band *b, int k) { return ((b->y1 - b->y0 + 1) * 100 + k - 1) / k; }

static void set_bit(uint8_t *bits, int x, int y)
{
    if (x >= 0 && x < CDG_OLED_W && y >= 0 && y < CDG_OLED_H) bits[y * CDG_OLED_ROW + (x >> 3)] |= (uint8_t)(0x80 >> (x & 7));
}

/* one line `h` rows tall at zoom k (across), its top-left at OLED (ox0, oy0): on where >= 4 of 9 samples in the pixel's footprint are ink */
static int draw_band(const cdg_t *c, const band *b, int k, int h, int ox0, int oy0, uint8_t *bits)
{
    const int w = ((b->x1 - b->x0 + 1) * 100 + k - 1) / k, src = b->y1 - b->y0 + 1;
    const int ky = h == rows_for(b, k) ? k : (src * 100 + h - 1) / h;
    /* samples across and down, and how many must be ink: stretched, a pixel covers hardly more than one row, so the
     * width decides and wants finer steps than thirds */
    const int nx = ky == k ? 3 : 8, ny = ky == k ? 3 : 2, need = ky == k ? 4 : (nx * ny * TALL_ON + 50) / 100;
    int any = 0;
    for (int oy = 0; oy < h; oy++) {
        for (int ox = 0; ox < w; ox++) {
            int hits = 0;
            for (int j = 0; j < ny; j++) {
                const int dy = b->y0 + (oy * ky + (2 * j + 1) * ky / (2 * ny)) / 100;
                if (dy > b->y1) continue;
                for (int i = 0; i < nx; i++) {
                    const int dx = b->x0 + (ox * k + (2 * i + 1) * k / (2 * nx)) / 100;
                    if (dx <= b->x1) hits += ink_at(c, dx, dy);
                }
            }
            if (hits >= need) { set_bit(bits, ox0 + ox, oy0 + oy); any = 1; }
        }
    }
    return any;
}

uint32_t cdg_layout_sig(const cdg_t *c)
{
    band b[MAX_LINES];
    const int n = find_bands(c, b);
    uint32_t h = 2166136261u ^ (uint32_t)n;
    for (int i = 0; i < n; i++) {
        const int f[4] = { b[i].y0, b[i].y1, b[i].x0, b[i].x1 };
        for (int j = 0; j < 4; j++) h = (h ^ (uint32_t)f[j]) * 16777619u;
    }
    return h;
}

int cdg_render_oled(const cdg_t *c, cdg_view *v, uint8_t *bits)
{
    memset(bits, 0, CDG_OLED_ROW * CDG_OLED_H);
    band b[MAX_LINES];
    const int n = find_bands(c, b);
    v->settled = 1;
    v->lines = 0;
    v->sung_x = 0;
    v->prog = -1;
    if (!n) { v->cur = -1; return 0; }

    /* the line being sung: the one the wipe is in (or the first, before any singing) */
    const int wiping = c->wipe_pkt && c->pkt - c->wipe_pkt < WIPE_FRESH_PKTS && c->hl >= 0;
    int cur = 0;
    if (wiping) {
        const int wy0 = c->wipe_row_lo * 12 - CDG_VIS_Y - c->v_off;
        const int wy1 = (c->wipe_row_hi + 1) * 12 - 1 - CDG_VIS_Y - c->v_off;
        int best = -1, overlap = 0;
        for (int i = 0; i < n; i++) {
            const int o = (b[i].y1 < wy1 ? b[i].y1 : wy1) - (b[i].y0 > wy0 ? b[i].y0 : wy0);
            if (o >= 0 && (best < 0 || o > overlap)) { best = i; overlap = o; }
        }
        if (best >= 0) cur = best;
        else while (cur < n - 1 && b[cur].y1 < wy0) cur++;       /* the wiped line is gone: the one after */
    }

    /* the lines after it, while they fit at a shared zoom */
    int last = cur, k = zoom_for(b, cur, cur);
    while (last + 1 < n) {
        const int k2 = zoom_for(b, cur, last + 1);
        int h = TOP_ROWS + UL_ROWS;
        for (int i = cur; i <= last + 1; i++) h += rows_for(&b[i], k2) + (i > cur ? LINE_GAP : 0);
        if (h > CDG_OLED_H) break;
        last++;
        k = k2;
    }
    /* and the sung line taller, in the room that is left; lines past the next one make way for it */
    int tall = rows_for(&b[cur], k);
    {
        const int plain = tall;
        int want = plain * TALL_MAX > TALL_ROWS ? TALL_ROWS : plain * TALL_MAX;
        if (want < plain) want = plain;
        for (;;) {
            int room = CDG_OLED_H - TOP_ROWS - UL_ROWS;
            for (int i = cur + 1; i <= last; i++) room -= rows_for(&b[i], k) + LINE_GAP;
            if (room < want && last > cur + 1) { last--; continue; }
            tall = room < want ? room : want;
            break;
        }
        if (tall < plain) tall = plain;
    }
    v->cur = cur;
    v->lines = last - cur + 1;
    v->zoom = k;

    int any = 0, oy = TOP_ROWS;
    for (int i = cur; i <= last; i++) {
        const int w = ((b[i].x1 - b[i].x0 + 1) * 100 + k - 1) / k;
        const int ox0 = (CDG_OLED_W - w) / 2;
        const int h = i == cur ? tall : rows_for(&b[i], k);
        any |= draw_band(c, &b[i], k, h, ox0, oy, bits);
        oy += h;
        if (i == cur) {
            if (wiping) {                                 /* how far it has been sung: an underline */
                const int wx = c->wipe_x - CDG_VIS_X - c->h_off;
                int ux1 = ox0 + ((wx - b[i].x0 + 1) * 100) / k;
                if (ux1 > ox0 + w) ux1 = ox0 + w;
                for (int x = ox0; x < ux1; x++) { set_bit(bits, x, oy + 1); set_bit(bits, x, oy + 2); }
                v->sung_x = ux1;
                const int pr = (wx - b[i].x0 + 1) * 1000 / (b[i].x1 - b[i].x0 + 1);
                v->prog = pr < 0 ? 0 : pr > 1000 ? 1000 : pr;
            }
            oy += UL_ROWS;
        }
        oy += LINE_GAP;
    }
    return any;
}

int cdg_oled_runs(const uint8_t *bits, char *out, int cap)
{
    static const char hex[] = "0123456789abcdef";
    int n = 0;
    for (int y = 0; y < CDG_OLED_H; y++) {
        const uint8_t *row = bits + y * CDG_OLED_ROW;
        if (y) { if (n + 1 >= cap) return -1; out[n++] = '/'; }
        int x = 0;
        while (x < CDG_OLED_W) {
            while (x < CDG_OLED_W && !(row[x >> 3] & (0x80 >> (x & 7)))) x++;
            if (x >= CDG_OLED_W) break;
            int s = x;
            while (x < CDG_OLED_W && (row[x >> 3] & (0x80 >> (x & 7)))) x++;
            if (n + 4 >= cap) return -1;
            out[n++] = hex[s >> 4]; out[n++] = hex[s & 15];
            out[n++] = hex[(x - s) >> 4]; out[n++] = hex[(x - s) & 15];
        }
    }
    if (n >= cap) return -1;
    out[n] = '\0';
    return n;
}
