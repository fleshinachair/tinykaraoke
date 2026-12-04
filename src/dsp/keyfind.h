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
 */
#ifndef TINYKARAOKE_KEYFIND_H
#define TINYKARAOKE_KEYFIND_H

#include <stdint.h>

#define KF_SEGS 8

typedef struct { uint32_t ms; int8_t key; } key_seg;            /* from ms into the song on */
typedef struct { int n; int8_t main; key_seg seg[KF_SEGS]; } key_map;   /* main: the longest section's key */

typedef struct {                      /* what the finder saw (tests, tuning) */
    float tuning_cents;               /* the track against A440 */
    float r, margin;                  /* the main key's fit, and its lead over the best other note set */
    int   windows;                    /* 2 s windows with music */
} kf_info;

typedef struct keyfind keyfind_t;

keyfind_t *kf_new(int sample_rate);
void kf_push(keyfind_t *f, const int16_t *pcm, int frames, int channels);   /* interleaved */
void kf_finish(keyfind_t *f, key_map *m, kf_info *info);                     /* info may be NULL */
void kf_free(keyfind_t *f);

int  kf_key_at(const key_map *m, uint32_t ms);
const char *kf_name(int key);         /* "C", "F#m", "Bb", ...; "" for -1 */

/* tests: the fit (Pearson r) of a 12-note chroma with a key */
float kf_score(const float chroma[12], int key);

#endif
