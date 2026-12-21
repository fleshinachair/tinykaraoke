/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * TinyKaraoke engine: everything except the Schwung ABI (plugin.c).
 *
 * THREADS
 *   Audio thread ("RT"): kar_render, kar_set_param, kar_get_param. No
 *   allocation, locks, I/O or unbounded work. These are the only calls the
 *   host makes after create.
 *   Worker thread: scans the song folders, reads and unpacks songs, decodes
 *   the MP3 (dr_mp3) and resamples it to 44.1 kHz into a PCM buffer.
 *
 * HAND-OFF (lock-free)
 *   RT -> worker: a single-producer ring of commands (play_song/cue, rescan).
 *   worker -> RT: the current song and the library are published as atomic
 *   pointers. Every RT entry point first picks up the published pointers
 *   (rt_sync) and counts itself done at its end (rt_calls). A replaced
 *   pointer is freed by the worker only once rt_calls has moved past the
 *   value it read after publishing, so no RT call can still hold it.
 *   A song is published as soon as its buffer exists; frames_ready grows as
 *   the decode runs, so playback starts after the first second or so.
 */
#ifndef TINYKARAOKE_ENGINE_H
#define TINYKARAOKE_ENGINE_H

#include <stdatomic.h>
#include <stdint.h>

#include "duel.h"
#include "keyfind.h"
#include "library.h"
#include "lines.h"
#include "link.h"
#include "limiter.h"
#include "vocal.h"

#define KAR_SR          44100
#define KAR_MAX_BLOCK   512
#define KAR_CMD_RING    64
#define KAR_DIRS        2
#define KAR_PRESETS     8
#define KAR_MIN_START   (KAR_SR / 2)   /* frames decoded before an autoplay starts */
#define KAR_QUEUE_MAX   32             /* songs waiting their turn */
#define KAR_QUEUE_GAP_S 10             /* after a song ends, before the next queued one starts */
#define KAR_WATCH_S     5              /* "watch": meters.txt is kept up to date this long */
#define KAR_METER_MS    100            /* and rewritten this often */
#define KAR_METER_BYTES 96

#define KAR_BESTS (1 + KN_LEVELS)      /* best scores kept: a song without notes, then one a level */
typedef struct kar_song {
    int16_t *pcm;                      /* stereo interleaved, 44.1 kHz */
    int16_t *mel;                      /* a MIDI song's tune alone, laid out as pcm (pcm - mel: the song without it), or NULL */
    uint32_t cap;                      /* frames allocated */
    _Atomic uint32_t frames_ready;     /* decoded so far (release-stored by the worker) */
    _Atomic uint32_t frames_total;     /* estimate until done, then exact */
    _Atomic int done;
    uint8_t *cdg;
    uint32_t cdg_len;
    _Atomic int lib_index;             /* place in the library; the worker moves it after a rescan, -1 gone */
    int  autoplay;
    int  src_rate, src_channels;
    char name[KAR_NAME_MAX];
    char path[KAR_PATH_MAX];           /* which library entry this is */
    uint32_t bytes;                    /* its file size (the key cache's check) */
    uint64_t id;                       /* kar_entry.id */
    uint32_t gen;                      /* load number: tells two songs at one address apart */
    key_map keymap;                    /* the song's keys: valid once key_ready (release-stored by the worker) */
    chord_seg *chords;                 /* and its chords (n_chords, may be 0): also valid once key_ready */
    int  n_chords;
    _Atomic int key_ready;
    kar_note *notes;                   /* the tune, when the file has it (notes.h) */
    int  n_notes;
    uint32_t turns[DUEL_TURNS];        /* where a duel passes the mic, ms: valid once turns_ready (the worker's) */
    int  n_turns;
    uint32_t breaks[KAR_BREAKS][2];    /* and the long gaps in the singing, ms (from, to): valid with the turns */
    int  n_breaks;
    _Atomic int turns_ready;
    uint32_t lines[DUEL_LINES][2];     /* the sung lines, ms (from, to), each judged (lines.h): valid once lines_ready */
    int  n_lines;
    float lines_ms;                    /* their lengths added up */
    _Atomic int lines_ready;
    int  best[KAR_BESTS];              /* its best scores (-1 none): set by the worker before publishing, then RT's */
    int  vocut;                        /* the Vocal cut saved for it, percent (-1 none): the worker's, read by RT when it takes the song */
} kar_song;

typedef struct {
    const char *name;
    float polish, tune;
    int   harmony;
    float formant;                    /* the Formant knob's value, -1..1 */
    float echo, reverb;
    float shift_st, formant_st, follow_st, tight;
    float echo_ms_l, echo_ms_r, echo_fb;
    int   vocoder;
} kar_preset;

extern const kar_preset kar_presets[KAR_PRESETS];
extern const char *const kar_harmony_names[KAR_HARM_COUNT];

enum { KAR_CMD_NONE = 0, KAR_CMD_RESCAN, KAR_CMD_LOAD, KAR_CMD_SCORE, KAR_CMD_VOCUT };

typedef struct { int op; int arg; int flag; } kar_cmd;

typedef struct { _Atomic uint32_t seq; char msg[96]; int loading; } kar_status;

