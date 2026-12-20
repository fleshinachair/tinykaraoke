/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * UltraStar songs: a .txt (header, then one line per sung syllable) next to an audio file.
 *
 *   #TITLE:Tiny Song   #ARTIST:Demo   #MP3:tiny-song.ogg   #BPM:120   #GAP:3000
 *   : 0 3 60 Turn       <- kind, start beat, length in beats, pitch (semitones, 0 = C4), syllable
 *   - 24                <- end of a lyric line
 *   E
 *
 * WORKER THREAD ONLY (allocates). A song becomes a CD+G stream (ustar_cdg.c) so the lyrics screens,
 * the count-in and the pads work as they do for MP3+G, and keeps its notes for scoring by pitch.
 */
#ifndef TINYKARAOKE_USTAR_H
#define TINYKARAOKE_USTAR_H

#include <stddef.h>
#include <stdint.h>

#define USTAR_MAX_NOTES 20000
#define USTAR_MAX_FILE  (1u << 20)

enum { USN_NORMAL = 0, USN_GOLDEN = 1, USN_FREE = 2, USN_RAP = 3 };

typedef struct {
    uint32_t t0, t1;            /* ms from the start of the audio */
    int16_t  pitch;             /* semitones, 0 = C4 */
    uint8_t  kind;              /* USN_* */
    uint16_t line;              /* index of its lyric line */
    uint32_t text;              /* offset of the syllable in ustar.pool */
} ustar_note;

/* The header's fields, enough to list a song and find its audio. */
typedef struct {
    char title[96], artist[96];
    char audio[200];            /* #AUDIO, else #MP3 */
    char instrumental[200];     /* #INSTRUMENTAL: the backing track without vocals, preferred when present */
} ustar_hdr;

typedef struct {
    ustar_hdr hdr;
    double   bpm;               /* as in the file (UltraStar beats are quarter-beats of it) */
    uint32_t gap_ms;
    int      n_notes, n_lines;
    ustar_note *notes;
    uint32_t *line_first;       /* n_lines + 1 entries: first note of each line, then n_notes */
    char     *pool;             /* the syllables, UTF-8, NUL-terminated one after another */
    int      duet;              /* the second singer's part was left out */
    int      whole;             /* the words' times are guesses: only the lines' are known (lrc.h) */
} ustar_song;

/* 1 if the text looks like an UltraStar file; fills h (first KB of the header is enough). */
int  ustar_header(const uint8_t *buf, size_t len, ustar_hdr *h);
/* Parse a whole file. NULL with err set if it can't be used. */
ustar_song *ustar_parse(const uint8_t *buf, size_t len, char *err, int errlen);
void ustar_free(ustar_song *u);
/* A malloc'd, NUL-ended UTF-8 copy of text in any of the usual encodings (UTF-8, else Windows-1252). */
char *ustar_utf8(const uint8_t *buf, size_t len);
static inline const char *ustar_text(const ustar_song *u, const ustar_note *n) { return u->pool + n->text; }
/* The note being sung at t ms, or -1. No allocation: fine on the audio thread. */
int  ustar_note_at(const ustar_song *u, uint32_t t);

#endif
