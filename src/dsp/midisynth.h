/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Plays a parsed MIDI song (midikar.h) through a SoundFont (TinySoundFont) into 44.1 kHz stereo
 * int16, a block at a time. WORKER THREAD ONLY: loading and rendering allocate and take time.
 * One General MIDI soundfont plays every channel (a program number picks the instrument in it).
 * In an .sf3 each sample is packed: it is unpacked by the first note that plays it, and stays so.
 */
#ifndef TINYKARAOKE_MIDISYNTH_H
#define TINYKARAOKE_MIDISYNTH_H

#include <stdint.h>

#include "midikar.h"

typedef struct ms_synth ms_synth;

/* the soundfont in the package (scripts/get_soundfont.sh), used when there is no soundfont.sf2 */
#define MS_BUNDLED "FluidR3Mono_GM.sf3"

/* Where to look for the soundfont (a General MIDI .sf2 or .sf3), in order. */
void      ms_set_paths(const char *const *paths, int n);
/* The first of those that exists, or NULL. */
const char *ms_find(void);
/* A synth on the first soundfont that can be read, or NULL. It stays loaded for the next song (about the
 * file's size in RAM, and what has been unpacked), until ms_unload or until another file takes its place. */
ms_synth *ms_open(int rate);
void      ms_free(ms_synth *s);
/* Let the soundfont go, if no synth is open. */
void      ms_unload(void);
/* How many of the loaded .sf3's samples have been unpacked (0 for an .sf2). */
int       ms_unpacked(void);
/* Begin a song: all state reset. The song must outlive the playing. */
void      ms_start(ms_synth *s, const mk_song *m);
/* Up to `frames` more stereo frames into out; returns how many (fewer at the end, then 0). */
int       ms_render(ms_synth *s, int16_t *out, int frames);
/* The same, and the melody channels alone (ms_split; mel may be NULL) into mel, as loud as it is in out:
 * out - mel is the song without it (to an int16 step). */
int       ms_render_mel(ms_synth *s, int16_t *out, int16_t *mel, int frames);
/* Mute a MIDI channel (0-15): the vocal melody, for instance. */
void      ms_mute(ms_synth *s, int channel, int muted);
/* Play these channels (a bit each, not the drums) on a synth of their own, so ms_render_mel can give it apart. Before ms_start.
 * Returns 1, or 0 (then it plays as before). */
int       ms_split(ms_synth *s, uint16_t channels);

#endif
