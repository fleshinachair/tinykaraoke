/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Is the song coming out of loudspeakers? The output socket can't say (a pair
 * of headphones and a PA look the same to the Move), but the mic can: through
 * loudspeakers it hears the song too, always the same few milliseconds late.
 *
 * The audio thread hands over the mic and the music at a quarter of the rate
 * (bl_feed). The worker (bl_step) cross-correlates them, every frequency
 * weighing the same (so a loud singer doesn't drown the song), and adds up
 * ~3 s at a time. A singer follows the song but never repeats its waveform:
 * only the song itself gives a peak that stands out AND comes back at the same
 * delay. BL_LOOKS of those in a row, loud enough to matter (headphones leak a
 * little into a mic too), make a hit.
 */
#ifndef TINYKARAOKE_BLEED_H
#define TINYKARAOKE_BLEED_H

#include <stdatomic.h>
#include <stdint.h>
#include "kar_util.h"

#define BL_DECIM   4
#define BL_N       4096            /* FFT: the mic's frame; the music's is half of it, so delays up to ~185 ms */
#define BL_HOP     (BL_N / 2)
#define BL_RING    16384u          /* ~1.5 s: a worker busy for longer loses some, no harm */
#define BL_FRAMES  16              /* frames in a look, ~3 s */
#define BL_LOOKS   3
#define BL_MIN_DB  (-40.0f)        /* the song in the mic, against the song at the output */

typedef struct bleed_s {
    /* audio thread */
    float sr;
    kar_biquad lp[2][2];           /* mic, music */
    int   phase;

    /* audio thread -> worker */
    float ring[BL_RING][2];
    atomic_uint w, r;
    atomic_uint epoch;             /* bumped to start afresh */

    /* worker */
    unsigned epoch_seen;
    float re[BL_N], im[BL_N];
    float tw_c[BL_N / 2], tw_s[BL_N / 2], win[BL_N / 2];
    uint16_t rev[BL_N];
    int   lo, hi;                  /* the bins used */
    float pr[BL_N / 2], pi[BL_N / 2];     /* sum of the unit cross-spectra */
    float xr[BL_N / 2], xi[BL_N / 2];     /* sum of the plain ones */
    float pp[BL_N / 2];                   /* the music's power */
    int   frames, looks, lag;

    /* worker -> audio thread / tests */
    atomic_uint hits;
    float last_z, last_db, last_ms;       /* the last look (the worker's own: log, tests) */
} bleed_t;

void bl_init(bleed_t *b, float sr);
/* Audio thread. `music` is the song as it goes out (mono), `mic` the mic as it came in. */
void bl_feed(bleed_t *b, const float *mic, const float *music, int n);
void bl_restart(bleed_t *b);
/* Worker: at most one frame; 1 if there was one, 2 if it finished a look. */
int  bl_step(bleed_t *b);

#endif
