/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Streaming stereo sample-rate converter (any rate -> 44.1 kHz), Kaiser-windowed-sinc
 * polyphase with linear interpolation between phases. Worker thread only: it
 * is used while decoding a song, never on the audio thread.
 *
 * Feed int16 stereo frames with rs_push; it writes as many output frames as it
 * can. rs_finish flushes the filter tail (zero padding).
 */
#ifndef TINYKARAOKE_RESAMPLE_H
#define TINYKARAOKE_RESAMPLE_H

#include <stdint.h>

#define RS_TAPS   64           /* filter length per output sample (even) */
#define RS_PHASES 256
#define RS_HIST   (RS_TAPS * 2)

typedef struct {
    double step;               /* input frames per output frame */
    double pos;                /* read position, relative to hist[0] */
    float  table[RS_PHASES + 1][RS_TAPS];
    float  hist[2][RS_HIST + 4096];
    int    nhist;              /* frames currently in hist */
    int    passthrough;        /* in rate == out rate */
} resampler_t;

void rs_init(resampler_t *r, int in_rate, int out_rate);
/* in: n stereo frames. out: room for out_cap frames. Returns frames written.
 * Consumes all n input frames as long as out_cap >= rs_max_out(r, n). */
int  rs_push(resampler_t *r, const int16_t *in, int n, int16_t *out, int out_cap);
int  rs_finish(resampler_t *r, int16_t *out, int out_cap);
int  rs_max_out(const resampler_t *r, int n_in);

#endif
