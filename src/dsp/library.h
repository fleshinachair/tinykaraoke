/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Song library and song files. WORKER THREAD ONLY: everything here does file
 * I/O and allocates.
 *
 * A song is an MP3+G .zip (an .mp3 and a .cdg inside), a loose .mp3 with a .cdg of the
 * same name beside it (extension case ignored; the audio may be .ogg, .flac or .wav too, and the lyrics a
 * timed .lrc: lrc.h), or an UltraStar .txt with the audio it names
 * (MP3, Ogg, WAV or FLAC) beside it, loose or in a .zip. UltraStar songs get their CD+G made
 * for them (ustar_cdg.c). A MIDI karaoke file (.kar, or a .mid with lyrics; loose or in a .zip) is a
 * song too: it is played through a soundfont (midisynth.h) and its lyrics drawn the same way.
 * Folders are scanned up to KAR_SCAN_DEPTH levels deep.
 */
#ifndef TINYKARAOKE_LIBRARY_H
#define TINYKARAOKE_LIBRARY_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#include "notes.h"

#define KAR_NAME_MAX   128
#define KAR_PATH_MAX   400
#define KAR_SCAN_DEPTH 3
#define KAR_MAX_SONGS  20000
#define KAR_MAX_FILE   (64u << 20)   /* largest song file we read (64 MB) */
#define KAR_LIST_MAX   49152         /* bytes of song names offered to the Remote UI (64 KB param buffer) */

enum { KAR_KIND_ZIP = 0, KAR_KIND_LOOSE = 1, KAR_KIND_USTAR = 2, KAR_KIND_MIDI = 3 };

typedef struct {
    char    name[KAR_NAME_MAX];      /* file name without extension: usually "Artist - Title" */
    char    path[KAR_PATH_MAX];      /* .zip, the audio of a loose pair, or an UltraStar .txt */
    char    cdg_path[KAR_PATH_MAX];  /* loose pairs: the .cdg or .lrc; UltraStar: its audio file */
    uint8_t kind;
    uint64_t id;                     /* path and size hashed: names the song to the phones, across rescans and restarts */
    uint32_t bytes;                  /* the .zip's (or the .mp3's; UltraStar: .txt + audio) size: a changed file is a new song */
} kar_entry;

#define KAR_KEY_UNKNOWN (-2)         /* kar_library.keys: not found yet; -1 no clear key; 0..23 (keyfind.h) */

typedef struct {
    int        count;
    int        skipped_midi;         /* MIDI files without lyrics */
    int        skipped_mp3;          /* loose audio files with neither a .cdg, a .lrc nor an UltraStar chart */
    kar_entry *e;
    char      *list;                 /* names as JSON-string content joined by an escaped newline, built at scan time */
    int        list_len;
    _Atomic signed char *keys;       /* each song's key, filled in by the worker as it finds them (RT reads) */
} kar_library;

/* What a song is sorted by: its name without a disc code ("VSPH01-101 - ", only when an artist and a title follow it,
 * so "UB40 - Kingston Town" keeps its own) and without a leading "The ". Points into name. */
const char *kar_sort_name(const char *name);
/* Tidy a song's name in place ("Artist - Title"): a leading "Artist:" / "Title:" label on a part goes, and so does a year in
 * brackets at the end ("Hello(2015)", "Hello [1999]": 1900-2099 only). Nothing else is touched. */
void kar_tidy_name(char *name);
/* The first song of the next (dir > 0) letter after song i, or of i's own letter, then the one before (dir < 0).
 * i itself at either end. A binary search: fine on the audio thread. */
int kar_letter_jump(const kar_library *lib, int i, int dir);
/* Scan the given folders (missing ones are skipped). Returns a new library, sorted by kar_sort_name. */
kar_library *kar_library_scan(const char *const *dirs, int ndirs);
void         kar_library_free(kar_library *lib);

/* Read a song's audio (whatever format: kar_dec sniffs it) and its CD+G into heap buffers (free
 * with free()). Returns 0, or -1 with err set. */
int kar_song_files(const kar_entry *e, uint8_t **mp3, size_t *mp3_len,
                   uint8_t **cdg, size_t *cdg_len, char *err, int errlen);

/* What a song has when its lyrics are text (UltraStar, MIDI karaoke, .lrc), malloc'd; nothing for a .cdg's pictures. */
typedef struct {
    char     *words;            /* JSON, [[t0,t1,[[t0,t1,"syl"],..]],..] in ms, a line each */
    kar_note *notes;            /* the tune (notes.h); NULL if a MIDI file's can't be told */
    int       n_notes;
    uint32_t (*lines)[2];       /* when each line is sung, ms: from, to */
    int       n_lines;
    uint16_t  melody_mask;      /* a MIDI file's channels that play the tune (a bit each), else 0 */
} kar_extra;
void kar_extra_free(kar_extra *x);
/* The same, and those (x may be NULL; left empty when it fails) */
int kar_song_files_words(const kar_entry *e, uint8_t **mp3, size_t *mp3_len, uint8_t **cdg, size_t *cdg_len,
                         kar_extra *x, char *err, int errlen);

/* Escape s as the inside of a JSON string. Returns the length written (always terminated),
 * or -1 if cap is too small. No allocation: safe on the audio thread. */
int kar_json_escape(char *out, int cap, const char *s);

/* helpers, exposed for tests */
int kar_strcasecmp(const char *a, const char *b);
int kar_has_ext(const char *name, const char *ext);   /* ext with dot, any case */
int kar_read_file(const char *path, uint8_t **data, size_t *len, size_t max);

#endif
