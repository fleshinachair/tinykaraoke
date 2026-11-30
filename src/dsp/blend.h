/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Auto blend: sits the voice in the music. AUDIO THREAD (fixed state, no
 * allocation), one call per block.
 *
 * Level: the music's loudness (high-passed at 120 Hz so the bass doesn't rule
 * it) and the dry voice's loudness while singing, each remembered over ~1.5 s.
 * The voice gain glides (BLEND_SLEW_DB_S, within +-BLEND_RANGE_DB) to put the
 * voice BLEND_OFFSET_DB above the music. Between phrases it holds, so room
 * noise is never turned up; with no music it drifts back to 0 dB.
 *
 * Room: while singing, the music dips by up to BLEND_DUCK_DB around 2.5 kHz
 * (about 1.3-4.6 kHz, where words carry), so the voice doesn't fight guide
 * melodies and backing vocals and the music doesn't sound quieter: the music
 * minus k x a band-pass of itself, k gliding in over 60 ms and out over 400.
 */
#ifndef TINYKARAOKE_BLEND_H
#define TINYKARAOKE_BLEND_H

#include "kar_util.h"

#define BLEND_OFFSET_DB   2.0f        /* the voice this far above the music */
#define BLEND_RANGE_DB    9.0f
#define BLEND_SPEAKER_DB  3.0f        /* the most boost in speaker mode */
#define BLEND_SLEW_DB_S   4.0f
#define BLEND_DUCK_DB    -4.0f
#define BLEND_DUCK_HZ     2500.0f
#define BLEND_SING_DB   -42.0f        /* the dry voice (mean square, dBFS) above this, and pitched: singing */
#define BLEND_MUSIC_DB  -50.0f        /* music quieter than this is not measured */

typedef struct {
    float sr;
    kar_biquad hp, bp[2];
    float music_lt, voice_lt;         /* remembered loudness, dB */
    int   music_seen, voice_seen;
    float music_quiet;                /* seconds the music has been below BLEND_MUSIC_DB */
    float sing_hold;                  /* seconds singing lasts past the last pitched block (consonants) */
    int   singing;
    float gain_db;                    /* the voice gain now */
    float duck_k;                     /* the band cut now: 0 none, 1 - 10^(BLEND_DUCK_DB/20) full */
    float boost_max;                  /* dB; the engine lowers it in speaker mode (more voice = more feedback) */
} blend_t;

void  blend_init(blend_t *b, float sr);
/* One block. voice_ms: the dry voice's mean square (0 when the mic is muted);
 * voiced: the pitch tracker hears a note; tl/tr: the music, ducked in place
 * when on. Returns the gain for the voice (linear; 1 when off). */
float blend_process(blend_t *b, int on, float voice_ms, int voiced, float *tl, float *tr, int n);
float blend_duck_db(const blend_t *b);

#endif
