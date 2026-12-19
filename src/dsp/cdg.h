/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * CD+G decoder and the OLED lyric window. WORKER THREAD ONLY (fixed-size
 * state, no allocation, but a seek replays the stream from the start).
 *
 * The stream is 24-byte packets, 300 per second. A packet with command 0x09
 * carries one CD+G instruction; we handle Memory Preset, Border Preset, Tile
 * Block (normal and XOR), Scroll Preset / Copy and the two colour-table loads.
 * The screen is 300 x 216 pixels of 4-bit colour indices; what a player shows
 * is the 288 x 192 area inside the border, shifted by the scroll offsets.
 *
 * Following the singer: karaoke colours a line in as it is sung, by redrawing
 * or XOR-ing tiles so text pixels change from one text colour to another.
 * Drawing a new line (background -> text) or erasing one (text -> background)
 * is not that, so a "recolour" of text pixels marks the wipe: where it is
 * (wipe_x, the line's tile rows) and which colour sung text turns (hl).
 *
 * The OLED window is the whole 128 x 64 screen. Text is "ink": a colour with
 * a channel far from the background's (outlines and shadows are not). The
 * lines are found from the ink; the line being sung goes at the top, the lines
 * after it below while they fit, zoomed so the widest fills the screen (short
 * lines come out bigger), sampled by area so letters keep their gaps. A
 * 2-pixel underline grows under the sung line as it is sung.
 */
#ifndef TINYKARAOKE_CDG_H
#define TINYKARAOKE_CDG_H

#include <stdint.h>

#define CDG_W          300
#define CDG_H          216
#define CDG_PACKET     24
#define CDG_RATE       300            /* packets per second */
#define CDG_VIS_X      6              /* visible area inside the border */
#define CDG_VIS_Y      12
#define CDG_VIS_W      288
#define CDG_VIS_H      192

#define CDG_OLED_W     128
#define CDG_OLED_H     64
#define CDG_OLED_ROW   (CDG_OLED_W / 8)

typedef struct {
    uint8_t  px[CDG_H][CDG_W];        /* colour index per pixel */
    uint16_t pal[16];                 /* 0x0RGB, 4 bits per channel */
    uint8_t  ink[16];                 /* colour reads as text against bg */
    int      bg;                      /* colour of the last Memory Preset */
    int      h_off, v_off;            /* scroll offsets, 0..5 / 0..11 */
    uint32_t pkt;                     /* packets processed */

    /* the wipe */
    int      hl;                      /* colour sung text turns, -1 unknown */
    int      wipe_x;                  /* screen x of the newest recoloured pixel */
    int      wipe_row_lo, wipe_row_hi;/* tile rows (0..17) of the line being sung */
    uint32_t wipe_pkt;                /* packet of the newest recolour; 0 = none yet */
    uint32_t sing_pkt;                /* the same, of words only: not the dashes or bar some discs count down a break with */
} cdg_t;

typedef struct {
    int cur;                          /* the line being sung (index among the lines found), -1 none */
    int lines;                        /* lines on the screen */
    int zoom;                         /* screen pixels per OLED pixel, x100 */
    int sung_x;                       /* OLED x where the underline ends */
    int prog;                         /* how much of the sung line is sung, 0..1000; -1 none being sung */
    int settled;                      /* nothing is moving (always 1: the layout jumps line to line) */
} cdg_view;

void cdg_reset(cdg_t *c);
void cdg_packet(cdg_t *c, const uint8_t *p);
/* Process packets up to (not including) packet `upto`, at most `budget` of
 * them. Returns how many were processed. */
uint32_t cdg_run(cdg_t *c, const uint8_t *data, uint32_t len, uint32_t upto, uint32_t budget);

void cdg_view_reset(cdg_view *v);
/* Lay out and draw the window: 1 bit per pixel, MSB first, CDG_OLED_ROW bytes
 * per row. Returns 1 if any ink shows. */
int  cdg_render_oled(const cdg_t *c, cdg_view *v, uint8_t *bits);

/* A fingerprint of where the text lines are (count and extents, not their colours): changes when
 * lines appear, go or move (a title card or a page being drawn tile by tile, a page turn), not
 * while a line is being coloured in. */
uint32_t cdg_layout_sig(const cdg_t *c);

/* The bitmap as text for ui.js: rows separated by '/', each row a list of
 * runs "xxww" (start, width; two hex digits each). Returns the length, or -1
 * if cap is too small. */
int  cdg_oled_runs(const uint8_t *bits, char *out, int cap);

#endif
