/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Pass the mic: two singers, one microphone, taking the verses in turn.
 *
 * A duel is no more than a singer called "Ann vs Zoe", so the queue, the phones and the TV carry it like
 * any other name. Who sings when comes from the words: the lines as they are coloured in, cut into verses
 * where the song leaves time to hand the mic over.
 */
#ifndef TINYKARAOKE_DUEL_H
#define TINYKARAOKE_DUEL_H

#include <stdint.h>

#define DUEL_SEP     " vs "
#define DUEL_NAME    32               /* one singer's name, bytes with the NUL */
#define DUEL_WHO     68               /* both, and the separator */
#define DUEL_LINES   512              /* sung lines looked at per song */
#define DUEL_TURNS   32               /* mic swaps per song, at most */
#define KAR_BREAKS   24               /* long gaps in the singing per song, at most (kar_breaks) */
#define KAR_BREAK_MS 8000u

/* the two names (DUEL_NAME bytes each, either may be NULL); 0 if who is one singer */
int duel_names(const char *who, char *a, char *b);
/* Worker. The n lines are sung from a[i] to b[i] (ms, in order). Writes when the mic changes hands to
 * t[0..return): the first singer has everything before t[0], the second up to t[1], and so on. */
int duel_turns(const uint32_t *a, const uint32_t *b, int n, uint32_t *t);
/* whose turn at ms: 0 or 1. *next = when it ends, 0 = not any more (may be NULL) */
int duel_side(const uint32_t *t, int n, uint32_t ms, uint32_t *next);

#endif