typedef struct kar kar_t;

/* create: module_dir holds songs/ ; extra_dir is scanned too (may be NULL).
 * start_thread 0 = no worker thread: the caller drives kar_worker_step (tests). */
kar_t *kar_create(const char *module_dir, const char *extra_dir, int start_thread);
void   kar_destroy(kar_t *k);

/* RT */
void kar_render(kar_t *k, const int16_t *mic_in, int16_t *out, int frames);
int  kar_set_param(kar_t *k, const char *key, const char *val);   /* 0 ok, -1 unknown key / bad value */
int  kar_get_param(kar_t *k, const char *key, char *buf, int buf_len);

/* worker: one unit of work (a command, part of a decode, frees). Returns 1 if it did anything. */
int  kar_worker_step(kar_t *k);

/* The queue (set_param, "index|name" as the list has them, or "position|index" for one already queued):
 * queue_add, queue_remove, queue_up (a place earlier), queue_clear, queue_next (start the first now).
 * A song that ends is followed by the first queued after KAR_QUEUE_GAP_S; Play starts it at once, any
 * other transport, a seek or a song picked by hand stops the count. get "queue": count | seconds to
 * go (-1 not counting) | the first's name.
 *
 * Meters: after set "watch" the worker keeps <module>/meters.txt (KAR_METER_BYTES, rewritten in
 * place) for KAR_WATCH_S: seq | mic dB | clipped | gate (-1 off, 0 shut, 1 open) | voiced | cents |
 * sung MIDI note | music dB | out dB */

/* The phone queue (link.h): its commands are run in kar_render, so they cost the audio thread what a
 * set_param does. get "join": "url|pin" to show on the Move ("|" while the sidecar isn't there);
 * "singers": who is singing now, then each queued song's, one a line.
 * "duel" (1, 0, toggle): the loaded song's singer against another, taking its verses in turn (duel.h). */
lk_link *kar_debug_link(kar_t *k);      /* tests: feed it and read it without a socket */

/* tests: replaced songs / libraries still waiting for the audio thread to move on */
int  kar_debug_retired(const kar_t *k);
struct bleed_s;
const struct bleed_s *kar_debug_bleed(const kar_t *k);     /* tests: what the loudspeaker listener measured */

/* The pads' count-in (exposed for tests): n sung stretches [a[i], b[i]] in CD+G
 * packets, each more than KAR_CUE_GAP after the one before (the first counts
 * only if it is that far into the song: discs colour in their title card at
 * ~1.3 s). At packet t, in a gap and within KAR_CUE_LEAD of the next stretch:
 * pads to light, 8 down to 1 (one per KAR_CUE_STEP). Otherwise 0. */
#define KAR_CUE_GAP   1500            /* 5 s */
#define KAR_CUE_LEAD  1200            /* 4 s */
#define KAR_CUE_STEP  150             /* 0.5 s a pad */
int  kar_cue_count(const uint32_t *a, const uint32_t *b, int n, uint32_t t);
/* The gaps of at least KAR_BREAK_MS before a sung stretch (the intro too), ms: from, to. title: the
 * first stretch is a title card. Returns how many. */
int  kar_breaks(const uint32_t *a, const uint32_t *b, int n, int title, uint32_t (*out)[2]);

/* Echo in time (exposed for tests): the note length (a beat x 1/8, 3/16, 1/4, 3/8, 1/2, 3/4, 1,
 * 3/2 or 2) nearest to ms, within 20-1400 ms; ms itself if bpm is 0. */
float kar_echo_sync(float ms, float bpm);

/* The score (exposed for tests). While a song plays: seconds sung on a note (voiced) and, of
 * those, how close (cents from the nearest note of the voice key, averaged ~150 ms: within
 * SCORE_SHARP_C counts whole, SCORE_OFF_C or more counts nothing); and seconds of words being
 * coloured in, and of those, sung. In tune = the share in tune, Words = the share sung, Score =
 * SCORE_TUNE_W x In tune + the rest x Words (only In tune if the song has no words to follow).
 * Lines sung well earn points on top (kl_bonus, lines.h), and the score is shown in stars too.
 * Fewer than min_s seconds sung (SCORE_MIN_S, or a quarter of a short song): no score (-1).
 *
 * A song whose file has the tune (UltraStar, most MIDI karaoke) is scored on its notes instead: the
 * share of them sung, at the level's margin (param "level": Easy, Medium, Hard; notes.h), any octave.
 * Bests are kept apart: one for a song without notes, and one for each level with. */
#define SCORE_LAG_MS  60u             /* a note is heard, sung and measured this much behind the playhead */
#define SCORE_SHARP_C 20.0f
#define SCORE_OFF_C   50.0f
#define SCORE_TUNE_W  0.6f
#define SCORE_MIN_S   10.0f
#define SCORE_WORDS_S 5.0f            /* less of words than this: no Words part */
#define SCORE_END     0.6f            /* stopped this far through: it still counts */
typedef struct { float voiced, tune, words, words_sung; } kar_score_acc;
float kar_score_acc_cents(float cents);                          /* 0..1 */
void  kar_score_result(const kar_score_acc *a, float min_s, int *score, int *tune, int *words);

#endif
