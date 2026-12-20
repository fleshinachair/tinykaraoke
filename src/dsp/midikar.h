/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * MIDI karaoke (.kar, or a .mid with lyrics): a Standard MIDI File whose Lyric (or, in .kar files,
 * Text) events carry the syllables, timed with the music. mk_parse() turns one into
 *   - the channel events in milliseconds (for the synth, midisynth.c), and
 *   - the lyrics as a ustar_song (one "note" per syllable), so ustar_make_cdg() draws the lyric
 *     screens exactly as it does for UltraStar charts.
 * WORKER THREAD ONLY (allocates).
 */
#ifndef TINYKARAOKE_MIDIKAR_H
#define TINYKARAOKE_MIDIKAR_H

#include <stddef.h>
#include <stdint.h>

#include "ustar.h"

#define MK_MAX_FILE (4u << 20)
#define MK_MAX_EVENTS 600000

enum { MK_NOTE_OFF = 0, MK_NOTE_ON = 1, MK_PROGRAM = 2, MK_CONTROL = 3, MK_BEND = 4 };

typedef struct {
    uint32_t t_ms;
    uint8_t  kind, ch, a, b;    /* note/key + velocity; program; controller + value; bend lsb + msb */
} mk_ev;

typedef struct {
    mk_ev      *ev;             /* in time order (at one time: controls, then note offs, then note ons) */
    int         n_ev;
    uint32_t    dur_ms;         /* the last note's end, plus a tail for the reverb */
    ustar_song *lyrics;         /* NULL if the file has none */
    char        names[64][64];  /* the names of tracks without notes: often the title and the credits */
} mk_song;

/* 1 if the bytes start like a Standard MIDI File. */
int      mk_is_midi(const uint8_t *buf, size_t len);
/* Parse a whole file. NULL with err set if it can't be used. A file without lyrics still parses
 * (lyrics == NULL): the caller decides. */
mk_song *mk_parse(const uint8_t *buf, size_t len, char *err, int errlen);
void     mk_free(mk_song *m);
/* The lyrics' title and artist put right: a template's placeholders ("song title") and credits ("Kar by ...") are no
 * names, "Artist - Title" on one line is both, and without a title the track name the file name starts with is one
 * ("Hello Goodbye" for hello_goodbye_gr_kar). Either may still be empty. stem: the file's name, no folder or ending. */
void     mk_name(mk_song *m, const char *stem);

#endif
