/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Master brickwall limiter: 64-sample (1.45 ms) lookahead, instant attack
 * across the window, smooth release, then a hard clamp at the ceiling as a
 * last resort. Audio thread, fixed state.
 */
#ifndef TINYKARAOKE_LIMITER_H
#define TINYKARAOKE_LIMITER_H

#define LIM_LOOK 64

typedef struct {
    float buf[2][LIM_LOOK];
    float need[LIM_LOOK];
    int   w;
    float g;
    float ceiling;
    float rel;
    float gr_min;          /* lowest gain since last read (meter) */
} limiter_t;

void lim_init(limiter_t *m, float sample_rate, float ceiling_db);
/* in place; latency LIM_LOOK - 1 samples */
void lim_process(limiter_t *m, float *l, float *r, int n);

#endif
