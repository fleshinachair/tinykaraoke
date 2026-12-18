/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * An UltraStar song as a CD+G stream, drawn the way karaoke discs do: a title card, then lines
 * of outlined white text on four rotating slots, each syllable wiped yellow as it is sung.
 * The lyrics screens, the count-in, the pads and the score's words all read CD+G, so a song in
 * this form works with all of them unchanged. WORKER THREAD ONLY (allocates).
 *
 * A C port of tools/ustar2mp3g.py (which tests/ checks against); the glyphs are in ustar_font.h.
 */
#ifndef TINYKARAOKE_USTAR_CDG_H
#define TINYKARAOKE_USTAR_CDG_H

#include <stddef.h>
#include <stdint.h>
#include "ustar.h"

/* A malloc'd CD+G stream (300 packets of 24 bytes per second), or NULL if out of memory. */
uint8_t *ustar_make_cdg(const ustar_song *u, size_t *len);

/* UTF-8 to plain ASCII for the font: accents dropped, quotes and dashes straightened, anything
 * else '?'. Always terminated. */
void ustar_fold_ascii(const char *in, char *out, size_t cap);

#endif
