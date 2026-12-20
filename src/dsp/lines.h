/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * The score line by line: how well each line went, the bonus for good ones, and the stars.
 *
 * kl_feed is for the audio thread (no allocation); it watches the totals the score is made of (kl_sum) and judges
 * a line by how much they grew while it was sung.
 */
#ifndef TINYKARAOKE_LINES_H
#define TINYKARAOKE_LINES_H

#include <stdint.h>

#define KL_GOOD    75               /* a good line, 0-100 ("Great!") */
#define KL_PERFECT 90
#define KL_RUN     3                /* this many good ones in a row: each then counts whole for the bonus */
#define KL_BONUS   0.25f            /* at most this much of what the score is short of 100 */
#define KL_STARS   5

/* the running totals of one singer, seconds (notes.h's kn_acc and engine.h's kar_score_acc) */
typedef struct { float got, all, voiced, tune, words, sung; } kl_sum;

/* where in the lines the song is */
typedef struct {
    int      i, on, open, skip;
    int      side, judged;          /* who sings line i; who sang the last one judged */
    uint32_t last;
    float    done_ms;               /* the lines before i, added up */
    kl_sum   at;                    /* the totals when line i began */
} kl_walk;

/* one singer's lines so far */
typedef struct { int lines, run; float earned; } kl_acc;

/* Joins the scraps of a disc's lines (a line cut up by its pauses) into pieces worth judging; a, b -> out, ms. Returns how many. */
int   kl_merge(const uint32_t *a, const uint32_t *b, int n, uint32_t (*out)[2]);
float kl_length(const uint32_t (*ln)[2], int n);                  /* all the lines, ms */

/* One block at playhead t (ms). side: whose turn it is; sum, acc: both singers'. notes: the song is scored on its notes,
 * else by the key, where a share `luck` of any singing at all is in tune. Returns the line just judged, 0-100 (the
 * singer: w->judged), or -1. A line joined partway or without anything to sing isn't judged. */
int   kl_feed(kl_walk *w, const uint32_t (*ln)[2], int n, uint32_t t, int side, const kl_sum sum[2], int notes, float luck, kl_acc acc[2]);
/* how much of the singing is behind us, 0..1 */
float kl_progress(const kl_walk *w, const uint32_t (*ln)[2], int n, float length);

/* points on top of a score for its good lines: never less than 0, never past 100 */
int   kl_bonus(const kl_acc *a, int score);
/* a score in stars, 0-5, in tenths: the whole ones are what it has, the rest how far the next one is filled */
int   kl_stars10(float score);

#endif
