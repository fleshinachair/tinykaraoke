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

#define WIN_W  (CDG_OLED_W * 2)
#define WIN_H  (CDG_OLED_H * 2)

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

static void note_recolour(cdg_t *c, int x, int row, int colour)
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
    c->hl = colour;
}

static void tile(cdg_t *c, const uint8_t *d, int xor_mode)
{
    const int c0 = d[0] & 15, c1 = d[1] & 15;
    const int row = d[2] & 31, col = d[3] & 63;
    if (row >= 18 || col >= 50) return;
    const int x0 = col * 6, y0 = row * 12;
    int recol = 0, rx = -1, rc = -1;
    for (int y = 0; y < 12; y++) {
        const int bits = d[4 + y] & 63;
        uint8_t *line = c->px[y0 + y] + x0;
        for (int i = 0; i < 6; i++) {
            const int on = (bits >> (5 - i)) & 1;
            const int old = line[i];
            const int nw = xor_mode ? (old ^ (on ? c1 : c0)) & 15 : (on ? c1 : c0);
            if (nw == old) continue;
            line[i] = (uint8_t)nw;
            if (c->ink[old] && c->ink[nw]) { recol++; if (x0 + i > rx) rx = x0 + i; rc = nw; }
        }
    }
    if (recol) note_recolour(c, rx, row, rc);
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
            c->wipe_pkt = 0;                         /* a new page: nothing being sung yet */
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
    v->top = (CDG_VIS_Y + (CDG_VIS_H - WIN_H) / 2) & ~1;
    v->left = CDG_VIS_X;
    v->settled = 0;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* one step of an ease toward t, in even steps (odd positions shimmer when halved) */
static int ease(int at, int t)
{
    int d = t - at;
    if (d == 0) return at;
    int s = (d / 3) & ~1;
    if (s == 0) s = d > 0 ? 2 : -2;
    if ((d > 0 && s > d) || (d < 0 && s < d)) s = d;
    return at + s;
}

/* OLED column -> the two screen columns it samples: 288 visible columns onto 128 (x 2.25) */
static int col_a(int ox) { return CDG_VIS_X + (ox * 9) / 4; }
static int col_b(int ox) { return CDG_VIS_X + (ox * 9 + 4) / 4; }

int cdg_render_oled(const cdg_t *c, cdg_view *v, uint8_t *bits)
{
    const int wiping = c->wipe_pkt && c->pkt - c->wipe_pkt < WIPE_FRESH_PKTS;
    int tt;
    if (wiping) {
        tt = c->wipe_row_lo * 12 - 8;                                 /* the sung line near the top, the next one below */
    } else {
        cdg_view dflt;
        cdg_view_reset(&dflt);
        tt = dflt.top;
    }
    tt = clampi(tt, CDG_VIS_Y, CDG_VIS_Y + CDG_VIS_H - WIN_H) & ~1;
    v->top = ease(v->top, tt);
    v->left = CDG_VIS_X;
    v->settled = v->top == tt;

    /* the part of the sung line already sung: an inverted bar, in OLED pixels */
    int by0 = 1, by1 = 0, bx0 = 0, bx1 = -1;
    if (wiping && c->hl >= 0) {
        by0 = (c->wipe_row_lo * 12 - v->top) / 2 - 1;
        by1 = ((c->wipe_row_hi + 1) * 12 - v->top) / 2;
        bx1 = ((c->wipe_x - CDG_VIS_X) * 4) / 9;
        bx0 = bx1 + 1;
        for (int oy = by0 < 0 ? 0 : by0; oy <= by1 && oy < CDG_OLED_H; oy++) {       /* where the line starts */
            const int sy = v->top + 2 * oy + c->v_off;
            for (int ox = 0; ox < bx0 && ox < CDG_OLED_W; ox++) {
                const int sx = col_a(ox) + c->h_off;
                if (sy + 1 < CDG_H && sx < CDG_W && (c->ink[c->px[sy][sx]] || c->ink[c->px[sy + 1][sx]])) { bx0 = ox; break; }
            }
        }
        bx0 -= 2;
    }

    memset(bits, 0, CDG_OLED_ROW * CDG_OLED_H);
    int any = 0;
    for (int oy = 0; oy < CDG_OLED_H; oy++) {
        const int sy = v->top + 2 * oy + c->v_off;
        if (sy < 0 || sy + 1 >= CDG_H) continue;
        const uint8_t *r0 = c->px[sy], *r1 = c->px[sy + 1];
        const int in_band = oy >= by0 && oy <= by1;
        uint8_t *out = bits + oy * CDG_OLED_ROW;
        for (int ox = 0; ox < CDG_OLED_W; ox++) {
            const int sa = col_a(ox) + c->h_off, sb = col_b(ox) + c->h_off;
            int on = 0;
            if (sb < CDG_W) on = c->ink[r0[sa]] + c->ink[r0[sb]] + c->ink[r1[sa]] + c->ink[r1[sb]] >= 2;
            if (on) any = 1;
            if (in_band && ox >= bx0 && ox <= bx1) on = !on;
            if (on) out[ox >> 3] |= (uint8_t)(0x80 >> (ox & 7));
        }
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
