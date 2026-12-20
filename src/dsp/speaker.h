/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Speaker mode: keeps the mic from howling when the voice comes out of
 * loudspeakers instead of headphones. Audio thread, fixed-size state, no
 * allocation. Four parts, as on a karaoke machine:
 *
 *   GATE      on the mic input: between phrases the mic drops 18 dB, so the
 *             room can't ring up through the compressor's make-up gain.
 *   NOTCHES   a feedback suppressor on the vocal bus. Every 512 samples a
 *             1024-point spectrum looks for the signature of feedback: one
 *             tone standing 20 dB above everything else (a voice always has
 *             harmonics near its loudest one), steady for ~90 ms. A narrow cut
 *             goes on that frequency, and deeper if it keeps ringing. Up to 8;
 *             one that hasn't rung for 2 minutes is released.
 *   SHIFT     the vocal bus is moved up SPK_SHIFT_HZ (single-sideband, via an
 *             IIR Hilbert pair): each trip round the loop lands somewhere
 *             else, so a room resonance can't build up in place.
 *   (vocal.c) a higher low cut, half the compressor make-up, less reverb and
 *             echo feedback when vocal_params.speaker is set.
 *
 * WATCH     with speaker mode OFF the same analysis still listens to the vocal
 *             bus (spk_watch), without touching the sound. A lone tone that is
 *             both steady for ~0.35 s and either climbing 9 dB or already very
 *             hot (a held "ooh" does neither) counts as a warning, at most one
 *             every 20 s, so the UI can say "turn speaker mode on".
 *
 * A low voice's "ee" or "oo" is nearly all 2nd harmonic, as lonely as a howl. So
 * a tone at 2 or 3 times the tracked pitch (voice_hz) is the voice: a howl that
 * low is tracked as the pitch itself.
 *
 * It can't fix a mic held in front of the speaker: that loop is louder than
 * any of this can take out.
 */
#ifndef TINYKARAOKE_SPEAKER_H
#define TINYKARAOKE_SPEAKER_H

#include <stdint.h>
#include "kar_util.h"

#define SPK_FFT       1024
#define SPK_HOP       512
#define SPK_NOTCHES   8
#define SPK_SHIFT_HZ  3.0f

typedef struct {
    float freq;                 /* Hz; 0 = free */
    float depth_db;             /* target cut (negative) */
    float cur_db;               /* where the filter is now (glides to depth_db) */
    float set_db, set_freq;     /* what the coefficients were built for */
    uint32_t last_hit;          /* analysis frame of the last detection */
    kar_biquad bq[2];           /* left, right */
} spk_notch;

typedef struct {
    float sr;
    int   on;
    float voice_hz;             /* the sung pitch, set by the caller before each block (0 = none tracked) */

    /* gate */
    float gate_env, gate_g;
    int   gate_hold;

    /* analysis */
    float ring[SPK_FFT];
    int   ring_w, hop_left;
    float win[SPK_FFT];
    float tw_c[SPK_FFT / 2], tw_s[SPK_FFT / 2];
    uint16_t rev[SPK_FFT];
    float re[SPK_FFT], im[SPK_FFT];
    uint32_t frame;
    float cand_hz, cand_db;
    int   cand_n;

    /* watch (speaker mode off) */
    int   w_n;
    float w_hz, w_db, w_db0;
    uint32_t w_last;            /* frame of the last warning */
    uint32_t warns;             /* warnings since start (for the UI) */

    spk_notch notch[SPK_NOTCHES];
    uint32_t catches;           /* howls caught since speaker mode went on (for the UI) */

    /* frequency shifter */
    float ap[2][2][4][4];       /* channel, path, section, {x1, x2, y1, y2} */
    float q_delay[2];
    float osc_c, osc_s, rot_c, rot_s;
} spk_t;

void spk_init(spk_t *s, float sample_rate);
/* Turning it on starts clean (no notches, gate open). */
void spk_set(spk_t *s, int on);
/* Gate the mic in place. `gain` is the mic gain the vocal chain will apply. */
void spk_gate(spk_t *s, float *mic, int n, float gain);
/* Notches, howl detection and the frequency shift on the vocal bus, in place. */
void spk_process(spk_t *s, float *l, float *r, int n);
int  spk_notches(const spk_t *s);
/* Speaker mode off: listen only (the signal is not touched). Counts s->warns. */
void spk_watch(spk_t *s, const float *l, const float *r, int n);

/* exposed for tests: the analysis of the last SPK_FFT samples, as spk_process
 * runs it. Returns 1 and the frequency if it looks like feedback. */
int  spk_analyse(spk_t *s, float *hz, float *level_db);

#endif
