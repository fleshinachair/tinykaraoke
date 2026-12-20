/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * LRC lyrics: a .lrc text beside (or in a .zip with) an ordinary audio file of the same name.
 *
 *   [ar:Artist] [ti:Title] [offset:+250]        <- offset: ms the words come sooner
 *   [00:12.50]A line of the song                 <- sung from here to the next time
 *   [00:20.00][01:40.00]One sung twice
 *   [00:24.00]                                   <- nothing sung from here
 *   [00:30.00]<00:30.00>Word <00:30.40>by <00:30.80>word
 *
 * WORKER THREAD ONLY (allocates). It becomes a ustar_song without a tune (its notes are words, all USN_FREE), so the
 * CD+G, the count-in and the pads are made as for UltraStar. Most files only time whole lines: how long a line takes
 * and where its words fall are then guesses, and `whole` is set.
 */
#ifndef TINYKARAOKE_LRC_H
#define TINYKARAOKE_LRC_H

#include "ustar.h"

#define LRC_MAX_FILE (1u << 20)

/* stem: the file's name without extension, "Artist - Title" when the text doesn't say. NULL with err set if it holds no timed line. */
ustar_song *lrc_parse(const uint8_t *buf, size_t len, const char *stem, char *err, int errlen);
/* 1 if there is at least one timed line with words */
int lrc_is(const uint8_t *buf, size_t len);

#endif
