/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Song key finder. kf_new / kf_push / kf_finish / kf_free: WORKER THREAD ONLY
 * (they allocate). kf_key_at and kf_name are safe anywhere.
 *
 * The music is mixed to mono, filtered and taken down to ~11 kHz, and every
 * ~0.19 s a 4096-point spectrum is read: its peaks between 80 Hz and 2 kHz,
 * placed to 10 cents, make a pitch-class profile (chroma) for each 2 s of song.
 * The track's tuning (how far it sits from A440) comes from all the peaks
 * together, and the profiles are folded to 12 notes around it.
 *
 * Keys are scored by correlating the chroma with the Krumhansl-Kessler key
 * profiles. The song is cut into sections by a best path through the 12 note
 * sets (a key change costs KF_SWITCH), then sections that are too short, or
 * whose keys don't each fit their own section clearly better than the other's,
 * are merged. A section whose best key doesn't stand out gets no key (-1):
 * the autotune stays chromatic there.
 *
 * Keys: 0..11 = C..B major, 12..23 = C..B minor, -1 = no clear key. A major
 * key and its relative minor have the same notes, so the autotune snaps alike.
 *
 * Chords come from the same spectra, one every ~0.19 s: the peaks' chroma
 * (and a bass chroma from 40-220 Hz) fit to the 24 major and minor triads,
 * chords in the section's key a little preferred, the bass note naming the
 * root; a best path through them (a change costs KC_SWITCH) makes the chord
 * timeline. A stretch that fits no triad well is no chord (-1). Chords use
 * the key numbering: 0..11 major, 12..23 minor.
 *
 * Tempo: an onset curve (spectral flux of a 256-point spectrum every ~12 ms),
 * its autocorrelation over the whole song, beats of 60-200 BPM weighed
 * toward 120 and refined over four beats. A curve without a clear beat
 * gives 0 (unknown).
 */
#ifndef TINYKARAOKE_KEYFIND_H
#define TINYKARAOKE_KEYFIND_H

#include <stdint.h>

#include "midikar.h"

#define KF_SEGS 8
#define KF_CHORDS_MAX 2000            /* chord changes kept per song (~30 min at one a second) */

typedef struct { uint32_t ms; int8_t key; } key_seg;            /* from ms into the song on */
typedef struct { int n; int8_t main; key_seg seg[KF_SEGS]; float bpm; } key_map;   /* main: the longest section's key; bpm 0 unknown */

typedef struct { uint32_t ms; int8_t chord; } chord_seg;       /* from ms on; -1 no chord */

typedef struct {                      /* what the finder saw (tests, tuning) */
    float tuning_cents;               /* the track against A440 */
    float r, margin;                  /* the main key's fit, and its lead over the best other note set */
    float beat;                       /* the tempo's beat strength (autocorrelation over the curve's energy) */
    int   windows;                    /* 2 s windows with music */
} kf_info;

typedef struct keyfind keyfind_t;

keyfind_t *kf_new(int sample_rate);
void kf_push(keyfind_t *f, const int16_t *pcm, int frames, int channels);   /* interleaved */
void kf_finish(keyfind_t *f, key_map *m, kf_info *info);                     /* info may be NULL */
/* instead of kf_push: a MIDI file's notes (not drums), same results by kf_finish; bpm is the file's tempo (0 unknown).
 * Returns 0, or -1 (no notes, out of memory). */
int  kf_push_notes(keyfind_t *f, const mk_ev *ev, int n_ev, uint32_t dur_ms, float bpm);
/* after kf_finish: the chord timeline (owned by f, gone with kf_free). Returns the count. */
int  kf_chords(const keyfind_t *f, const chord_seg **out);
/* after kf_finish: the tempo in BPM, 0 unknown */
float kf_tempo(const keyfind_t *f);
void kf_free(keyfind_t *f);

int  kf_key_at(const key_map *m, uint32_t ms);
/* the chord at ms; *hint (may be NULL) is a cursor kept between calls, so playing on costs nothing */
int  kf_chord_at(const chord_seg *c, int n, uint32_t ms, int *hint);
/* the triad's notes contain pitch class pc (0 = C) */
int  kf_chord_has(int chord, int pc);
const char *kf_name(int key);         /* "C", "F#m", "Bb", ...; "" for -1 */

/* tests: the fit (Pearson r) of a 12-note chroma with a key */
float kf_score(const float chroma[12], int key);

#endif
