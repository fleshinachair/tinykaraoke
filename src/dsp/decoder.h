/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * One way to read a song's audio, whatever it is: MP3, Ogg Vorbis, WAV or FLAC, or a MIDI file played
 * through the soundfont (midisynth.h): found by the file's first bytes, not its name. Decodes from
 * memory to interleaved int16, mono or stereo.
 * WORKER THREAD ONLY: opening and reading allocate.
 */
#ifndef TINYKARAOKE_DECODER_H
#define TINYKARAOKE_DECODER_H

#include <stddef.h>
#include <stdint.h>

enum { KAR_DEC_MP3 = 0, KAR_DEC_OGG, KAR_DEC_WAV, KAR_DEC_FLAC, KAR_DEC_MIDI };

typedef struct {
    int      kind;
    int      channels;      /* 1 or 2 (more are mixed down by the decoder or refused) */
    int      rate;          /* Hz */
    uint64_t frames;        /* total frames per channel, or 0 if the file doesn't say */
    void    *h;             /* the library's decoder */
} kar_dec;

/* Which decoder a file wants, from its first bytes (anything unrecognised is taken for MP3). */
int  kar_dec_sniff(const uint8_t *buf, size_t len);
/* Open the audio in buf (which must stay alive until kar_dec_close). Returns 1, or 0 with d zeroed. */
int  kar_dec_open(kar_dec *d, const uint8_t *buf, size_t len);
/* Read up to n frames (n * channels samples) into out; returns the frames read, 0 at the end. */
uint64_t kar_dec_read(kar_dec *d, uint64_t n, int16_t *out);
/* A MIDI file's melody channels (a bit each, not the drums) played apart: then kar_dec_read_mel gives it too. Right after
 * kar_dec_open. Returns 1, or 0 (not MIDI, or no room: it plays as before). */
int  kar_dec_melody(kar_dec *d, uint16_t channels);
/* kar_dec_read, and the melody alone (as loud as it is in out) into mel, n frames of stereo room */
uint64_t kar_dec_read_mel(kar_dec *d, uint64_t n, int16_t *out, int16_t *mel);
void kar_dec_close(kar_dec *d);

#endif
