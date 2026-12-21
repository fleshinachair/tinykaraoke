/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * The tune a song asks for, note by note, and how well it is sung.
 *
 * UltraStar charts say it outright. A MIDI karaoke file usually plays it on one of its channels: the
 * one whose notes start with the lyrics' syllables. A CD+G disc has none (n = 0).
 *
 * Making the list allocates (worker). kn_feed does not (audio thread).
 */
#ifndef TINYKARAOKE_NOTES_H
#define TINYKARAOKE_NOTES_H

#include <stdint.h>

#include "midikar.h"
#include "ustar.h"

typedef struct {
    uint32_t t0, t1;            /* ms from the start of the audio; in order, never overlapping */
    int16_t  pitch;             /* semitones, 0 = C4: only its place in the octave is scored */
    uint8_t  kind;              /* USN_* */
} kar_note;

kar_note *kn_from_ustar(const ustar_song *u, int *n);
/* The channel carrying the tune, found by its notes starting with the syllables. NULL if none does. *mel_mask (may be NULL)
 * gets that channel's bit, and those of any channel that plays the same notes again (a brass section over the trumpet). */
kar_note *kn_from_midi(const mk_song *m, int *n, uint16_t *mel_mask);
/* [[t0,t1,pitch,kind],..] for the TV page, malloc'd */
char     *kn_json(const kar_note *a, int n);

/* How far off still counts, semitones: any octave will do. As UltraStar games: 2, 1 or 0 whole notes, rounded. */
enum { KN_EASY = 0, KN_MEDIUM, KN_HARD, KN_LEVELS };
extern const char *const kn_level_names[KN_LEVELS];
extern const float kn_level_st[KN_LEVELS];

#define KN_FULL   0.75f         /* a note held in tune this much of its length is a whole one (consonants, breaths) */
#define KN_MIN_S  5.0f          /* less of the tune than this gone by: nothing to say yet */

typedef struct {
    int      i;                 /* the note at or after the playhead */
    int      skip;              /* joined in its middle: it doesn't count */
    uint32_t last;              /* the playhead at the last feed */
    int      on;                /* fed before */
    float    hit;               /* seconds of note i sung right so far */
    float    got, all;          /* note seconds sung and asked for, golden ones twice */
    int      hitting;           /* right now */
} kn_acc;

/* One block: dt seconds at playhead t (ms), sung = the voice's pitch (MIDI number) less the song's key shift. */
void kn_feed(kn_acc *a, const kar_note *notes, int n, uint32_t t, float dt, int singing, int voiced, float sung, float tol);
/* 0-100, -1 when less than min_s of the tune has gone by */
int  kn_score(const kn_acc *a, float min_s);
/* sung, less whole octaves, as near to pitch (0 = C4) as it gets: the semitones between, -6..6 */
float kn_off(float sung, int pitch);

#endif
