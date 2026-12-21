/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE            /* sched_setaffinity, CPU_SET */
#endif
#include "engine.h"
#include "decoder.h"
#include "midisynth.h"
#include "resample.h"
#include "dsp.h"               /* vt_scale */
#include "cdg.h"
#include "speaker.h"
#include "bleed.h"
#include "blend.h"
#include "vocut.h"
#include "shift.h"
#include "viz.h"
#include "link.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sched.h>
#include <time.h>
#endif

#define DECODE_CHUNK   4096            /* source frames per dr_mp3 read */
#define MEL_GLIDE_S    0.05f           /* a MIDI song's melody coming and going (the vocal cut) */
#define DECODE_STEP    (KAR_SR)        /* source frames decoded per worker step (~1 s) */
#define MAX_RETIRED    16
#define FADE_FRAMES    441             /* 10 ms play / pause fade */
#define LYR_MAX        16512           /* the OLED lyric window as runs text: 64 rows x 64 runs x 4 + 63 */
#define LYR_BUDGET     30000           /* CD+G packets per worker step while catching up (100 s of song) */
#define LYR_SETTLE     (CDG_RATE / 10) /* a changed layout (a title card or page being drawn tile by tile) is shown once it has held this long ... */
#define LYR_HOLD_MAX   (CDG_RATE * 3 / 5)   /* ... or this long after it first changed, however it moves */
#define CUE_BUDGET     20000           /* CD+G packets per worker step while scanning ahead for the count-in */
#define CUE_MAX        512             /* sung stretches remembered per song */
#define CUE_TITLE      1800            /* a first stretch shorter than 6 s (and under 5 s in) is the title card */
#define MIC_CLIP       32440           /* |sample| of the raw mic that counts as clipping (-0.1 dBFS) */
#define HEALTH_SECS    10              /* playback seconds per health.log line */
#define TRACE_SECS     64              /* seconds of levels kept (a power of two) ... */
#define TRACE_LOG      30              /* ... and written to health.log when a song stops */
#define KEY_FILE       "keys.txt"      /* found song keys, in the module folder */
#define KEY_HEADER     "# TinyKaraoke song keys v4: bytes|main key|ms:key,...|chords: centiseconds then a-x (0-23) or - none, ...|bpm|path (keys: 0-11 C-B major, 12-23 minor, -1 none; bpm 0 unknown)"
#define KEY_LINE_MAX   (KF_CHORDS_MAX * 9 + KAR_PATH_MAX + 256)
#define KEY_PCM_STEP   (5 * KAR_SR)    /* frames of a loaded song listened to per worker step */
#define VIZ_PCM_STEP   (2 * KAR_SR)    /* frames of a loaded song measured per worker step */
#define KEY_REST_MS    4               /* the worker rests this long after each step of the key scan */
#define SCORE_FILE     "scores.txt"    /* best scores: bytes|score|path, later lines win */
#define CUT_FILE       "vocut.txt"     /* each song's Vocal cut: bytes|percent|path, later lines win */
#define CUT_HOLD_S     2               /* seconds the knob must rest before it is saved */
#define SCORE_LUCK_KEY 0.41f           /* a note picked blindly is this much in tune: in a major or minor key ... */
#define SCORE_LUCK_ANY 0.70f           /* ... and with all twelve notes */
#define SCORE_LIVE_S   5.0f            /* sung this long before the TV page shows a score in the making */
#define WORDS_PKTS     (CDG_RATE * 2 / 5)  /* words are being sung while the wipe moved within 0.4 s (as SING_HOLD_S: stopping with the line is no miss) */
#define CUE_BURST      (CDG_RATE * 3 / 4)   /* recolours further apart than this: a new line */
#define SING_HOLD_S    0.4f            /* sung through consonants and breaths */
#define SH_CAP         (1u << 19)      /* frames per shifted ring (~11.9 s) */
#define SH_LEAD        (5 * KAR_SR)    /* the shifted track is rendered this far past the playhead */
#define SH_LOW         (2 * KAR_SR)    /* ... and before decoding while under this */
#define SH_STEP        8192            /* frames rendered per worker step */
#define SH_BEHIND      KAR_SR          /* never overwrite the last second before the playhead */
#define SH_XF          441             /* 10 ms crossfade between the original and a shifted ring */

/* ---------------------------------------------------------------- presets
 *               polish tune  harmony            formant echo  reverb shift form follow tight echoL echoR fb   vocoder */
const kar_preset kar_presets[KAR_PRESETS] = {
    { "Clean Studio",     0.50f, 0.20f, KAR_HARM_OFF,       0.0f, 0.10f, 0.25f,  0, 0, 0, 0,    110, 165, 0.15f, 0 },
    { "Classic Pub K",    0.40f, 0.00f, KAR_HARM_OFF,       0.0f, 0.45f, 0.35f,  0, 0, 0, 0,    230, 340, 0.35f, 0 },
    { "Arena Ballad",     0.60f, 0.30f, KAR_HARM_OFF,       0.0f, 0.25f, 0.70f,  0, 0, 0, 0,    320, 470, 0.35f, 0 },
    { "Pop Polish",       0.75f, 0.50f, KAR_HARM_OFF,       0.0f, 0.15f, 0.30f,  0, 0, 0, 0,    95,  140, 0.15f, 0 },
    { "90s Hard Tune",    0.60f, 1.00f, KAR_HARM_OFF,       0.0f, 0.15f, 0.25f,  0, 0, 0, 0.6f, 120, 180, 0.20f, 0 },
    { "Octave Duet",      0.50f, 0.40f, KAR_HARM_OCT_DOWN,  0.0f, 0.10f, 0.30f,  0, 0, 0, 0,    110, 165, 0.15f, 0 },
    /* Vocoder: TinyVoice's vocoder playing your note in the key, a third above on the chords, and the chord's root */
    { "Vocoder",          0.60f, 1.00f, KAR_HARM_THIRD,     0.0f, 0.15f, 0.25f,  0, 0, 0, 0,    110, 165, 0.15f, 1 },
    /* Monster (Formant at -100%) by default; turn Formant up for Chipmunk */
    { "Monster/Chipmunk", 0.50f, 0.30f, KAR_HARM_OFF,      -1.0f, 0.10f, 0.25f,  0, 0, 7, 0,    110, 165, 0.15f, 0 },
};

const char *const kar_harmony_names[KAR_HARM_COUNT] = { "Off", "-1 Oct", "+3rd", "+5th" };
static const char *const k_root_names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
static const char *const k_scale_names[5] = { "Chromatic", "Major", "Minor", "Pentatonic", "Dorian" };

/* Mic test: raw mic L/R as the host delivers it, next to our output L/R. */
#define REC_FRAMES (6 * 44100)
enum { SPK_BY_USER = 0, SPK_BY_BLEED, SPK_BY_HOWL };
enum { REC_IDLE = 0, REC_ON, REC_FULL };

/* A shifted copy of the track around the playhead. The worker writes it, the audio thread reads it.
 * seq is odd while gen / shift / lo are reset; lo only rises (published before the frames under it
 * are overwritten), hi only rises (published after its frames are written). */
typedef struct {
    int16_t *pcm;                    /* SH_CAP frames, song frame f at f % SH_CAP */
    _Atomic uint32_t seq, gen, lo, hi;
    _Atomic int shift;
    _Atomic int mc;                  /* the share of the song's melody taken off it first (%: kar_song.mel) */
} sh_ring;

struct kar {
    float sr;
    char  dirs[KAR_DIRS][KAR_PATH_MAX];

    /* ---- RT-owned */
    vocal_params vp;
    int   preset;
    int   key_shift;                 /* -6..+6 semitones: the key shifter (shift.c, on the worker) */
    int   sh_src;                    /* the track's source last block: 0 the song, 1-2 a shifted ring, -1 none yet */
    int   sh_xf_from, sh_xf_left;    /* the source faded out, and frames of the fade left */
    float trl[KAR_MAX_BLOCK], trr[KAR_MAX_BLOCK], xfl[KAR_MAX_BLOCK], xfr[KAR_MAX_BLOCK];
    float mix;                       /* 0 = track only, 0.5 = both full, 1 = mic only */
    int   mic_mute;
    vocal_t vocal;
    spk_t spk;                       /* speaker mode: on while vp.speaker */
    uint32_t spk_seen;               /* catches already announced (rev) */
    uint32_t warn_seen;              /* feedback warnings already announced (rev) */
    bleed_t bl;                      /* hears the song coming back through the mic: loudspeakers */
    uint32_t bl_seen;                /* its hits already acted on */
    int   spk_auto;                  /* speaker mode may turn itself on */
    int   spk_why;                   /* what turned it on: SPK_BY_* */
    int   spk_user;                  /* the user set it since the socket last changed: leave it be */
    int   jack;                      /* -1 not told, 0 something in the output socket, 1 the Move's own speaker */
    blend_t blend;                   /* auto blend: the voice's level and room in the music */
    vocut_t vc;                      /* the song's own singer turned down (Shift + Mix) */
    float   vocut;                   /* how far, 0..1 */
    int     cut_left;                /* frames until a changed Vocal cut is saved for the song (0 none) */
    uint32_t cut_gen;                /* the song it was changed on */
    const kar_song *vc_song;         /* the song vc has been listening to */
    int     vc_mono_seen;            /* "a mono song: nothing to cut" as the state last said */
    int     mel_want;                /* a MIDI song with its melody apart: the vocal cut takes that off instead (%) */
    float   mel_c, mel_c0, mel_c1;   /* the share taken off now, and over this block (from, to) */
    int     mel_n;                   /* the block's length */
    int   blend_on;
    int   blend_seen_db, blend_seen_cut;   /* the voice gain and the music's cut last put in "state" (whole dB) */
    float mic_lvl;                   /* pads: mic peak after the input gain, falling 300 ms */
    int   mic_clip;                  /* pads: samples left to show a clip */
    float cents_avg;                 /* pads: sung cents from the nearest in-key note, averaged ~150 ms */
    int   cents_on;                  /* ... while voiced */
    int   autokey;                   /* Key and Scale follow the song's key (keyfind.c) */
    int   key_user;                  /* the user set Key or Scale during this song: leave them be */
    int   key_applied;               /* the key last set: -1 chromatic, -2 none yet */
    int   restoring;                 /* in a "state" restore: not the user's hand */
    int   chord_hint;                /* the song's chord list, where the playhead was */
    int   echosync;                  /* echo times on the song's beat (Echo in time) */
    kar_score_acc sc[2];             /* the score so far, this play of the song; [1] is a duel's second singer */
    kn_acc kn[2];                    /* ... on the song's notes, when it has them */
    kl_walk kw;                      /* ... and line by line (lines.h) */
    kl_acc kl[2];
    int   line_id, line_q, line_run; /* the line last judged: a count (for the TV page), 0-100, good ones in a row */
    int   duel, side;                /* two singers pass the mic (who is "A vs B"); whose turn it is */
    uint32_t duel_next;              /* when it passes, ms (0: not any more) */
    int   level;                     /* KN_*: how far off a note still counts */
    int   sc_level;                  /* the easiest one used for this score */
    uint32_t lv_since;               /* the TV page: since when (ms) the singer has been on this pitch, hit or not */
    float lv_sung;
    int   lv_hit;
    float sc_hold;                   /* seconds left of "singing" after the voice stops */
    int   score_id;                  /* results given (0 none yet) */
    int   score, score_tune, score_words, score_notes, score_level, score_best, score_new;   /* the last result; best before it */
    int   score_a, score_b;          /* a duel's two (-1 none); score is then the better one */
    int   score_bonus;               /* the points in it for good lines */
    uint32_t keys_seen;              /* keys_rev last seen (rev) */
    /* the queue: kept by file, so a rescan can't change which song is meant */
    char  q_path[KAR_QUEUE_MAX][KAR_PATH_MAX];
    uint32_t q_bytes[KAR_QUEUE_MAX];
    int   q_idx[KAR_QUEUE_MAX];      /* each one's place in lib */
    uint32_t q_id[KAR_QUEUE_MAX];    /* names the entry to the phones */
    char  q_who[KAR_QUEUE_MAX][LK_WHO];   /* who asked for it ("" from the Move or the remote) */
    uint32_t q_id_next;
    char  who[LK_WHO], who_next[LK_WHO], score_who[LK_WHO];   /* singing now; the song being loaded; the last score */
    int   q_n;
    int   q_wait;                    /* frames until the first starts, -1 not counting */
    int   watch_left;                /* frames the web page's meters are still wanted */
    float trk_lvl, out_lvl;          /* meters: music and output peaks, falling 300 ms */
    limiter_t lim;
    float bl_in[KAR_MAX_BLOCK];
    float mic[KAR_MAX_BLOCK], vl[KAR_MAX_BLOCK], vr[KAR_MAX_BLOCK], ol[KAR_MAX_BLOCK], orr[KAR_MAX_BLOCK];
    kar_song *cur;
    kar_library *lib;
    uint32_t pos;
    int   playing, stop_pending, ended, buffering;
    float play_gain;
    float vgain, tgain;              /* smoothed mix gains */
    float track_env;                 /* track level follower (beat pulse) */
    uint32_t rev;                    /* bumps on every user-visible change */
    uint64_t frames_rendered;        /* free-running device clock for rui_poll */
    /* the phone queue */
    lk_link *link;
    lk_snap snap;                        /* built here, then published */
    uint32_t snap_rev, snap_dur;         /* what the last one was made from */
    int   snap_secs, snap_buf, snap_on, snap_ahead;
    char  cast_text[LK_VAL], tv[LK_TVS][LK_VAL];   /* casting, as the sidecar tells it: for the Move's screen */
    char  find_text[2][LK_VAL];                    /* looking up lyrics, pictures: in words, for the Remote UI */
    int   cast_state, tv_n;
    char  join_url[LK_VAL], join_pin[12];
    /* other Schwung slots on the mic: found and muted by ui.js, shown by the web page */
    int   mic_clash, mic_clash_muted;    /* slot bit masks, reported by ui.js */
    unsigned mute_req;                   /* presses of the web page's mute button */
    /* delete a song: RT fills the paths while del_pending is 0, the worker owns them while 1 */
    char  del_path[KAR_PATH_MAX], del_cdg[KAR_PATH_MAX];
    _Atomic int del_pending;
    /* lyrics: RT says where the song is, the worker draws the OLED window and publishes it (seqlock) */
    _Atomic uint32_t pub_pos, pub_gen;   /* playhead and the playing song's gen (0 = none) */
    _Atomic int pad_cue, pad_prog;       /* worker -> pads: count-in pads (0 = none), line sung 0..1000 (-1 none) */
    _Atomic int pad_words;               /* worker -> score: words are being coloured in now */
    _Atomic uint32_t lyr_seq;
    _Atomic uint32_t web_cdg_gen;        /* the song now-playing.cdg holds, for the browser (0 = none) */
    uint32_t web_cdg_seen;               /* RT: last value put in "state" */
    uint32_t lyr_rev;
    int   lyr_ink, lyr_len;
    char  lyr_text[LYR_MAX];
    /* health: RT counts, the worker logs them while a song plays */
    _Atomic uint32_t h_underrun, h_render_us;
    _Atomic uint32_t h_lim_milli;        /* lowest limiter gain x 1000 */
    _Atomic uint32_t h_clip, h_gate, h_howls;     /* blocks the mic clipped in, speaker mode's gate moving, howls caught */
    _Atomic int h_spk;               /* speaker mode: 0 off, 1 + SPK_BY_* */
    int   gate_was;
    /* the voice's way through, second by second: if it ever goes missing, this says where */
    struct trace_s {
        float mic_l, mic_r, voice, out;      /* RT adds up squares; an entry holds dB */
        float mic_step, voice_step;          /* the biggest jump between two samples */
        float gain, late_ms;                 /* the voice's gain at the end; the longest wait between two blocks */
        int   n, voiced, same;               /* samples; blocks with a pitch; blocks of mic just like the one before */
        uint32_t pos;                        /* song frames */
        int   playing, speaker, gate;
    } tr_now, tr[TRACE_SECS];
    _Atomic uint32_t tr_w;               /* entries written */
    float tr_mic, tr_voice;              /* the last samples */
    double tr_t;
    int16_t tr_prev[16];
    /* mic test: RT owns these while rec_state is REC_ON, the worker while REC_FULL */
    int16_t *rec;                    /* REC_FRAMES x 4 channels */
    uint32_t rec_pos;
    vocal_params rec_vp;             /* the settings in force when the test started */
    float rec_mix;
    int   rec_blend;
    int   rec_preset, rec_mute;
    _Atomic int rec_state;
    char  rec_dir[KAR_PATH_MAX];
    char  status_copy[96];
    int   status_loading;

    /* meters: RT publishes while watched (dB and cents x 10), the worker writes the file */
    _Atomic int m_on, m_mic, m_clip, m_gate, m_voiced, m_cents, m_midi, m_trk, m_out;
    FILE *m_file;
    double m_last;
    uint32_t m_seq;

    /* ---- shared */
    _Atomic(kar_song *) pub_song;
    _Atomic(kar_library *) pub_lib;
    _Atomic uint64_t rt_calls;
    _Atomic uint32_t keys_rev;           /* bumps when a song's key is found */
    sh_ring sh[2];                       /* the shifted track: one playing, one starting at a new shift or place */
    _Atomic int sh_want, sh_using;       /* RT -> worker: the shift wanted, and the source playing (as sh_src) */
    _Atomic int mc_want;                 /* RT -> worker: and the melody taken off (%, mel_want) */
    kar_cmd cmds[KAR_CMD_RING];
    _Atomic uint32_t cmd_w, cmd_r;
    kar_status status;

    /* ---- worker-owned */
    pthread_t th;
    int   th_on;
    _Atomic int quit;
    struct { void *p; int is_lib; uint64_t stamp; } retired[MAX_RETIRED];
    int   nretired;
    kar_library *w_lib;              /* the library the worker published last */
    kar_song *w_song;                /* the song the worker published last */
    uint32_t gen_next;
    cdg_t cdg;                       /* lyrics, worker side */
    cdg_view view;
    uint32_t cdg_gen;                /* the song cdg was decoded from */
    uint32_t lyr_drawn_pkt;
    uint32_t lyr_sig, lyr_sig_pub;   /* the layout now, and the one on the screen */
    uint32_t lyr_sig_pkt, lyr_hold_pkt, lyr_last_pkt;   /* when it last moved, when it first moved since showing, last redraw */
    int   lyr_dirty;
    uint8_t lyr_bits[CDG_OLED_ROW * CDG_OLED_H], lyr_prev[CDG_OLED_ROW * CDG_OLED_H];
    char  lyr_tmp[LYR_MAX];
    /* the count-in: a second decoder reads the whole CD+G ahead and notes when singing starts */
    cdg_t cue_cdg;
    uint32_t cue_gen, cue_wipe;
    uint32_t cue_last, cue_title, cue_card;  /* newest recolour; the title card's layout; when it comes back at the end (0 = it doesn't) */
    int   cue_n, cue_done;
    uint32_t cue_a[CUE_MAX], cue_b[CUE_MAX];
    uint32_t ln_a[DUEL_LINES], ln_b[DUEL_LINES];   /* and the lines in them, ms (a duel's turns) */
    int   ln_n, ln_row;
    double h_last;                   /* worker clock of the last health line */
    uint32_t tr_stop;                /* the trace entry where the music stopped (0: logged) */
    int   tr_played;                 /* seconds played since the last time it was logged */
    uint32_t tr_r;
    uint32_t h_pos;
    int   dec_active;
    kar_dec mp3;
    uint8_t *mp3_buf;
    resampler_t rs;
    int16_t dec_in[DECODE_CHUNK * 2];
    int16_t dec_mel[DECODE_CHUNK * 2];   /* a MIDI song's melody alone (kar_song.mel) */
    int16_t *dec_out;                /* rs_max_out(DECODE_CHUNK) frames */
    int   dec_out_cap;
    /* song keys: what keys.txt holds (sorted by path hash), and the song being listened to */
    struct key_ent *kc;
    int   kc_n, kc_cap, kc_loaded, kc_file_ok;
    keyfind_t *kj;
    viz_t *vz;                       /* the loaded song's loudness profile, being worked out (viz.h) */
    uint32_t vz_gen, vz_pos;         /* its song, and how far in; vz_gen is set once the profile is sent */
    int   vz_done;
    int   kj_pcm, kj_next;             /* listening to the loaded song's PCM, or decoding a file; next library entry */
    uint32_t kj_gen, kj_pos, kj_bytes;
    char  kj_path[KAR_PATH_MAX];
    struct score_ent *best;          /* scores.txt */
    int   best_n, best_cap, best_loaded;
    kar_dec kj_mp3;
    uint8_t *kj_buf;                 /* the file's MP3 while kj_mp3 is open */
    int16_t kj_in[DECODE_CHUNK * 2];
    ksh_t *ksh;                      /* the key shifter, and the ring it writes (-1 none) */
    int   sh_w;
    int16_t *sh_tmp;                 /* SH_STEP frames */
};

struct key_ent { uint64_t h; uint32_t bytes; key_map map; chord_seg *ch; int ch_n; };
struct score_ent { uint64_t h; uint32_t bytes; int best[KAR_BESTS]; int cut; };

/* ================================================================ helpers */
static void sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts = { 0, (long)ms * 1000000L };
    nanosleep(&ts, NULL);
#endif
}

static void set_status(kar_t *k, int loading, const char *fmt, const char *arg)
{
    atomic_fetch_add_explicit(&k->status.seq, 1, memory_order_acq_rel);     /* odd: writing */
    k->status.loading = loading;
    snprintf(k->status.msg, sizeof(k->status.msg), fmt, arg ? arg : "");
    atomic_fetch_add_explicit(&k->status.seq, 1, memory_order_release);     /* even: stable */
}

static void read_status(kar_t *k)
{
    uint32_t s0 = atomic_load_explicit(&k->status.seq, memory_order_acquire);
    if (s0 & 1u) return;
    char tmp[96];
    memcpy(tmp, k->status.msg, sizeof(tmp));
    int loading = k->status.loading;
    atomic_thread_fence(memory_order_acquire);
    if (atomic_load_explicit(&k->status.seq, memory_order_relaxed) != s0) return;   /* torn: keep the old copy */
    tmp[sizeof(tmp) - 1] = '\0';
    if (strcmp(tmp, k->status_copy) != 0 || loading != k->status_loading) k->rev++;
    memcpy(k->status_copy, tmp, sizeof(tmp));
    k->status_loading = loading;
}

static void song_free(kar_song *s)
{
    if (!s) return;
    free(s->pcm);
    free(s->mel);
    free(s->cdg);
    free(s->chords);
    free(s->notes);
    free(s);
}

/* ================================================================ RT side */
static void link_in(kar_t *k);
static void link_out(kar_t *k);
static int pct(float v) { return (int)lrintf(v * 100.0f); }
static int queue_secs(const kar_t *k) { return k->q_wait < 0 ? -1 : (k->q_wait + KAR_SR - 1) / KAR_SR; }

static void score_reset(kar_t *k)
{
    memset(k->sc, 0, sizeof(k->sc));
    memset(k->kn, 0, sizeof(k->kn));
    memset(k->kl, 0, sizeof(k->kl));
    memset(&k->kw, 0, sizeof(k->kw));
    k->line_run = 0;
    k->sc_level = k->level;
}

static void queue_drop(kar_t *k, int j)
{
    const int after = k->q_n - 1 - j;
    memmove(&k->q_path[j], &k->q_path[j + 1], (size_t)after * sizeof(k->q_path[0]));
    memmove(&k->q_bytes[j], &k->q_bytes[j + 1], (size_t)after * sizeof(k->q_bytes[0]));
    memmove(&k->q_idx[j], &k->q_idx[j + 1], (size_t)after * sizeof(k->q_idx[0]));
    memmove(&k->q_id[j], &k->q_id[j + 1], (size_t)after * sizeof(k->q_id[0]));
    memmove(&k->q_who[j], &k->q_who[j + 1], (size_t)after * sizeof(k->q_who[0]));
    if (--k->q_n == 0) k->q_wait = -1;
}

/* song idx of the library to the end of the queue: its id, 0 if the queue is full */
static uint32_t queue_push(kar_t *k, int idx, const char *who)
{
    if (k->q_n >= KAR_QUEUE_MAX) return 0;
    const kar_entry *e = &k->lib->e[idx];
    const int j = k->q_n;
    memcpy(k->q_path[j], e->path, sizeof(k->q_path[0]));
    k->q_bytes[j] = e->bytes;
    k->q_idx[j] = idx;
    if (!++k->q_id_next) ++k->q_id_next;
    k->q_id[j] = k->q_id_next;
    snprintf(k->q_who[j], sizeof(k->q_who[0]), "%s", who);
    /* the last song has finished and nothing was waiting: this one follows it */
    if (k->q_n++ == 0 && k->ended) k->q_wait = KAR_QUEUE_GAP_S * KAR_SR;
    return k->q_id[j];
}

static void swap_bytes(void *a, void *b, size_t n)
{
    unsigned char *x = a, *y = b;
    for (size_t i = 0; i < n; i++) { const unsigned char t = x[i]; x[i] = y[i]; y[i] = t; }
}

/* entries j and j - 1 change places */
static void queue_swap(kar_t *k, int j)
{
    swap_bytes(k->q_path[j], k->q_path[j - 1], sizeof(k->q_path[0]));
    swap_bytes(&k->q_bytes[j], &k->q_bytes[j - 1], sizeof(k->q_bytes[0]));
    swap_bytes(&k->q_idx[j], &k->q_idx[j - 1], sizeof(k->q_idx[0]));
    swap_bytes(&k->q_id[j], &k->q_id[j - 1], sizeof(k->q_id[0]));
    swap_bytes(k->q_who[j], k->q_who[j - 1], sizeof(k->q_who[0]));
}

/* a new library: find each queued file again; one that has gone (or been replaced) leaves the queue */
static void queue_remap(kar_t *k)
{
    if (!k->q_n) return;
    for (int j = 0; j < k->q_n; j++) k->q_idx[j] = -1;
    const kar_library *l = k->lib;
    for (int i = 0; l && i < l->count; i++)
        for (int j = 0; j < k->q_n; j++)
            if (l->e[i].bytes == k->q_bytes[j] && k->q_idx[j] < 0 && !strcmp(l->e[i].path, k->q_path[j])) k->q_idx[j] = i;
    for (int j = k->q_n - 1; j >= 0; j--)
        if (k->q_idx[j] < 0) queue_drop(k, j);
}

static void rt_sync(kar_t *k)
{
    kar_library *lib = atomic_load_explicit(&k->pub_lib, memory_order_acquire);
    if (lib != k->lib) { k->lib = lib; queue_remap(k); k->rev++; }
    const uint32_t wg = atomic_load_explicit(&k->web_cdg_gen, memory_order_acquire);
    if (wg != k->web_cdg_seen) { k->web_cdg_seen = wg; k->rev++; }
    kar_song *s = atomic_load_explicit(&k->pub_song, memory_order_acquire);
    if (s != k->cur) {
        k->cur = s;
        k->pos = 0;
        k->playing = s ? s->autoplay : 0;
        k->play_gain = 0.0f;
        k->stop_pending = 0;
        k->ended = 0;
        k->key_user = 0;                                 /* a new song: its own key */
        k->cut_left = 0;
        if (s && s->vocut >= 0) k->vocut = (float)s->vocut / 100.0f;      /* and its own Vocal cut, if it has one */
        memcpy(k->who, k->who_next, sizeof(k->who));
        k->who_next[0] = '\0';
        k->duel = duel_names(k->who, NULL, NULL);
        k->key_applied = -2;
        k->chord_hint = 0;
        k->sh_src = -1;
        k->sh_xf_left = 0;
        k->q_wait = -1;
        score_reset(k);
        k->rev++;
    }
    const uint32_t kr = atomic_load_explicit(&k->keys_rev, memory_order_relaxed);
    if (kr != k->keys_seen) { k->keys_seen = kr; k->rev++; }   /* a song's key was found: the lists show it */
    read_status(k);
}

static void rt_end(kar_t *k)
{
    atomic_fetch_add_explicit(&k->rt_calls, 1, memory_order_release);
}

static void send_cmd(kar_t *k, int op, int arg, int flag)
{
    uint32_t w = atomic_load_explicit(&k->cmd_w, memory_order_relaxed);
    uint32_t r = atomic_load_explicit(&k->cmd_r, memory_order_acquire);
    if (w - r >= KAR_CMD_RING) return;                     /* full: drop (the user can press again) */
    k->cmds[w % KAR_CMD_RING] = (kar_cmd){ op, arg, flag };
    atomic_store_explicit(&k->cmd_w, w + 1, memory_order_release);
}

static void apply_preset(kar_t *k, int i)
{
    if (i < 0 || i >= KAR_PRESETS) return;
    const kar_preset *p = &kar_presets[i];
    k->preset = i;
    k->vp.polish = p->polish;
    k->vp.tune = p->tune;
    k->vp.harmony = p->harmony;
    k->vp.formant = p->formant;
    k->vp.echo = p->echo;
    k->vp.reverb = p->reverb;
    k->vp.shift_st = p->shift_st;
    k->vp.formant_st = p->formant_st;
    k->vp.follow_st = p->follow_st;
    k->vp.tight = p->tight;
    k->vp.echo_ms_l = p->echo_ms_l;
    k->vp.echo_ms_r = p->echo_ms_r;
    k->vp.echo_fb = p->echo_fb;
    k->vp.vocoder = p->vocoder;
}

static uint32_t song_total(const kar_song *s)
{
    return atomic_load_explicit(&s->frames_total, memory_order_acquire);
}

static double mono_us(void)
{
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1e6 / (double)f.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
#endif
}

float kar_echo_sync(float ms, float bpm)
{
    static const float div[] = { 0.125f, 0.1875f, 0.25f, 0.375f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f };
    if (!(bpm > 0.0f) || !(ms > 0.0f)) return ms;
    const float beat = 60000.0f / bpm;
    float best = ms, bd = 1e9f;
    for (size_t i = 0; i < sizeof(div) / sizeof(div[0]); i++) {
        const float c = beat * div[i];
        if (c < 20.0f || c > 1400.0f) continue;
        const float d = fabsf(logf(c / ms));
        if (d < bd) { bd = d; best = c; }
    }
    return best;
}

/* the song's tempo once it's known, else 0 */
static float song_bpm(const kar_song *s)
{
    return s && atomic_load_explicit(&s->key_ready, memory_order_acquire) ? s->keymap.bpm : 0.0f;
}

float kar_score_acc_cents(float cents)
{
    const float a = fabsf(cents);
    return a <= SCORE_SHARP_C ? 1.0f : a >= SCORE_OFF_C ? 0.0f : (SCORE_OFF_C - a) / (SCORE_OFF_C - SCORE_SHARP_C);
}

void kar_score_result(const kar_score_acc *a, float min_s, int *score, int *tune, int *words)
{
    *score = *tune = *words = -1;
    if (a->voiced < min_s || a->voiced <= 0.0f) return;
    const float t = 100.0f * a->tune / a->voiced;
    *tune = (int)lrintf(t);
    if (a->words >= SCORE_WORDS_S) {
        const float w = 100.0f * a->words_sung / a->words;
        *words = (int)lrintf(w);
        *score = (int)lrintf(SCORE_TUNE_W * t + (1.0f - SCORE_TUNE_W) * w);
    } else *score = *tune;
}

/* where a score goes among the bests: 0 without notes, else its level's */
static int best_slot(const kar_song *s, int level) { return s && s->n_notes ? 1 + level : 0; }

/* the score so far: on the notes if the song has them, and with the bonus for good lines */
static void score_now(const kar_t *k, int side, float min_s, float min_notes, int *score, int *tune, int *words, int *notes)
{
    kar_score_result(&k->sc[side], min_s, score, tune, words);
    *notes = k->cur && k->cur->n_notes && *score >= 0 ? kn_score(&k->kn[side], min_notes) : -1;
    if (k->cur && k->cur->n_notes) *score = *notes;
    *score += kl_bonus(&k->kl[side], *score);
}

/* RT: the lines: one judged as it ends */
static void score_lines(kar_t *k, const kar_song *s)
{
    if (!atomic_load_explicit(&s->lines_ready, memory_order_acquire)) return;
    kl_sum sum[2];
    for (int i = 0; i < 2; i++)
        sum[i] = (kl_sum){ k->kn[i].got, k->kn[i].all, k->sc[i].voiced, k->sc[i].tune, k->sc[i].words, k->sc[i].words_sung };
    const int q = kl_feed(&k->kw, (const uint32_t (*)[2])s->lines, s->n_lines, (uint32_t)((uint64_t)k->pos * 1000u / KAR_SR), k->side, sum, s->n_notes > 0,
                          k->vp.scale != VT_SCALE_CHROMATIC ? SCORE_LUCK_KEY : SCORE_LUCK_ANY, k->kl);
    if (q < 0) return;
    k->line_id = (k->line_id + 1) & 0xffff;
    k->line_q = q;
    k->line_run = k->kl[k->kw.judged].run;
}

/* RT: in a long gap in the singing (kar_breaks; not its first second), ms to the next line and the gap's length; else -1 */
static void break_at(const kar_t *k, int *left, int *len)
{
    *left = *len = -1;
    const kar_song *s = k->cur;
    if (!s || !k->playing || !atomic_load_explicit(&s->turns_ready, memory_order_acquire)) return;
    const uint32_t ms = (uint32_t)((uint64_t)k->pos * 1000u / KAR_SR);
    for (int i = 0; i < s->n_breaks; i++) {
        const uint32_t from = s->breaks[i][0], to = s->breaks[i][1];
        if (ms >= (from ? from + 1000u : 0u) && ms < to) { *left = (int)(to - ms); *len = (int)(to - from); return; }
    }
}

/* RT: whose turn it is at the playhead */
static void duel_turn(kar_t *k)
{
    const kar_song *s = k->cur;
    const int ready = k->duel && s && atomic_load_explicit(&s->turns_ready, memory_order_acquire);
    uint32_t next = 0;
    const int side = ready ? duel_side(s->turns, s->n_turns, (uint32_t)((uint64_t)k->pos * 1000u / KAR_SR), &next) : 0;
    if (side != k->side || next != k->duel_next) { k->side = side; k->duel_next = next; k->rev++; }
}

/* a duel from the Move: on for the song loaded, or off again. Both start from nothing */
static int duel_set(kar_t *k, int on)
{
    char a[DUEL_NAME];
    if (!k->cur) return -1;
    if (on == k->duel) return 0;
    if (on) {
        snprintf(a, sizeof(a), "%.*s", DUEL_NAME - 1, k->who);
        snprintf(k->who, sizeof(k->who), "%s%s%s", a[0] ? a : "Player 1", DUEL_SEP, a[0] ? "Challenger" : "Player 2");
    } else {
        duel_names(k->who, a, NULL);
        snprintf(k->who, sizeof(k->who), "%s", strcmp(a, "Player 1") ? a : "");
    }
    k->duel = on;
    k->rev++;
    score_reset(k);
    duel_turn(k);
    return 0;
}

/* RT: the song ended (or was stopped far enough in): the result, and the worker keeps a best */
static void score_finish(kar_t *k)
{
    kar_song *s = k->cur;
    int sc, tu, wo, no, a = -1, b = -1, side = 0;
    const float dur = s ? (float)song_total(s) / KAR_SR : 0.0f, min_s = dur * 0.25f < SCORE_MIN_S ? dur * 0.25f : SCORE_MIN_S;
    const int duel = k->duel;
    score_now(k, 0, duel ? min_s * 0.5f : min_s, 0.0f, &sc, &tu, &wo, &no);
    if (duel) {                                        /* each had half the song; the result is the better one's */
        int tu2, wo2, no2;
        a = sc;
        score_now(k, 1, min_s * 0.5f, 0.0f, &b, &tu2, &wo2, &no2);
        if (b > a) { sc = b; tu = tu2; wo = wo2; no = no2; side = 1; }
    }
    int plain = no;                                    /* the same without the bonus */
    if (s && !s->n_notes) { int t, w; kar_score_result(&k->sc[side], 0.0f, &plain, &t, &w); }
    const int bonus = sc - plain;
    const int level = k->sc_level, slot = best_slot(s, level);
    score_reset(k);
    if (!s || sc < 0) return;                          /* nobody sang: no score */
    k->score = sc;
    k->score_tune = tu;
    k->score_words = wo;
    k->score_notes = no;
    k->score_level = level;
    k->score_a = a;
    k->score_b = b;
    k->score_bonus = bonus;
    k->score_best = duel ? -1 : s->best[slot];         /* half a song is nobody's best */
    k->score_new = !duel && sc > s->best[slot];
    memcpy(k->score_who, k->who, sizeof(k->score_who));
    k->score_id++;
    k->rev++;
    if (k->score_new) {
        s->best[slot] = sc;
        send_cmd(k, KAR_CMD_SCORE, slot * 1000 + sc, (int)s->gen);
    }
}

/* ---------------------------------------------------------------- the queue */
static void queue_next(kar_t *k)
{
    k->q_wait = -1;
    if (!k->q_n) return;
    memcpy(k->who_next, k->q_who[0], sizeof(k->who_next));
    send_cmd(k, KAR_CMD_LOAD, k->q_idx[0], 1);
    queue_drop(k, 0);
    k->rev++;
}

/* ---------------------------------------------------------------- the track, shifted or not */
/* up to n frames of ring r at p0, if it holds them for song gen: the count (shift in *st), or 0 */
static int ring_get(kar_t *k, int r, uint32_t gen, uint32_t p0, int n, float *dl, float *dr, int *st, int *mc)
{
    sh_ring *g = &k->sh[r];
    const uint32_t q = atomic_load_explicit(&g->seq, memory_order_acquire);
    if ((q & 1u) || atomic_load_explicit(&g->gen, memory_order_relaxed) != gen) return 0;
    *st = atomic_load_explicit(&g->shift, memory_order_relaxed);
    *mc = atomic_load_explicit(&g->mc, memory_order_relaxed);
    const uint32_t lo = atomic_load_explicit(&g->lo, memory_order_acquire), hi = atomic_load_explicit(&g->hi, memory_order_acquire);
    if (p0 < lo || p0 >= hi) return 0;
    if ((uint32_t)n > hi - p0) n = (int)(hi - p0);
    for (int i = 0; i < n; i++) {
        const int16_t *f = g->pcm + 2 * (size_t)((p0 + (uint32_t)i) % SH_CAP);
        dl[i] = f[0] * (1.0f / 32768.0f);
        dr[i] = f[1] * (1.0f / 32768.0f);
    }
    atomic_thread_fence(memory_order_acquire);                 /* then check nothing moved under the copy */
    if (atomic_load_explicit(&g->seq, memory_order_relaxed) != q || p0 < atomic_load_explicit(&g->lo, memory_order_relaxed)) return 0;
    return n;
}

/* up to n frames of source src (0 the song, 1-2 a ring) at p0; shift wanted: want, or any if want < -KSH_ST_MAX */
static int src_get(kar_t *k, int src, kar_song *s, uint32_t ready, uint32_t p0, int n, float *dl, float *dr, int want)
{
    if (src == 0) {
        if (want != 0 && want >= -KSH_ST_MAX) return 0;
        if (p0 >= ready) return 0;
        if ((uint32_t)n > ready - p0) n = (int)(ready - p0);
        for (int i = 0; i < n; i++) {
            dl[i] = s->pcm[2 * ((size_t)p0 + i)] * (1.0f / 32768.0f);
            dr[i] = s->pcm[2 * ((size_t)p0 + i) + 1] * (1.0f / 32768.0f);
        }
        if (s->mel && (k->mel_c0 > 0.0f || k->mel_c1 > 0.0f)) {   /* the melody off, gliding over the block */
            const float d = (k->mel_c1 - k->mel_c0) / (float)(k->mel_n > 0 ? k->mel_n : 1);
            for (int i = 0; i < n; i++) {
                const float c = (k->mel_c0 + d * (float)i) * (1.0f / 32768.0f);
                dl[i] -= c * s->mel[2 * ((size_t)p0 + i)];
                dr[i] -= c * s->mel[2 * ((size_t)p0 + i) + 1];
            }
        }
        return n;
    }
    int st = 0, mc = 0;
    const int got = ring_get(k, src - 1, s->gen, p0, n, dl, dr, &st, &mc);
    return got > 0 && (want < -KSH_ST_MAX || (st == want && mc == k->mel_want)) ? got : 0;
}

/* the track's next n frames into trl/trr: the wanted key if it's ready, else what was playing (a key
 * change mid-song carries on until the new key is ready, then fades over); none after a seek until
 * the wanted key is there. Returns the frames there (fewer: wait). */
static int track_fetch(kar_t *k, kar_song *s, uint32_t ready, int n)
{
    const uint32_t p0 = k->pos;
    const int want = k->key_shift;
    int src = -1, nv = 0;
    for (int c = 0; c < 3 && src < 0; c++) {                   /* the wanted shift: the song, or a ring (the playing one first) */
        const int cand = c == 0 ? 0 : (k->sh_src >= 1 ? (c == 1 ? k->sh_src : 3 - k->sh_src) : c);
        if ((nv = src_get(k, cand, s, ready, p0, n, k->trl, k->trr, want)) > 0) src = cand;
    }
    if (src < 0 && k->sh_src >= 0 && (nv = src_get(k, k->sh_src, s, ready, p0, n, k->trl, k->trr, -99)) > 0) src = k->sh_src;
    if (src < 0) return 0;
    if (k->sh_src >= 0 && src != k->sh_src) { k->sh_xf_from = k->sh_src; k->sh_xf_left = SH_XF; }
    k->sh_src = src;
    if (k->sh_xf_left > 0) {                                   /* fading over from the last source, while it lasts */
        const int m = src_get(k, k->sh_xf_from, s, ready, p0, nv, k->xfl, k->xfr, -99);
        if (m < nv) k->sh_xf_left = 0;
        for (int i = 0; i < nv && k->sh_xf_left - i > 0; i++) {   /* equal power: two keys don't add up in phase */
            const float x = (float)(k->sh_xf_left - i) / (float)SH_XF * (0.5f * KAR_PI);
            const float gi = cosf(x), go = sinf(x);
            k->trl[i] = gi * k->trl[i] + go * k->xfl[i];
            k->trr[i] = gi * k->trr[i] + go * k->xfr[i];
        }
    }
    return nv;
}

/* RT: a block's part in the trace. mi as it came in, the voice as it goes into the mix (g: its gain). */
static void trace_block(kar_t *k, const int16_t *mi, int n, float g, double now)
{
    struct trace_s *t = &k->tr_now;
    int alike = mi != NULL, any = 0;
    for (int i = 0; i < n; i++) {
        const float l = mi ? mi[2 * i] * (1.0f / 32768.0f) : 0.0f, r = mi ? mi[2 * i + 1] * (1.0f / 32768.0f) : 0.0f;
        const float m = 0.5f * (l + r), v = 0.5f * g * (k->vl[i] + k->vr[i]), o = 0.5f * (k->ol[i] + k->orr[i]);
        t->mic_l += l * l;
        t->mic_r += r * r;
        t->voice += v * v;
        t->out += o * o;
        t->mic_step = fmaxf(t->mic_step, fabsf(m - k->tr_mic));
        t->voice_step = fmaxf(t->voice_step, fabsf(v - k->tr_voice));
        k->tr_mic = m;
        k->tr_voice = v;
        if (mi && i < 16) {
            if (mi[2 * i] != k->tr_prev[i]) alike = 0;
            any |= mi[2 * i];
            k->tr_prev[i] = mi[2 * i];
        }
    }
    t->same += alike && any;
    t->voiced += k->vocal.meter_voiced ? n : 0;
    if (k->tr_t > 0.0) t->late_ms = fmaxf(t->late_ms, (float)((now - k->tr_t) * 0.001));
    k->tr_t = now;
    t->n += n;
    if (t->n < (int)k->sr) return;
    const uint32_t w = atomic_load_explicit(&k->tr_w, memory_order_relaxed);
    const float q = 1.0f / (float)t->n;
    struct trace_s *e = &k->tr[w & (TRACE_SECS - 1)];
    *e = *t;
    e->mic_l = 0.5f * kar_lin_to_db(t->mic_l * q + 1e-12f);       /* of a power: half */
    e->mic_r = 0.5f * kar_lin_to_db(t->mic_r * q + 1e-12f);
    e->voice = 0.5f * kar_lin_to_db(t->voice * q + 1e-12f);
    e->out = 0.5f * kar_lin_to_db(t->out * q + 1e-12f);
    e->gain = kar_lin_to_db(g + 1e-6f);
    e->pos = k->pos;
    e->playing = k->playing;
    e->speaker = k->vp.speaker;
    e->gate = k->spk.on && k->spk.gate_g > 0.5f;
    atomic_store_explicit(&k->tr_w, w + 1u, memory_order_release);
    memset(t, 0, sizeof(*t));
}

/* speaker mode turns itself on, unless it may not or the user has said what they want */
static void speaker_auto(kar_t *k, int why)
{
    if (!k->spk_auto || k->spk_user || k->vp.speaker) return;
    k->vp.speaker = 1;
    k->spk_why = why;
    k->rev++;
}

void kar_render(kar_t *k, const int16_t *mic_in, int16_t *out, int frames)
{
    const double t_in = mono_us();
    rt_sync(k);
    link_in(k);
    k->frames_rendered += (uint64_t)(frames > 0 ? frames : 0);
    if (k->autokey && !k->key_user && k->cur) {      /* the autotune in the song's key, as it goes */
        const kar_song *s = k->cur;
        const int k0 = atomic_load_explicit(&s->key_ready, memory_order_acquire)
                       ? kf_key_at(&s->keymap, (uint32_t)((uint64_t)k->pos * 1000u / KAR_SR)) : -1;
        const int key = k0 < 0 ? -1 : k0 / 12 * 12 + (k0 % 12 + k->key_shift + 12) % 12;   /* as the shifted track has it */
        if (key != k->key_applied) {
            k->key_applied = key;
            if (key < 0) k->vp.scale = VT_SCALE_CHROMATIC;
            else { k->vp.root = key % 12; k->vp.scale = key < 12 ? VT_SCALE_MAJOR : VT_SCALE_MINOR; }
            k->rev++;
        }
    }
    /* and the harmony on the song's chords (even with a key of the user's: the chords are the music's) */
    k->vp.chord = -1;
    if (k->autokey && k->cur && atomic_load_explicit(&k->cur->key_ready, memory_order_acquire))
    {
        const int c = kf_chord_at(k->cur->chords, k->cur->n_chords, (uint32_t)((uint64_t)k->pos * 1000u / KAR_SR), &k->chord_hint);
        k->vp.chord = c < 0 ? -1 : c / 12 * 12 + (c % 12 + k->key_shift + 12) % 12;
    }
    {   /* the echo on the song's beat: each time to the nearest note length (the preset's are the guide) */
        vocal_params vp = k->vp;
        const float bpm = k->echosync ? song_bpm(k->cur) : 0.0f;
        vp.echo_ms_l = kar_echo_sync(vp.echo_ms_l, bpm);
        vp.echo_ms_r = kar_echo_sync(vp.echo_ms_r, bpm);
        vocal_set(&k->vocal, &vp);
    }
    if (k->spk.on != k->vp.speaker) { spk_set(&k->spk, k->vp.speaker); k->spk_seen = 0; }
    const float vg_goal = k->mic_mute ? 0.0f : (k->mix < 0.5f ? 2.0f * k->mix : 1.0f);
    const float tg_goal = k->mix > 0.5f ? 2.0f * (1.0f - k->mix) : 1.0f;
    const float gsm = kar_onepole_coef(20.0f, k->sr);
    const float env_a = kar_onepole_coef(5.0f, k->sr), env_r = kar_onepole_coef(120.0f, k->sr);

    int done = 0, fin = 0;
    while (done < frames) {
        int n = frames - done;
        if (n > KAR_MAX_BLOCK) n = KAR_MAX_BLOCK;
        const int16_t *mi = mic_in ? mic_in + 2 * done : NULL;
        int raw = 0;
        for (int i = 0; i < n; i++) {
            k->mic[i] = mi ? (mi[2 * i] + mi[2 * i + 1]) * (0.5f / 32768.0f) : 0.0f;
            if (mi) {
                const int a = abs(mi[2 * i]) > abs(mi[2 * i + 1]) ? abs(mi[2 * i]) : abs(mi[2 * i + 1]);
                if (a > raw) raw = a;
            }
        }
        {   /* the pads' mic meter: what the vocal chain is fed, and the converter clipping */
            const float lv = raw * (1.0f / 32768.0f) * k->vocal.in_gain;
            k->mic_lvl = kar_flush(lv > k->mic_lvl ? lv : k->mic_lvl * expf(-(float)n / (0.3f * k->sr)));
            if (raw >= MIC_CLIP) k->mic_clip = (int)k->sr;
            else if (k->mic_clip > 0) k->mic_clip -= n;
        }
        if (k->spk.on) spk_gate(&k->spk, k->mic, n, k->vocal.in_gain);
        vocal_process(&k->vocal, k->mic, k->vl, k->vr, n);
        if (k->vocal.meter_voiced) {      /* the tuner pads: steady, not one block's reading */
            const float c = k->vocal.meter_cents;
            if (!k->cents_on || fabsf(c - k->cents_avg) > 50.0f) k->cents_avg = c;   /* a new note, or across the half-step */
            else k->cents_avg += (1.0f - expf(-(float)n / (0.15f * k->sr))) * (c - k->cents_avg);
            k->cents_on = 1;
        } else k->cents_on = 0;
        k->spk.voice_hz = k->vocal.meter_voiced && k->vocal.meter_midi > 0.0f ? 440.0f * exp2f((k->vocal.meter_midi - 69.0f) / 12.0f) : 0.0f;
        if (k->spk.on) spk_process(&k->spk, k->vl, k->vr, n);
        else spk_watch(&k->spk, k->vl, k->vr, n);          /* only listens: counts warnings for the UI */

        kar_song *s = k->cur;
        uint32_t ready = s ? atomic_load_explicit(&s->frames_ready, memory_order_acquire) : 0;
        int sdone = s ? atomic_load_explicit(&s->done, memory_order_acquire) : 0;
        uint32_t total = s ? song_total(s) : 0;
        k->buffering = 0;
        const uint32_t p0 = k->pos;
        k->mel_want = s && s->mel ? pct(k->vocut) : 0;
        {   /* the melody's share taken off glides there in MEL_GLIDE_S */
            const float to = (float)k->mel_want * 0.01f, step = (float)n / (MEL_GLIDE_S * k->sr);
            k->mel_n = n;
            k->mel_c0 = k->mel_c;
            k->mel_c = fabsf(to - k->mel_c) <= step ? to : k->mel_c + (to > k->mel_c ? step : -step);
            k->mel_c1 = k->mel_c;
        }
        const int nv = s && (k->playing || k->play_gain > 0.0f) ? track_fetch(k, s, ready, n) : 0;
        for (int i = 0; i < n; i++) {
            float tl = 0.0f, tr = 0.0f;
            float goal = k->playing ? 1.0f : 0.0f;
            if (k->play_gain < goal) { k->play_gain += 1.0f / FADE_FRAMES; if (k->play_gain > goal) k->play_gain = goal; }
            else if (k->play_gain > goal) { k->play_gain -= 1.0f / FADE_FRAMES; if (k->play_gain < goal) k->play_gain = goal; }
            if (s && (k->playing || k->play_gain > 0.0f)) {
                if (sdone && k->pos >= total) {
                    if (k->playing) { k->playing = 0; k->ended = 1; k->rev++; fin = 1; }
                    k->play_gain = 0.0f;
                } else if (k->pos - p0 < (uint32_t)nv) {
                    tl = k->trl[k->pos - p0] * k->play_gain;
                    tr = k->trr[k->pos - p0] * k->play_gain;
                    k->pos++;
                } else {
                    k->buffering = 1;                          /* not decoded (or shifted) this far yet */
                }
            }
            if (!k->playing && k->play_gain <= 0.0f && k->stop_pending) { k->pos = 0; k->stop_pending = 0; k->sh_src = -1; }
            float a = fabsf(tl) + fabsf(tr);
            k->track_env += (a > k->track_env ? env_a : env_r) * (a - k->track_env);
            k->ol[i] = tl;                                 /* the music, for the blend */
            k->orr[i] = tr;
        }
        /* the song's singer turned down (does nothing at 0, or on a mono song) */
        if (s != k->vc_song) { k->vc_song = s; vc_new_song(&k->vc); }
        vc_set(&k->vc, s && s->mel ? 0.0f : k->vocut);         /* a MIDI song's melody went above instead */
        vc_process(&k->vc, k->ol, k->orr, n);
        if (k->sh_xf_left > 0 && k->pos >= p0) {
            k->sh_xf_left -= (int)(k->pos - p0);
            if (k->sh_xf_left < 0) k->sh_xf_left = 0;
        }
        /* auto blend: ducks the music's word band in place, and gives the voice's level */
        k->blend.boost_max = k->vp.speaker ? BLEND_SPEAKER_DB : BLEND_RANGE_DB;
        k->blend.cut_max = k->vp.speaker ? BLEND_SPEAKER_CUT_DB : 0.0f;
        const float vauto = blend_process(&k->blend, k->blend_on, k->mic_mute ? 0.0f : k->vocal.meter_in_rms,
                                          k->vocal.meter_voiced, k->ol, k->orr, n);
        duel_turn(k);
        if (s && k->playing && !k->buffering) {          /* the score: on a note, in tune; singing the words */
            const float dt = (float)n / k->sr;
            kar_score_acc *const sc = &k->sc[k->side];
            if (k->blend.singing) k->sc_hold = SING_HOLD_S;
            else if (k->sc_hold > 0.0f) k->sc_hold -= dt;
            if (k->blend.singing && k->vocal.meter_voiced && k->cents_on) {
                sc->voiced += dt;
                sc->tune += dt * kar_score_acc_cents(k->cents_avg);
            }
            if (atomic_load_explicit(&k->pad_words, memory_order_relaxed)) {
                sc->words += dt;
                if (k->sc_hold > 0.0f) sc->words_sung += dt;
            }
            if (s->n_notes) {
                const uint32_t ms = (uint32_t)((uint64_t)k->pos * 1000u / KAR_SR);
                kn_feed(&k->kn[k->side], s->notes, s->n_notes, ms > SCORE_LAG_MS ? ms - SCORE_LAG_MS : 0u, dt, k->blend.singing,
                        k->vocal.meter_voiced, k->vocal.meter_midi - (float)k->key_shift, kn_level_st[k->level]);
            }
            score_lines(k, s);
        }
        float tpk = 0.0f, opk = 0.0f;
        for (int i = 0; i < n; i++) {
            k->vgain += gsm * (vg_goal - k->vgain);
            k->tgain += gsm * (tg_goal - k->tgain);
            const float tl = k->ol[i] * k->tgain, tr = k->orr[i] * k->tgain;
            tpk = fmaxf(tpk, fmaxf(fabsf(tl), fabsf(tr)));
            k->bl_in[i] = 0.5f * (tl + tr);
            k->ol[i] = k->vl[i] * k->vgain * vauto + tl;
            k->orr[i] = k->vr[i] * k->vgain * vauto + tr;
        }
        /* listening for loudspeakers (the mic is as it came in: the gate only works in speaker mode) */
        if (k->playing && mi && k->spk_auto && !k->spk_user && !k->vp.speaker && !k->mic_mute) bl_feed(&k->bl, k->mic, k->bl_in, n);
        lim_process(&k->lim, k->ol, k->orr, n);
        trace_block(k, mi, n, k->vgain * vauto, t_in);
        for (int i = 0; i < n; i++) opk = fmaxf(opk, fmaxf(fabsf(k->ol[i]), fabsf(k->orr[i])));
        {   /* the web page's meters */
            const float fall = expf(-(float)n / (0.3f * k->sr));
            k->trk_lvl = kar_flush(fmaxf(tpk, k->trk_lvl * fall));
            k->out_lvl = kar_flush(fmaxf(opk, k->out_lvl * fall));
        }
        for (int i = 0; i < n; i++) {
            out[2 * (done + i)] = (int16_t)lrintf(k->ol[i] * 32767.0f);
            out[2 * (done + i) + 1] = (int16_t)lrintf(k->orr[i] * 32767.0f);
        }
        if (atomic_load_explicit(&k->rec_state, memory_order_relaxed) == REC_ON) {
            for (int i = 0; i < n && k->rec_pos < REC_FRAMES; i++, k->rec_pos++) {
                int16_t *d = k->rec + 4 * (size_t)k->rec_pos;
                d[0] = mi ? mi[2 * i] : 0;
                d[1] = mi ? mi[2 * i + 1] : 0;
                d[2] = out[2 * (done + i)];
                d[3] = out[2 * (done + i) + 1];
            }
            if (k->rec_pos >= REC_FRAMES) atomic_store_explicit(&k->rec_state, REC_FULL, memory_order_release);
        }
        done += n;
    }
    {
        const int vm = k->vocut > 0.0f && !(k->cur && k->cur->mel) && vc_mono_heard(&k->vc);
        if (vm != k->vc_mono_seen) { k->vc_mono_seen = vm; k->rev++; }
    }
    if (k->cut_left > 0) {
        k->cut_left -= frames;
        if (k->cut_left <= 0 && k->cur && k->cur->gen == k->cut_gen) send_cmd(k, KAR_CMD_VOCUT, pct(k->vocut), (int)k->cut_gen);
    }
    if (fin) {
        score_finish(k);
        if (k->q_n) k->q_wait = KAR_QUEUE_GAP_S * KAR_SR;
    } else if (k->q_wait >= 0) {
        k->q_wait -= frames;
        if (k->q_wait <= 0) queue_next(k);
    }
    if (k->watch_left > 0) {
        atomic_store_explicit(&k->m_mic, (int)lrintf(kar_lin_to_db(k->mic_lvl) * 10.0f), memory_order_relaxed);
        atomic_store_explicit(&k->m_clip, k->mic_clip > 0, memory_order_relaxed);
        atomic_store_explicit(&k->m_gate, k->spk.on ? k->spk.gate_g > 0.5f : -1, memory_order_relaxed);
        atomic_store_explicit(&k->m_voiced, k->vocal.meter_voiced, memory_order_relaxed);
        atomic_store_explicit(&k->m_cents, (int)lrintf(k->cents_avg * 10.0f), memory_order_relaxed);
        atomic_store_explicit(&k->m_midi, (int)lrintf(k->vocal.meter_midi * 10.0f), memory_order_relaxed);
        atomic_store_explicit(&k->m_trk, (int)lrintf(kar_lin_to_db(k->trk_lvl) * 10.0f), memory_order_relaxed);
        atomic_store_explicit(&k->m_out, (int)lrintf(kar_lin_to_db(k->out_lvl) * 10.0f), memory_order_relaxed);
        k->watch_left -= frames;
        atomic_store_explicit(&k->m_on, k->watch_left > 0, memory_order_relaxed);
    }
    if (k->spk.catches != k->spk_seen) { k->spk_seen = k->spk.catches; k->rev++; }   /* the page shows the notches */
    if (k->spk.warns != k->warn_seen) {                                              /* ... and the feedback warning */
        k->warn_seen = k->spk.warns;
        k->rev++;
        speaker_auto(k, SPK_BY_HOWL);
    }
    const uint32_t bh = atomic_load_explicit(&k->bl.hits, memory_order_acquire);
    if (bh != k->bl_seen) { k->bl_seen = bh; speaker_auto(k, SPK_BY_BLEED); }
    {   /* and the auto blend's voice gain, in whole dB */
        const int gdb = (int)lrintf(k->blend.gain_db);
        if (gdb != k->blend_seen_db) { k->blend_seen_db = gdb; k->rev++; }
        const int cdb = (int)lrintf(k->blend.music_db);
        if (cdb != k->blend_seen_cut) { k->blend_seen_cut = cdb; k->rev++; }
    }
    /* health: blocks that waited for the decoder, the slowest render, the hardest limiting */
    if (k->playing && k->buffering) atomic_fetch_add_explicit(&k->h_underrun, 1, memory_order_relaxed);
    if (k->mic_clip > (int)k->sr - frames) atomic_fetch_add_explicit(&k->h_clip, 1, memory_order_relaxed);
    const int gate = k->spk.on && k->spk.gate_g > 0.5f;
    if (gate != k->gate_was) { k->gate_was = gate; atomic_fetch_add_explicit(&k->h_gate, 1, memory_order_relaxed); }
    atomic_store_explicit(&k->h_spk, k->vp.speaker ? 1 + k->spk_why : 0, memory_order_relaxed);
    atomic_store_explicit(&k->h_howls, k->spk.catches, memory_order_relaxed);
    const uint32_t us = (uint32_t)(mono_us() - t_in);
    if (us > atomic_load_explicit(&k->h_render_us, memory_order_relaxed))
        atomic_store_explicit(&k->h_render_us, us, memory_order_relaxed);
    const uint32_t lm = (uint32_t)(k->lim.gr_min * 1000.0f);
    if (lm < atomic_load_explicit(&k->h_lim_milli, memory_order_relaxed))
        atomic_store_explicit(&k->h_lim_milli, lm, memory_order_relaxed);
    k->lim.gr_min = 1.0f;
    atomic_store_explicit(&k->sh_want, k->key_shift, memory_order_relaxed);
    atomic_store_explicit(&k->mc_want, k->mel_want, memory_order_relaxed);
    atomic_store_explicit(&k->sh_using, k->sh_src, memory_order_relaxed);
    atomic_store_explicit(&k->pub_pos, k->pos, memory_order_relaxed);
    atomic_store_explicit(&k->pub_gen, k->cur ? k->cur->gen : 0u, memory_order_release);
    link_out(k);
    rt_end(k);
}

/* ---------------------------------------------------------------- params */
static int parse_enum(const char *val, const char *const *names, int n)
{
    for (int i = 0; i < n; i++) if (kar_strcasecmp(val, names[i]) == 0) return i;
    char *end;
    long v = strtol(val, &end, 10);
    if (end != val && *end == '\0' && v >= 0 && v < n) return (int)v;
    return -1;
}

static int parse_num(const char *val, float *out)
{
    char *end;
    double v = strtod(val, &end);
    if (end == val) return -1;
    *out = (float)v;
    return 0;
}

/* the Vocal cut was moved by hand: save it for this song once it rests */
static void cut_touched(kar_t *k)
{
    if (k->restoring || !k->cur) return;
    k->cut_left = CUT_HOLD_S * KAR_SR;
    k->cut_gen = k->cur->gen;
}

static int set_pct(float *dst, const char *val)
{
    float v;
    if (parse_num(val, &v) != 0) return -1;
    *dst = kar_clampf(v / 100.0f, 0.0f, 1.0f);
    return 0;
}

static int set_param_rt(kar_t *k, const char *key, const char *val)
{
    float f;
    int i;
    if (!strcmp(key, "key")) {
        if (parse_num(val, &f) != 0) return -1;
        k->key_shift = (int)lrintf(kar_clampf(f, -6.0f, 6.0f));
    } else if (!strcmp(key, "preset")) {
        const char *names[KAR_PRESETS];
        for (int j = 0; j < KAR_PRESETS; j++) names[j] = kar_presets[j].name;
        if ((i = parse_enum(val, names, KAR_PRESETS)) < 0) return -1;
        apply_preset(k, i);
    } else if (!strcmp(key, "polish")) { if (set_pct(&k->vp.polish, val)) return -1; }
    else if (!strcmp(key, "tune"))     { if (set_pct(&k->vp.tune, val)) return -1; }
    else if (!strcmp(key, "echo"))     { if (set_pct(&k->vp.echo, val)) return -1; }
    else if (!strcmp(key, "reverb"))   { if (set_pct(&k->vp.reverb, val)) return -1; }
    else if (!strcmp(key, "mix"))      { if (set_pct(&k->mix, val)) return -1; }
    else if (!strcmp(key, "vocut"))    { if (set_pct(&k->vocut, val)) return -1; cut_touched(k); }
    else if (!strcmp(key, "harmony")) {
        /* "Formant -" / "Formant +" were Harmony options before the Formant knob (a saved state may hold them) */
        if (!kar_strcasecmp(val, "Formant -") || !kar_strcasecmp(val, "Formant +")) {
            k->vp.harmony = KAR_HARM_OFF;
            k->vp.formant = val[8] == '-' ? -1.0f : 1.0f;
        } else {
            if ((i = parse_enum(val, kar_harmony_names, KAR_HARM_COUNT)) < 0) return -1;
            k->vp.harmony = i;
        }
    } else if (!strcmp(key, "formant")) {
        if (parse_num(val, &f) != 0) return -1;
        k->vp.formant = kar_clampf(f / 100.0f, -1.0f, 1.0f);
    } else if (!strcmp(key, "mic_mute")) {
        k->mic_mute = (atoi(val) != 0 || !kar_strcasecmp(val, "on"));
    } else if (!strcmp(key, "blend")) {
        k->blend_on = !strcmp(val, "toggle") ? !k->blend_on : (atoi(val) != 0 || !kar_strcasecmp(val, "on"));
    } else if (!strcmp(key, "speaker")) {
        k->vp.speaker = !strcmp(val, "toggle") ? !k->vp.speaker : (atoi(val) != 0 || !kar_strcasecmp(val, "on"));
        k->spk_why = SPK_BY_USER;
        if (!k->restoring) k->spk_user = 1;
    } else if (!strcmp(key, "spkauto")) {
        k->spk_auto = (atoi(val) != 0 || !kar_strcasecmp(val, "on"));
        if (k->spk_auto && !k->restoring) {
            k->spk_user = 0;
            bl_restart(&k->bl);
        }
    } else if (!strcmp(key, "jack")) {
        /* from ui.js: 1 = the Move's own speaker, 0 = something in the output socket. It turns nothing on by itself: the
         * reading is wrong on some Moves ("speaker" with headphones in), so only what the mic hears does. */
        const int own = atoi(val) != 0;
        if (own == k->jack) return 0;
        if (k->jack >= 0) k->spk_user = 0;           /* plugged in or out: what the user wanted was for before */
        k->jack = own;
        if (!own && k->vp.speaker && k->spk_why != SPK_BY_USER) { k->vp.speaker = 0; k->spk_why = SPK_BY_USER; }
        bl_restart(&k->bl);
    } else if (!strcmp(key, "mic_gain")) {
        if (parse_num(val, &f) != 0) return -1;
        k->vp.mic_gain_db = kar_clampf(f, -12.0f, 24.0f);
    } else if (!strcmp(key, "vkey")) {
        if ((i = parse_enum(val, k_root_names, 12)) < 0) return -1;
        k->vp.root = i;
        if (!k->restoring) k->key_user = 1;
    } else if (!strcmp(key, "vscale")) {
        if ((i = parse_enum(val, k_scale_names, 5)) < 0) return -1;
        k->vp.scale = i;
        if (!k->restoring) k->key_user = 1;
    } else if (!strcmp(key, "echosync")) {
        k->echosync = !strcmp(val, "toggle") ? !k->echosync : (atoi(val) != 0 || !kar_strcasecmp(val, "on"));
    } else if (!strcmp(key, "level")) {
        int l = -1;
        for (int i = 0; i < KN_LEVELS; i++) if (!kar_strcasecmp(val, kn_level_names[i])) l = i;
        if (l < 0) return -1;
        k->level = l;
        if (l < k->sc_level || k->kn[0].all + k->kn[1].all <= 0.0f) k->sc_level = l;       /* eased partway: the score is an easy one */
    } else if (!strcmp(key, "duel")) {
        return duel_set(k, !strcmp(val, "toggle") ? !k->duel : atoi(val) != 0);
    } else if (!strcmp(key, "autokey")) {
        k->autokey = !strcmp(val, "toggle") ? !k->autokey : (atoi(val) != 0 || !kar_strcasecmp(val, "on"));
        if (k->autokey && !k->restoring) { k->key_user = 0; k->key_applied = -2; }
    } else if (!strcmp(key, "transport")) {
        /* waiting for the next queued song, or nothing loaded: Play starts it */
        if (k->q_n && (k->q_wait >= 0 || !k->cur) && (!strcmp(val, "play") || !strcmp(val, "toggle"))) {
            queue_next(k);
            return 0;
        }
        k->q_wait = -1;
        if (!strcmp(val, "play")) k->playing = k->cur != NULL;
        else if (!strcmp(val, "pause")) k->playing = 0;
        else if (!strcmp(val, "toggle")) k->playing = k->cur ? !k->playing : 0;
        else if (!strcmp(val, "stop")) {
            /* most of the way through: that counts as singing the song */
            if (k->cur && !k->ended && (float)k->pos >= SCORE_END * (float)song_total(k->cur)) score_finish(k);
            score_reset(k);
            k->playing = 0;
            k->stop_pending = 1;
        }
        else if (!strcmp(val, "restart")) { k->pos = 0; k->play_gain = 0.0f; k->playing = k->cur != NULL; score_reset(k); k->sh_src = -1; }
        else return -1;
        if (k->playing && k->ended) { k->ended = 0; k->pos = 0; k->sh_src = -1; }
    } else if (!strcmp(key, "seek")) {
        if (parse_num(val, &f) != 0 || !k->cur) return -1;
        double fr = (double)f * KAR_SR;
        uint32_t tot = song_total(k->cur);
        k->pos = fr <= 0.0 ? 0u : fr >= tot ? tot : (uint32_t)fr;
        k->play_gain = 0.0f;
        k->sh_src = -1;
        k->sh_xf_left = 0;
        k->ended = 0;
        k->q_wait = -1;
    } else if (!strcmp(key, "play_song") || !strcmp(key, "cue")) {  /* never "load"/"unload": the shim takes those (it swaps the DSP library) */
        int idx = atoi(val);
        if (!k->lib || idx < 0 || idx >= k->lib->count) return -1;
        send_cmd(k, KAR_CMD_LOAD, idx, key[0] == 'p');
        k->who_next[0] = '\0';
        k->q_wait = -1;
    } else if (!strcmp(key, "queue_add")) {
        /* "index|name", the name checked as for delete_song */
        char *end;
        long idx = strtol(val, &end, 10);
        if (end == val || *end != '|' || !k->lib || idx < 0 || idx >= k->lib->count) return -1;
        const kar_entry *e = &k->lib->e[idx];
        if (strcmp(e->name, end + 1) != 0 || k->q_n >= KAR_QUEUE_MAX) return -1;
        queue_push(k, (int)idx, "");
    } else if (!strcmp(key, "queue_remove") || !strcmp(key, "queue_up")) {
        /* "position|index": both must match, so a queue that has since moved is left alone */
        char *end;
        long j = strtol(val, &end, 10);
        if (end == val || *end != '|' || j < 0 || j >= k->q_n || atol(end + 1) != k->q_idx[j]) return -1;
        if (key[6] == 'r') queue_drop(k, (int)j);
        else if (j > 0) queue_swap(k, (int)j);
    } else if (!strcmp(key, "queue_clear")) {
        k->q_n = 0;
        k->q_wait = -1;
    } else if (!strcmp(key, "queue_next")) {
        if (!k->q_n) return -1;
        queue_next(k);
    } else if (!strcmp(key, "cast")) {                   /* the lyrics on a TV, from the Move's screen */
        if (!strcmp(val, "find")) lk_cast(k->link, LK_DO_FIND, 0);
        else if (!strcmp(val, "stop")) lk_cast(k->link, LK_DO_STOP, 0);
        else if (!strncmp(val, "start:", 6) && val[6] >= '0' && val[6] < '0' + LK_TVS && !val[7]) lk_cast(k->link, LK_DO_START, val[6] - '0');
        else if (!strncmp(val, "code:", 5) && strlen(val) == 9 && strspn(val + 5, "0123456789") == 4) lk_cast(k->link, LK_DO_CODE, atoi(val + 5));
        else if (!strcmp(val, "lyrics")) lk_cast(k->link, LK_DO_LYRICS, 0);
        else if (!strcmp(val, "art")) lk_cast(k->link, LK_DO_ART, 0);
        else return -1;
        return 0;
    } else if (!strcmp(key, "watch")) {
        k->watch_left = KAR_WATCH_S * KAR_SR;
        atomic_store_explicit(&k->m_on, 1, memory_order_relaxed);
        return 0;                                        /* nothing the page shows has changed: no rev */
    } else if (!strcmp(key, "reset")) {
        /* Move's knobs don't push: Shift + touch sends this. Key and Mix go to centre, the rest to the preset's value. */
        const kar_preset *p = &kar_presets[k->preset];
        if (!strcmp(val, "key")) k->key_shift = 0;
        else if (!strcmp(val, "mix")) k->mix = 0.5f;
        else if (!strcmp(val, "vocut")) { k->vocut = 0.0f; cut_touched(k); }
        else if (!strcmp(val, "polish")) k->vp.polish = p->polish;
        else if (!strcmp(val, "tune")) k->vp.tune = p->tune;
        else if (!strcmp(val, "harmony")) k->vp.harmony = p->harmony;
        else if (!strcmp(val, "formant")) k->vp.formant = p->formant;
        else if (!strcmp(val, "echo")) k->vp.echo = p->echo;
        else if (!strcmp(val, "reverb")) k->vp.reverb = p->reverb;
        else if (!strcmp(val, "preset")) apply_preset(k, k->preset);
        else if (!strcmp(val, "mic_gain")) k->vp.mic_gain_db = 0.0f;
        else return -1;
    } else if (!strcmp(key, "delete_song")) {
        /* "index|name": the name must match, so a list that has since changed can't delete another song */
        char *end;
        long idx = strtol(val, &end, 10);
        if (end == val || *end != '|' || !k->lib || idx < 0 || idx >= k->lib->count) return -1;
        const kar_entry *e = &k->lib->e[idx];
        if (strcmp(e->name, end + 1) != 0 || atomic_load_explicit(&k->del_pending, memory_order_acquire)) return -1;
        memcpy(k->del_path, e->path, sizeof(k->del_path));
        if (e->kind != KAR_KIND_ZIP) memcpy(k->del_cdg, e->cdg_path, sizeof(k->del_cdg));
        else k->del_cdg[0] = '\0';
        atomic_store_explicit(&k->del_pending, 1, memory_order_release);
    } else if (!strcmp(key, "mic_clash")) {
        char *end;
        long c = strtol(val, &end, 10);
        if (end == val || *end != ',') return -1;
        k->mic_clash = (int)(c & 15);
        k->mic_clash_muted = (int)(strtol(end + 1, NULL, 10) & 15);
    } else if (!strcmp(key, "clash_mute")) {
        k->mute_req++;
    } else if (!strcmp(key, "mic_test")) {
        if (!k->rec || atomic_load_explicit(&k->rec_state, memory_order_acquire) != REC_IDLE) return -1;
        k->rec_vp = k->vp;
        k->rec_mix = k->mix;
        k->rec_blend = k->blend_on;
        k->rec_preset = k->preset;
        k->rec_mute = k->mic_mute;
        k->rec_pos = 0;
        atomic_store_explicit(&k->rec_state, REC_ON, memory_order_release);
    } else if (!strcmp(key, "rescan")) {
        send_cmd(k, KAR_CMD_RESCAN, 0, 0);
    } else if (!strcmp(key, "state")) {
        /* restore: a flat JSON object of the keys above */
        const char *p = val;
        while ((p = strchr(p, '"')) != NULL) {
            char kk[32], vv[64];
            const char *ke = strchr(p + 1, '"');
            if (!ke || ke - p - 1 >= (long)sizeof(kk)) break;
            memcpy(kk, p + 1, (size_t)(ke - p - 1));
            kk[ke - p - 1] = '\0';
            const char *c = ke + 1;
            while (*c == ' ' || *c == ':') c++;
            const char *ve;
            if (*c == '"') { c++; ve = strchr(c, '"'); } else { ve = c; while (*ve && *ve != ',' && *ve != '}') ve++; }
            if (!ve || ve - c >= (long)sizeof(vv)) break;
            memcpy(vv, c, (size_t)(ve - c));
            vv[ve - c] = '\0';
            if (strcmp(kk, "preset") == 0) set_param_rt(k, kk, vv);    /* first, so later keys override it */
            p = (*ve == '"') ? ve + 1 : ve;
        }
        p = val;
        const char *why = strstr(val, "\"spkWhy\":\"");    /* speaker mode had turned itself on: it may be headphones now */
        const int itself = why && why[10] != '0';
        k->restoring = 1;
        while ((p = strchr(p, '"')) != NULL) {
            char kk[32], vv[64];
            const char *ke = strchr(p + 1, '"');
            if (!ke || ke - p - 1 >= (long)sizeof(kk)) break;
            memcpy(kk, p + 1, (size_t)(ke - p - 1));
            kk[ke - p - 1] = '\0';
            const char *c = ke + 1;
            while (*c == ' ' || *c == ':') c++;
            const char *ve;
            if (*c == '"') { c++; ve = strchr(c, '"'); } else { ve = c; while (*ve && *ve != ',' && *ve != '}') ve++; }
            if (!ve || ve - c >= (long)sizeof(vv)) break;
            memcpy(vv, c, (size_t)(ve - c));
            vv[ve - c] = '\0';
            static const char *const restorable[] = { "key", "polish", "tune", "harmony", "formant", "echo", "reverb", "mix", "vocut",
                                                      "mic_mute", "mic_gain", "vkey", "vscale", "speaker", "blend", "autokey",
                                                      "echosync", "level", "spkauto" };
            for (size_t j = 0; j < sizeof(restorable) / sizeof(restorable[0]); j++)
                if (strcmp(kk, restorable[j]) == 0 && !(itself && !strcmp(kk, "speaker"))) set_param_rt(k, kk, vv);
            p = (*ve == '"') ? ve + 1 : ve;
        }
        k->restoring = 0;
    } else {
        return -1;
    }
    k->rev++;
    return 0;
}

int kar_set_param(kar_t *k, const char *key, const char *val)
{
    rt_sync(k);
    int rc = (key && val) ? set_param_rt(k, key, val) : -1;
    rt_end(k);
    return rc;
}


/* ---------------------------------------------------------------- the phone queue's commands (RT) */
static int queue_find(const kar_t *k, uint32_t id)
{
    for (int j = 0; j < k->q_n; j++) if (k->q_id[j] == id) return j;
    return -1;
}

static int link_cmd(kar_t *k, const lk_cmd *c, uint32_t *id)
{
    char t[24];
    int j;
    switch (c->op) {
    case LK_PARAM:   return set_param_rt(k, c->key, c->val) == 0;
    case LK_PLAY:    return set_param_rt(k, "transport", "play") == 0;
    case LK_PAUSE:   return set_param_rt(k, "transport", "pause") == 0;
    case LK_STOP:    return set_param_rt(k, "transport", "stop") == 0;
    case LK_RESTART: return set_param_rt(k, "transport", "restart") == 0;
    case LK_SKIP:    return set_param_rt(k, k->q_n ? "queue_next" : "transport", k->q_n ? "1" : "stop") == 0;
    case LK_QCLEAR:  return set_param_rt(k, "queue_clear", "1") == 0;
    case LK_RESCAN:  return set_param_rt(k, "rescan", "1") == 0;
    case LK_SEEK:
        snprintf(t, sizeof(t), "%d.%03d", c->n / 1000, c->n % 1000);
        return set_param_rt(k, "seek", t) == 0;
    case LK_LOAD:
    case LK_QADD:
        /* the list may have changed since the link looked: the id must still be there */
        if (!k->lib || c->n < 0 || c->n >= k->lib->count || k->lib->e[c->n].id != c->song) return 0;
        if (c->op == LK_QADD) {
            if (!(*id = queue_push(k, c->n, c->val))) return 0;
        } else {
            send_cmd(k, KAR_CMD_LOAD, c->n, 1);
            snprintf(k->who_next, sizeof(k->who_next), "%.*s", LK_WHO - 1, c->val);
            k->q_wait = -1;
        }
        break;
    case LK_QREMOVE:
        if ((j = queue_find(k, c->id)) < 0) return 0;
        queue_drop(k, j);
        break;
    case LK_QMOVE:
        if ((j = queue_find(k, c->id)) < 0) return 0;
        for (; j > c->n && j > 0; j--) queue_swap(k, j);
        for (; j < c->n && j < k->q_n - 1; j++) queue_swap(k, j + 1);
        break;
    case LK_JOIN:
        memcpy(k->join_url, c->val, sizeof(k->join_url));
        memcpy(k->join_pin, c->key, sizeof(k->join_pin));
        if (!k->join_url[0]) k->cast_state = LK_CAST_OFF;            /* nobody there to cast */
        break;
    case LK_TV:                                                      /* one at a time, from 0; LK_CAST_LIST follows */
        if (c->n >= LK_TVS) return 0;
        memcpy(k->tv[c->n], c->val, sizeof(k->tv[0]));
        k->tv_n = c->n + 1;
        break;
    case LK_CAST:
        if (c->n == LK_CAST_FINDING) k->tv_n = 0;
        k->cast_state = c->n;
        memcpy(k->cast_text, c->val, sizeof(k->cast_text));
        break;
    case LK_FIND:
        if (c->n < 0 || c->n > 1) return 0;
        if (!strcmp(k->find_text[c->n], c->val)) return 1;          /* nothing new: no rev */
        memcpy(k->find_text[c->n], c->val, sizeof(k->find_text[0]));
        break;
    default: return 0;
    }
    k->rev++;
    return 1;
}

static void link_in(kar_t *k)
{
    lk_cmd c;
    for (int i = 0; i < 4 && lk_pop(k->link, &c); i++) {
        uint32_t id = 0;
        const int ok = link_cmd(k, &c, &id);
        lk_ack_push(k->link, c.seq, ok, id);
    }
}

/* a new snapshot, when something in it has changed (a couple of KB copied, never every block) */
static void link_out(kar_t *k)
{
    if (!k->link) return;
    const kar_song *s = k->cur;
    const int moving = k->playing && !k->buffering;
    lk_pos(k->link, s ? s->gen : 0u, (uint32_t)((uint64_t)k->pos * 1000u / KAR_SR), moving);
    if (lk_live_on(k->link)) {
        lk_livev v = { .on = moving && k->blend.singing && k->cents_on, .cents = (int)lrintf(k->cents_avg),
                       .keyed = k->vp.scale != VT_SCALE_CHROMATIC };
        score_now(k, k->side, SCORE_LIVE_S, KN_MIN_S, &v.score, &v.tune, &v.words, &v.notes);
        v.a = v.b = -1;
        if (k->duel) {
            int t, w, o;
            score_now(k, 0, SCORE_LIVE_S, KN_MIN_S, &v.a, &t, &w, &o);
            score_now(k, 1, SCORE_LIVE_S, KN_MIN_S, &v.b, &t, &w, &o);
        }
        v.hit = moving && k->kn[k->side].hitting;
        v.sung = moving && k->blend.singing && k->vocal.meter_voiced ? k->vocal.meter_midi - (float)k->key_shift : 0.0f;
        const uint32_t ms = (uint32_t)((uint64_t)k->pos * 1000u / KAR_SR);
        if (v.hit != k->lv_hit || fabsf(v.sung - k->lv_sung) > 0.4f || ms < k->lv_since) {
            k->lv_hit = v.hit;
            k->lv_sung = v.sung;
            k->lv_since = ms;
        }
        v.since_ms = k->lv_since;
        v.line = k->line_id;
        v.q = k->line_q;
        v.run = k->line_run;
        /* the stars fill as the song goes by: what there is so far of the score it will be */
        v.stars = s && !k->duel && v.score > 0 && atomic_load_explicit(&s->lines_ready, memory_order_acquire) ?
                  kl_stars10((float)v.score * kl_progress(&k->kw, (const uint32_t (*)[2])s->lines, s->n_lines, s->lines_ms)) : 0;
        lk_live(k->link, &v);
    }
    const uint32_t dur = s ? (uint32_t)((uint64_t)song_total(s) * 1000u / KAR_SR) : 0u;
    const int secs = queue_secs(k);
    const int ahead = s && atomic_load_explicit(&s->turns_ready, memory_order_acquire);
    if (k->snap_on && k->snap_rev == k->rev && k->snap_dur == dur && k->snap_secs == secs && k->snap_buf == k->buffering && k->snap_ahead == ahead) return;
    k->snap_on = 1;
    k->snap_rev = k->rev;
    k->snap_dur = dur;
    k->snap_secs = secs;
    k->snap_buf = k->buffering;
    k->snap_ahead = ahead;
    lk_snap *o = &k->snap;
    o->gen = s ? s->gen : 0u;
    o->song = s ? s->id : 0u;
    o->cdg = k->web_cdg_seen;
    o->dur_ms = dur;
    o->playing = k->playing;
    o->buffering = k->buffering;
    o->loading = k->status_loading;
    o->ended = k->ended;
    o->q_secs = secs;
    o->preset = kar_presets[k->preset].name;
    o->harmony = kar_harmony_names[k->vp.harmony];
    o->key = k->key_shift;
    o->polish = pct(k->vp.polish);
    o->tune = pct(k->vp.tune);
    o->formant = pct(k->vp.formant);
    o->echo = pct(k->vp.echo);
    o->reverb = pct(k->vp.reverb);
    o->mix = pct(k->mix);
    o->vocut = pct(k->vocut);
    o->vocut_mel = k->cur && k->cur->mel;
    o->mic_mute = k->mic_mute;
    o->mic_gain = (int)lrintf(k->vp.mic_gain_db);
    o->speaker = k->vp.speaker;
    o->blend = k->blend_on;
    o->autokey = k->autokey;
    o->echosync = k->echosync;
    o->level = kn_level_names[k->level];
    o->best = s ? s->best[best_slot(s, k->level)] : -1;
    o->score_id = k->score_id;
    o->score = k->score;
    o->score_tune = k->score_tune;
    o->score_words = k->score_words;
    o->score_notes = k->score_notes;
    o->score_level = kn_level_names[k->score_level];
    o->score_best = k->score_best;
    o->score_new = k->score_new;
    o->score_a = k->score_a;
    o->score_b = k->score_b;
    o->score_bonus = k->score_bonus;
    o->score_stars = kl_stars10((float)k->score) / 10;
    o->turns_n = k->duel && ahead ? s->n_turns : 0;
    if (o->turns_n) memcpy(o->turns, s->turns, (size_t)o->turns_n * sizeof(o->turns[0]));
    o->breaks_n = ahead ? s->n_breaks : 0;
    if (o->breaks_n) memcpy(o->breaks, s->breaks, (size_t)o->breaks_n * sizeof(o->breaks[0]));
    if (s) memcpy(o->name, s->name, sizeof(o->name)); else o->name[0] = '\0';
    memcpy(o->msg, k->status_copy, sizeof(o->msg));
    memcpy(o->who, k->who, sizeof(o->who));
    memcpy(o->score_who, k->score_who, sizeof(o->score_who));
    o->q_n = k->q_n;
    for (int j = 0; j < k->q_n; j++) {
        o->q[j].id = k->q_id[j];
        o->q[j].song = k->lib && k->q_idx[j] >= 0 && k->q_idx[j] < k->lib->count ? k->lib->e[k->q_idx[j]].id : 0u;
        memcpy(o->q[j].who, k->q_who[j], sizeof(o->q[j].who));
    }
    lk_publish(k->link, o);
}

/* who is singing now, then each queued song's singer, joined by sep */
static int singers(const kar_t *k, char *buf, int len, const char *sep)
{
    int n = snprintf(buf, (size_t)len, "%s", k->who);
    for (int j = 0; j < k->q_n && n >= 0 && n < len; j++) n += snprintf(buf + n, (size_t)(len - n), "%s%s", sep, k->q_who[j]);
    return n;
}

static int get_param_rt(kar_t *k, const char *key, char *buf, int len)
{
    kar_song *s = k->cur;
    float pos_s = (float)k->pos / KAR_SR;
    float dur_s = s ? (float)song_total(s) / KAR_SR : 0.0f;
    int n;
    if (!strcmp(key, "module_id")) n = snprintf(buf, (size_t)len, "tinykaraoke");
    else if (!strcmp(key, "status")) {
        /* compact line for ui.js, polled often */
        n = snprintf(buf, (size_t)len, "%u|%d|%.3f|%.3f|%d|%d|%d|%d|%d|%s",
                     k->rev, k->playing, pos_s, dur_s, k->buffering, k->status_loading,
                     s ? s->lib_index : -1, k->lib ? k->lib->count : 0, k->ended, k->status_copy);
    } else if (!strcmp(key, "song_count")) n = snprintf(buf, (size_t)len, "%d", k->lib ? k->lib->count : 0);
    else if (!strncmp(key, "song:", 5)) {
        int i = atoi(key + 5);
        if (!k->lib || i < 0 || i >= k->lib->count) return -1;
        n = snprintf(buf, (size_t)len, "%s", k->lib->e[i].name);
    } else if (!strncmp(key, "jump:", 5)) {
        /* "jump:<i>" / "jump:-<i>": the next letter's first song, or the letter before's (kar_letter_jump) */
        const int back = key[5] == '-', i = atoi(key + 5 + back);
        if (!k->lib || i < 0 || i >= k->lib->count) return -1;
        n = snprintf(buf, (size_t)len, "%d", kar_letter_jump(k->lib, i, back ? -1 : 1));
    } else if (!strncmp(key, "songkey:", 8)) {
        /* a song's key: "Am", "" none, "?" not found yet */
        int i = atoi(key + 8);
        if (!k->lib || i < 0 || i >= k->lib->count) return -1;
        const int kk = atomic_load_explicit(&k->lib->keys[i], memory_order_relaxed);
        n = snprintf(buf, (size_t)len, "%s", kk == KAR_KEY_UNKNOWN ? "?" : kf_name(kk));
    } else if (!strcmp(key, "song_name")) n = snprintf(buf, (size_t)len, "%s", s ? s->name : "");
    else if (!strcmp(key, "meters")) {
        vocal_t *v = &k->vocal;
        n = snprintf(buf, (size_t)len, "%.1f|%d|%.0f|%.2f|%.3f|%.3f",
                     kar_lin_to_db(sqrtf(v->meter_in_rms)), v->meter_voiced, v->meter_cents, v->meter_midi,
                     k->track_env * 0.5f, v->meter_out_peak);
        v->meter_out_peak = 0.0f;
    } else if (!strcmp(key, "pads")) {
        /* mic dB | clipped in the last second | gate (-1 speaker mode off, 0 closed, 1 open) | howls caught |
         * voiced | cents from the nearest in-key note | count-in pads | line sung (0..1000, -1 none) |
         * auto blend: voice gain dB, music word band dB (0 when off) | feedback warnings (speaker mode off) |
         * the music's cut in speaker mode, dB | what turned speaker mode on (SPK_BY_*, 0 = the user, or it is off) |
         * a long gap in the singing: ms to the next line, and the gap's length (-1 none) */
        const vocal_t *v = &k->vocal;
        int bl, bn;
        break_at(k, &bl, &bn);
        n = snprintf(buf, (size_t)len, "%.1f|%d|%d|%u|%d|%.0f|%d|%d|%.1f|%.1f|%u|%.1f|%d|%d|%d", kar_lin_to_db(k->mic_lvl), k->mic_clip > 0,
                     k->spk.on ? k->spk.gate_g > 0.5f : -1, k->spk.catches, v->meter_voiced, k->cents_avg,
                     atomic_load_explicit(&k->pad_cue, memory_order_relaxed),
                     atomic_load_explicit(&k->pad_prog, memory_order_relaxed), k->blend.gain_db, blend_duck_db(&k->blend), k->spk.warns,
                     k->blend.music_db, k->spk_why, bl, bn);
    } else if (!strcmp(key, "queue"))
        n = snprintf(buf, (size_t)len, "%d|%d|%s", k->q_n, queue_secs(k),
                     k->q_n && k->lib && k->q_idx[0] < k->lib->count ? k->lib->e[k->q_idx[0]].name : "");
    else if (!strcmp(key, "singers")) n = singers(k, buf, len, "\n");
    else if (!strcmp(key, "join")) n = snprintf(buf, (size_t)len, "%s|%s", k->join_url, k->join_pin);
    else if (!strcmp(key, "cast")) {                     /* LK_CAST_*|text, then each TV's name on a line */
        n = snprintf(buf, (size_t)len, "%d|%s", k->cast_state, k->cast_text);
        for (int i = 0; i < k->tv_n && n >= 0 && n < len; i++) n += snprintf(buf + n, (size_t)(len - n), "\n%s", k->tv[i]);
    }
    else if (!strcmp(key, "key")) n = snprintf(buf, (size_t)len, "%d", k->key_shift);
    else if (!strcmp(key, "preset")) n = snprintf(buf, (size_t)len, "%s", kar_presets[k->preset].name);
    else if (!strcmp(key, "polish")) n = snprintf(buf, (size_t)len, "%d", pct(k->vp.polish));
    else if (!strcmp(key, "tune")) n = snprintf(buf, (size_t)len, "%d", pct(k->vp.tune));
    else if (!strcmp(key, "harmony")) n = snprintf(buf, (size_t)len, "%s", kar_harmony_names[k->vp.harmony]);
    else if (!strcmp(key, "formant")) n = snprintf(buf, (size_t)len, "%d", pct(k->vp.formant));
    else if (!strcmp(key, "echo")) n = snprintf(buf, (size_t)len, "%d", pct(k->vp.echo));
    else if (!strcmp(key, "reverb")) n = snprintf(buf, (size_t)len, "%d", pct(k->vp.reverb));
    else if (!strcmp(key, "mix")) n = snprintf(buf, (size_t)len, "%d", pct(k->mix));
    else if (!strcmp(key, "vocut")) n = snprintf(buf, (size_t)len, "%d", pct(k->vocut));
    else if (!strcmp(key, "mic_mute")) n = snprintf(buf, (size_t)len, "%d", k->mic_mute);
    else if (!strcmp(key, "mic_gain")) n = snprintf(buf, (size_t)len, "%.0f", k->vp.mic_gain_db);
    else if (!strcmp(key, "speaker")) n = snprintf(buf, (size_t)len, "%d", k->vp.speaker);
    else if (!strcmp(key, "blend")) n = snprintf(buf, (size_t)len, "%d", k->blend_on);
    else if (!strcmp(key, "autokey")) n = snprintf(buf, (size_t)len, "%d", k->autokey);
    else if (!strcmp(key, "level")) n = snprintf(buf, (size_t)len, "%s", kn_level_names[k->level]);
    else if (!strcmp(key, "echosync")) n = snprintf(buf, (size_t)len, "%d", k->echosync);
    else if (!strcmp(key, "echo_ms")) n = snprintf(buf, (size_t)len, "%.0f|%.0f", k->vocal.p.echo_ms_l, k->vocal.p.echo_ms_r);
    else if (!strcmp(key, "chord")) n = snprintf(buf, (size_t)len, "%s", kf_name(k->vp.chord));
    else if (!strcmp(key, "score"))
        /* the last result: id (0 none yet) | score | in tune % | words % (-1 none) | best before (-1 none) | new best |
         * notes % (-1: the song has none) | the level they were judged at | a duel's two scores (-1 none) | who |
         * the points in it for good lines | stars, 0-5 */
        n = snprintf(buf, (size_t)len, "%d|%d|%d|%d|%d|%d|%d|%s|%d|%d|%s|%d|%d", k->score_id, k->score, k->score_tune, k->score_words,
                     k->score_best, k->score_new, k->score_notes, kn_level_names[k->score_level], k->score_a, k->score_b, k->score_who,
                     k->score_bonus, kl_stars10((float)k->score) / 10);
    else if (!strcmp(key, "duel")) {
        /* "0", or 1 | whose turn (0, 1) | ms until the mic passes (-1: not any more) | both scores so far (-1 not yet) | both names */
        char a[DUEL_NAME], b[DUEL_NAME];
        if (!k->duel || !duel_names(k->who, a, b)) n = snprintf(buf, (size_t)len, "0");
        else {
            int sa, sb, t, w, o;
            score_now(k, 0, SCORE_LIVE_S, KN_MIN_S, &sa, &t, &w, &o);
            score_now(k, 1, SCORE_LIVE_S, KN_MIN_S, &sb, &t, &w, &o);
            const uint32_t ms = (uint32_t)((uint64_t)k->pos * 1000u / KAR_SR);
            n = snprintf(buf, (size_t)len, "1|%d|%d|%d|%d|%s|%s", k->side, k->duel_next > ms ? (int)(k->duel_next - ms) : -1, sa, sb, a, b);
        }
    }
    else if (!strcmp(key, "vkey")) n = snprintf(buf, (size_t)len, "%s", k_root_names[k->vp.root]);
    else if (!strcmp(key, "vscale")) n = snprintf(buf, (size_t)len, "%s", k_scale_names[k->vp.scale]);
    else if (!strncmp(key, "lyrics", 6) && (key[6] == '\0' || key[6] == ':')) {
        /* "=" : unchanged since the rev the caller has (or mid-update: ask again) */
        const unsigned have = key[6] == ':' ? (unsigned)strtoul(key + 7, NULL, 10) : 0u;
        const uint32_t s0 = atomic_load_explicit(&k->lyr_seq, memory_order_acquire);
        const uint32_t rev = k->lyr_rev;
        if ((s0 & 1) || (key[6] == ':' && rev == have)) {
            n = snprintf(buf, (size_t)len, "=");
        } else {
            n = snprintf(buf, (size_t)len, "%u|%d|", rev, k->lyr_ink);
            const int tl = k->lyr_len;
            if (n < 0 || tl < 0 || tl >= LYR_MAX || n + tl + 1 > len) return -1;
            memcpy(buf + n, k->lyr_text, (size_t)tl);
            n += tl;
            buf[n] = '\0';
            atomic_thread_fence(memory_order_acquire);
            if (atomic_load_explicit(&k->lyr_seq, memory_order_relaxed) != s0) n = snprintf(buf, (size_t)len, "=");
        }
    }
    else if (!strcmp(key, "rui_poll")) {
        /* Remote UI digest, rev:on:tick:bpm[:devms]; tick = playhead in ms. Byte-stable while stopped. */
        unsigned ms = (unsigned)((double)k->pos * 1000.0 / KAR_SR);
        const float sb = song_bpm(s);
        const int bpm = sb > 0.0f ? (int)lrintf(sb) : 120;
        if (k->playing)
            n = snprintf(buf, (size_t)len, "%u:1:%u:%d:%llu", k->rev, ms, bpm,
                         (unsigned long long)((double)k->frames_rendered * 1000.0 / KAR_SR));
        else
            n = snprintf(buf, (size_t)len, "%u:0:%u:%d", k->rev, ms, bpm);
    } else if (!strcmp(key, "state")) {
        /* flat object of string values: what the Remote UI and the saved state read */
        char name[KAR_NAME_MAX * 2 + 1], msg[2 * sizeof(k->status_copy) + 1];
        /* the song's key: "" no song, "?" still listening, "-" no clear key */
        const char *skey = !s ? "" : !atomic_load_explicit(&s->key_ready, memory_order_acquire) ? "?"
                         : s->keymap.main < 0 ? "-" : kf_name(s->keymap.main);
        char sbpm[16] = "";                            /* the song's tempo, "" unknown */
        if (song_bpm(s) > 0.0f) snprintf(sbpm, sizeof(sbpm), "%.0f", song_bpm(s));
        if (kar_json_escape(name, (int)sizeof(name), s ? s->name : "") < 0) name[0] = '\0';
        if (kar_json_escape(msg, (int)sizeof(msg), k->status_copy) < 0) msg[0] = '\0';
        char queue[KAR_QUEUE_MAX * 7 + 1];             /* the queued songs' places in the list */
        int ql = 0;
        queue[0] = '\0';
        for (int j = 0; j < k->q_n && ql + 7 < (int)sizeof(queue); j++)
            ql += snprintf(queue + ql, sizeof(queue) - (size_t)ql, j ? ",%d" : "%d", k->q_idx[j]);
        char who[(KAR_QUEUE_MAX + 1) * (LK_WHO + 2)];   /* the singers: already free of anything to escape (link.c) */
        singers(k, who, (int)sizeof(who), "\\n");
        n = snprintf(buf, (size_t)len,
                     "{\"rev\":\"%u\",\"key\":\"%d\",\"preset\":\"%s\",\"polish\":\"%d\",\"tune\":\"%d\","
                     "\"harmony\":\"%s\",\"formant\":\"%d\",\"echo\":\"%d\",\"reverb\":\"%d\",\"mix\":\"%d\",\"vocut\":\"%d\",\"vocutMono\":\"%d\",\"vocutMel\":\"%d\",\"mic_mute\":\"%d\","
                     "\"mic_gain\":\"%.0f\",\"speaker\":\"%d\",\"spkauto\":\"%d\",\"spkWhy\":\"%d\",\"blend\":\"%d\",\"blendDb\":\"%d\",\"blendCut\":\"%d\",\"autokey\":\"%d\",\"songKey\":\"%s\",\"echosync\":\"%d\",\"songBpm\":\"%s\",\"notches\":\"%d\",\"howl\":\"%u\",\"vkey\":\"%s\",\"vscale\":\"%s\",\"playing\":\"%d\",\"pos\":\"%.2f\","
                     "\"dur\":\"%.2f\",\"song\":\"%d\",\"songs\":\"%d\",\"loading\":\"%d\",\"clash\":\"%d\",\"clashMuted\":\"%d\",\"muteReq\":\"%u\","
                     "\"cdg\":\"%u\",\"scoreId\":\"%d\",\"score\":\"%d\",\"scoreTune\":\"%d\",\"scoreWords\":\"%d\",\"scoreBest\":\"%d\",\"scoreNew\":\"%d\",\"scoreBonus\":\"%d\",\"scoreStars\":\"%d\",\"scoreA\":\"%d\",\"scoreB\":\"%d\",\"duel\":\"%d\",\"side\":\"%d\","
                     "\"scoreNotes\":\"%d\",\"scoreLevel\":\"%s\",\"level\":\"%s\",\"hasNotes\":\"%d\",\"scoreWho\":\"%s\","
                     "\"name\":\"%s\",\"msg\":\"%s\",\"joinUrl\":\"%s\",\"joinPin\":\"%s\",\"queue\":\"%s\",\"queueIn\":\"%d\",\"singers\":\"%s\"",
                     k->rev, k->key_shift, kar_presets[k->preset].name, pct(k->vp.polish), pct(k->vp.tune),
                     kar_harmony_names[k->vp.harmony], pct(k->vp.formant), pct(k->vp.echo), pct(k->vp.reverb), pct(k->mix), pct(k->vocut), k->vc_mono_seen, s && s->mel, k->mic_mute,
                     k->vp.mic_gain_db, k->vp.speaker, k->spk_auto, k->spk_why, k->blend_on, k->blend_seen_db, k->blend_seen_cut, k->autokey, skey, k->echosync, sbpm, spk_notches(&k->spk), k->spk.warns, k_root_names[k->vp.root], k_scale_names[k->vp.scale], k->playing, pos_s,
                     dur_s, s ? s->lib_index : -1, k->lib ? k->lib->count : 0, k->status_loading, k->mic_clash,
                     k->mic_clash_muted, k->mute_req, k->web_cdg_seen, k->score_id, k->score, k->score_tune, k->score_words,
                     k->score_best, k->score_new, k->score_bonus, kl_stars10((float)k->score) / 10, k->score_a, k->score_b, k->duel, k->side, k->score_notes, kn_level_names[k->score_level], kn_level_names[k->level],
                     s && s->n_notes, k->score_who, name, msg, k->join_url, k->join_pin, queue, queue_secs(k), who);
        if (n < 0 || n >= len) return -1;
        {   /* how the Remote UI's look-ups stand */
            char fl[2 * LK_VAL + 2], fa[2 * LK_VAL + 2];
            if (kar_json_escape(fl, (int)sizeof(fl), k->find_text[0]) < 0) fl[0] = '\0';
            if (kar_json_escape(fa, (int)sizeof(fa), k->find_text[1]) < 0) fa[0] = '\0';
            const int m = snprintf(buf + n, (size_t)(len - n), ",\"findLyrics\":\"%s\",\"findArt\":\"%s\"", fl, fa);
            if (m < 0 || m >= len - n) return -1;
            n += m;
        }
        /* the song list goes last (restore stops at long values) and only if it fits */
        int ll = k->lib && k->lib->list ? k->lib->list_len : 0;
        if (ll && n + ll + 12 < len) {
            memcpy(buf + n, ",\"list\":\"", 9);
            n += 9;
            memcpy(buf + n, k->lib->list, (size_t)ll);
            n += ll;
            buf[n++] = '"';
            /* and each song's key, one letter each: a-x (keyfind.h's 0-23), '-' none, '?' not found yet */
            const int cnt = k->lib->count;
            if (n + cnt + 14 < len) {
                memcpy(buf + n, ",\"keys\":\"", 9);
                n += 9;
                for (int i = 0; i < cnt; i++) {
                    const int kk = atomic_load_explicit(&k->lib->keys[i], memory_order_relaxed);
                    buf[n++] = kk == KAR_KEY_UNKNOWN ? '?' : kk < 0 ? '-' : (char)('a' + kk);
                }
                buf[n++] = '"';
            }
        }
        if (n + 2 > len) return -1;
        buf[n++] = '}';
        buf[n] = '\0';
    } else return -1;
    if (n < 0 || n >= len) return -1;
    return n;
}

int kar_get_param(kar_t *k, const char *key, char *buf, int buf_len)
{
    rt_sync(k);
    int rc = (key && buf && buf_len > 0) ? get_param_rt(k, key, buf, buf_len) : -1;
    rt_end(k);
    return rc;
}

/* ================================================================ worker */
static void retire(kar_t *k, void *p, int is_lib)
{
    if (!p) return;
    /* stamp after the new pointer is visible: any RT call that could still hold p ends before rt_calls passes it */
    uint64_t stamp = atomic_load_explicit(&k->rt_calls, memory_order_acquire);
    if (k->nretired == MAX_RETIRED) {
        /* full: wait for the audio thread (bounded; it runs every 2.9 ms) */
        for (int t = 0; t < 200 && atomic_load_explicit(&k->rt_calls, memory_order_acquire) <= k->retired[0].stamp; t++)
            sleep_ms(5);
        if (atomic_load_explicit(&k->rt_calls, memory_order_acquire) <= k->retired[0].stamp) {
            k->retired[0].p = NULL;                         /* audio thread stalled: leak rather than risk it */
        }
        if (k->retired[0].p) { if (k->retired[0].is_lib) kar_library_free(k->retired[0].p); else song_free(k->retired[0].p); }
        memmove(&k->retired[0], &k->retired[1], sizeof(k->retired[0]) * (MAX_RETIRED - 1));
        k->nretired--;
    }
    k->retired[k->nretired].p = p;
    k->retired[k->nretired].is_lib = is_lib;
    k->retired[k->nretired].stamp = stamp;
    k->nretired++;
}

static int free_retired(kar_t *k)
{
    uint64_t now = atomic_load_explicit(&k->rt_calls, memory_order_acquire);
    int did = 0, j = 0;
    for (int i = 0; i < k->nretired; i++) {
        if (now > k->retired[i].stamp) {
            if (k->retired[i].is_lib) kar_library_free(k->retired[i].p); else song_free(k->retired[i].p);
            did = 1;
        } else {
            k->retired[j++] = k->retired[i];
        }
    }
    k->nretired = j;
    return did;
}

static void dec_stop(kar_t *k)
{
    if (!k->dec_active) return;
    kar_dec_close(&k->mp3);
    free(k->mp3_buf);
    k->mp3_buf = NULL;
    k->dec_active = 0;
}

/* ---------------------------------------------------------------- song keys (worker)
 * keys.txt in the module folder remembers every song's key (by path and size),
 * so each song is listened to once. The scan runs when the worker has nothing
 * else to do: the loaded song first (from its PCM, once decoded), then the
 * library in order (decoding each file on its own). */
static uint64_t path_hash(const char *s)
{
    uint64_t h = 1469598103934665603ull;                         /* FNV-1a */
    for (; *s; s++) { h ^= (unsigned char)*s; h *= 1099511628211ull; }
    return h;
}

static int kc_slot(const kar_t *k, uint64_t h)                   /* first entry with hash >= h */
{
    int lo = 0, hi = k->kc_n;
    while (lo < hi) { const int mid = (lo + hi) / 2; if (k->kc[mid].h < h) lo = mid + 1; else hi = mid; }
    return lo;
}

static int kc_find(const kar_t *k, uint64_t h, uint32_t bytes)
{
    const int i = kc_slot(k, h);
    return i < k->kc_n && k->kc[i].h == h && k->kc[i].bytes == bytes ? i : -1;
}

static chord_seg *chords_dup(const chord_seg *c, int n)
{
    if (!c || n <= 0) return NULL;
    chord_seg *d = malloc((size_t)n * sizeof(*d));
    if (d) memcpy(d, c, (size_t)n * sizeof(*d));
    return d;
}

static void kc_put(kar_t *k, uint64_t h, uint32_t bytes, const key_map *m, const chord_seg *ch, int ch_n)
{
    chord_seg *cd = chords_dup(ch, ch_n);
    if (!cd) ch_n = 0;
    const int i = kc_slot(k, h);
    if (i < k->kc_n && k->kc[i].h == h) {
        free(k->kc[i].ch);
        k->kc[i].bytes = bytes; k->kc[i].map = *m; k->kc[i].ch = cd; k->kc[i].ch_n = ch_n;
        return;
    }
    if (k->kc_n == k->kc_cap) {
        const int nc = k->kc_cap ? k->kc_cap * 2 : 256;
        struct key_ent *ne = realloc(k->kc, (size_t)nc * sizeof(*ne));
        if (!ne) { free(cd); return; }
        k->kc = ne;
        k->kc_cap = nc;
    }
    memmove(&k->kc[i + 1], &k->kc[i], (size_t)(k->kc_n - i) * sizeof(*k->kc));
    k->kc[i].h = h;
    k->kc[i].bytes = bytes;
    k->kc[i].map = *m;
    k->kc[i].ch = cd;
    k->kc[i].ch_n = ch_n;
    k->kc_n++;
}

static void kc_free(kar_t *k)
{
    for (int i = 0; i < k->kc_n; i++) free(k->kc[i].ch);
    free(k->kc);
    k->kc = NULL;
    k->kc_n = k->kc_cap = 0;
}

/* "bytes|main|ms:key,ms:key|cs<a-x or ->...|path"; later lines win */
static void kc_load(kar_t *k)
{
    k->kc_loaded = 1;
    char path[KAR_PATH_MAX + 16];
    snprintf(path, sizeof(path), "%s/" KEY_FILE, k->rec_dir);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char *line = malloc(KEY_LINE_MAX);
    chord_seg *ch = malloc(KF_CHORDS_MAX * sizeof(*ch));
    if (!line || !ch || !fgets(line, KEY_LINE_MAX, f) || strncmp(line, KEY_HEADER, strlen(KEY_HEADER)) != 0) {
        free(line); free(ch); fclose(f); return;
    }
    k->kc_file_ok = 1;
    while (fgets(line, KEY_LINE_MAX, f)) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        char *p = line, *end;
        const unsigned long bytes = strtoul(p, &end, 10);
        if (end == p || *end != '|') continue;
        p = end + 1;
        const long main_key = strtol(p, &end, 10);
        if (end == p || *end != '|' || main_key < -1 || main_key > 23) continue;
        p = end + 1;
        key_map m;
        memset(&m, 0, sizeof(m));
        m.main = (int8_t)main_key;
        int ok = 1;
        while (ok && *p && *p != '|') {
            const unsigned long ms = strtoul(p, &end, 10);
            if (end == p || *end != ':') { ok = 0; break; }
            p = end + 1;
            const long key = strtol(p, &end, 10);
            if (end == p || key < -1 || key > 23 || m.n >= KF_SEGS) { ok = 0; break; }
            m.seg[m.n].ms = (uint32_t)ms;
            m.seg[m.n].key = (int8_t)key;
            m.n++;
            p = end;
            if (*p == ',') p++;
        }
        if (!ok || *p != '|' || !m.n) continue;
        p++;
        int nc = 0;
        while (ok && *p && *p != '|') {
            const unsigned long cs = strtoul(p, &end, 10);
            if (end == p || !(*end == '-' || (*end >= 'a' && *end <= 'x')) || nc >= KF_CHORDS_MAX) { ok = 0; break; }
            ch[nc].ms = (uint32_t)cs * 10u;
            ch[nc].chord = (int8_t)(*end == '-' ? -1 : *end - 'a');
            nc++;
            p = end + 1;
        }
        if (!ok || *p != '|') continue;
        p++;
        m.bpm = strtof(p, &end);
        if (end == p || *end != '|' || !end[1] || !(m.bpm >= 0.0f && m.bpm < 400.0f)) continue;
        kc_put(k, path_hash(end + 1), (uint32_t)bytes, &m, ch, nc);
    }
    free(line);
    free(ch);
    fclose(f);
}

static void kc_append(kar_t *k, const char *path, uint32_t bytes, const key_map *m, const chord_seg *ch, int ch_n)
{
    char fp[KAR_PATH_MAX + 16];
    snprintf(fp, sizeof(fp), "%s/" KEY_FILE, k->rec_dir);
    FILE *f = fopen(fp, k->kc_file_ok ? "ab" : "wb");             /* an old or missing file starts over */
    if (!f) return;
    if (!k->kc_file_ok) fputs(KEY_HEADER "\n", f);
    fprintf(f, "%u|%d|", bytes, m->main);
    for (int i = 0; i < m->n; i++) fprintf(f, "%s%u:%d", i ? "," : "", m->seg[i].ms, m->seg[i].key);
    fputc('|', f);
    for (int i = 0; i < ch_n; i++) fprintf(f, "%u%c", ch[i].ms / 10u, ch[i].chord < 0 ? '-' : 'a' + ch[i].chord);
    fprintf(f, "|%.2f", m->bpm);
    fprintf(f, "|%s\n", path);
    k->kc_file_ok = fclose(f) == 0;
}

/* a song's keys (and chords) are known: remember them, and tell the library and the loaded song */
static void key_found(kar_t *k, const char *path, uint32_t bytes, const key_map *m, const chord_seg *ch, int ch_n)
{
    kc_put(k, path_hash(path), bytes, m, ch, ch_n);
    kc_append(k, path, bytes, m, ch, ch_n);
    kar_library *lib = k->w_lib;
    if (lib)
        for (int i = 0; i < lib->count; i++)
            if (lib->e[i].bytes == bytes && strcmp(lib->e[i].path, path) == 0)
                atomic_store_explicit(&lib->keys[i], m->main, memory_order_relaxed);
    kar_song *s = k->w_song;
    if (s && !atomic_load_explicit(&s->key_ready, memory_order_relaxed) && strcmp(s->path, path) == 0) {
        s->keymap = *m;
        s->chords = chords_dup(ch, ch_n);
        s->n_chords = s->chords ? ch_n : 0;
        atomic_store_explicit(&s->key_ready, 1, memory_order_release);
    }
    atomic_fetch_add_explicit(&k->keys_rev, 1, memory_order_relaxed);
}

/* ---------------------------------------------------------------- best scores (worker)
 * scores.txt in the module folder: "bytes|score|path", later lines win. A score on a song's
 * notes has its level's letter after it ("78m"): e, m, h. */
static const char k_best_slot[] = "emh";

static int best_find(const kar_t *k, uint64_t h, uint32_t bytes)
{
    for (int i = 0; i < k->best_n; i++) if (k->best[i].h == h && k->best[i].bytes == bytes) return i;
    return -1;
}

static int ent_for(kar_t *k, uint64_t h, uint32_t bytes)
{
    int i = best_find(k, h, bytes);
    if (i < 0) {
        if (k->best_n == k->best_cap) {
            const int nc = k->best_cap ? k->best_cap * 2 : 64;
            struct score_ent *ne = realloc(k->best, (size_t)nc * sizeof(*ne));
            if (!ne) return -1;
            k->best = ne;
            k->best_cap = nc;
        }
        i = k->best_n++;
        k->best[i].h = h;
        k->best[i].bytes = bytes;
        k->best[i].cut = -1;
        for (int j = 0; j < KAR_BESTS; j++) k->best[i].best[j] = -1;
    }
    return i;
}

static void best_put(kar_t *k, uint64_t h, uint32_t bytes, int slot, int score)
{
    const int i = ent_for(k, h, bytes);
    if (i >= 0) k->best[i].best[slot] = score;
}

/* vocut.txt: "bytes|percent|path" */
static void cut_load(kar_t *k)
{
    char path[KAR_PATH_MAX + 16], line[KAR_PATH_MAX + 64];
    snprintf(path, sizeof(path), "%s/" CUT_FILE, k->rec_dir);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *nl = strpbrk(line, "\r\n"), *end;
        if (nl) *nl = '\0';
        const unsigned long bytes = strtoul(line, &end, 10);
        if (end == line || *end != '|') continue;
        char *p = end + 1;
        const long v = strtol(p, &end, 10);
        if (end == p || *end != '|' || v < 0 || v > 100 || !end[1]) continue;
        const int i = ent_for(k, path_hash(end + 1), (uint32_t)bytes);
        if (i >= 0) k->best[i].cut = (int)v;
    }
    fclose(f);
}

static void best_load(kar_t *k)
{
    k->best_loaded = 1;
    cut_load(k);
    char path[KAR_PATH_MAX + 16], line[KAR_PATH_MAX + 64];
    snprintf(path, sizeof(path), "%s/" SCORE_FILE, k->rec_dir);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *nl = strpbrk(line, "\r\n"), *end;
        if (nl) *nl = '\0';
        const unsigned long bytes = strtoul(line, &end, 10);
        if (end == line || *end != '|') continue;
        char *p = end + 1;
        const long sc = strtol(p, &end, 10);
        const char *lv = end != p && *end ? strchr(k_best_slot, *end) : NULL;
        if (lv) end++;
        if (end == p || *end != '|' || sc < 0 || sc > 100 || !end[1]) continue;
        best_put(k, path_hash(end + 1), (uint32_t)bytes, lv ? 1 + (int)(lv - k_best_slot) : 0, (int)sc);
    }
    fclose(f);
}

static void best_of(kar_t *k, const char *path, uint32_t bytes, int *best)
{
    if (!k->best_loaded) best_load(k);
    const int i = best_find(k, path_hash(path), bytes);
    for (int j = 0; j < KAR_BESTS; j++) best[j] = i < 0 ? -1 : k->best[i].best[j];
}

static int cut_of(kar_t *k, const char *path, uint32_t bytes)
{
    if (!k->best_loaded) best_load(k);
    const int i = best_find(k, path_hash(path), bytes);
    return i < 0 ? -1 : k->best[i].cut;
}

/* RT: the Vocal cut was left at pct on the song of load gen */
static void cut_save(kar_t *k, int pct_v, uint32_t gen)
{
    const kar_song *s = k->w_song;
    if (!s || s->gen != gen || pct_v < 0 || pct_v > 100) return;
    if (!k->best_loaded) best_load(k);
    const int i = ent_for(k, path_hash(s->path), s->bytes);
    if (i < 0 || k->best[i].cut == pct_v) return;
    k->best[i].cut = pct_v;
    char fp[KAR_PATH_MAX + 16];
    snprintf(fp, sizeof(fp), "%s/" CUT_FILE, k->rec_dir);
    FILE *f = fopen(fp, "ab");
    if (!f) return;
    fprintf(f, "%u|%d|%s\n", s->bytes, pct_v, s->path);
    fclose(f);
}

/* RT gave a new best for the song of load gen */
static void best_save(kar_t *k, int arg, uint32_t gen)
{
    const int slot = arg / 1000, score = arg % 1000;
    const kar_song *s = k->w_song;
    if (!s || s->gen != gen || arg < 0 || slot >= KAR_BESTS || score > 100) return;
    if (!k->best_loaded) best_load(k);
    best_put(k, path_hash(s->path), s->bytes, slot, score);
    char fp[KAR_PATH_MAX + 16];
    snprintf(fp, sizeof(fp), "%s/" SCORE_FILE, k->rec_dir);
    FILE *f = fopen(fp, "ab");
    if (!f) return;
    const char lv[2] = { slot ? k_best_slot[slot - 1] : '\0', '\0' };
    fprintf(f, "%u|%d%s|%s\n", s->bytes, score, lv, s->path);
    fclose(f);
}

static void kj_stop(kar_t *k)
{
    kf_free(k->kj);
    k->kj = NULL;
    if (k->kj_buf) { kar_dec_close(&k->kj_mp3); free(k->kj_buf); k->kj_buf = NULL; }
}

/* a MIDI karaoke file's key, chords and tempo, from its notes (no audio to listen to, nor a soundfont needed) */
static void key_from_midi(kar_t *k, const kar_entry *e)
{
    key_map m;
    memset(&m, 0, sizeof(m));
    m.n = 1;
    m.main = m.seg[0].key = -1;
    const chord_seg *ch = NULL;
    int nc = 0;
    uint8_t *mid = NULL, *cdg = NULL;
    size_t mid_len = 0, cdg_len = 0;
    char err[80];
    keyfind_t *kf = NULL;
    mk_song *ms = NULL;
    if (kar_song_files(e, &mid, &mid_len, &cdg, &cdg_len, err, sizeof(err)) == 0 && (ms = mk_parse(mid, mid_len, err, sizeof(err))) &&
        (kf = kf_new(KAR_SR)) && kf_push_notes(kf, ms->ev, ms->n_ev, ms->dur_ms, ms->lyrics ? (float)ms->lyrics->bpm : 0.0f) == 0) {
        kf_finish(kf, &m, NULL);
        nc = kf_chords(kf, &ch);
    }
    key_found(k, e->path, e->bytes, &m, ch, nc);
    kf_free(kf);
    mk_free(ms);
    free(mid);
    free(cdg);
}

/* start listening to library entry i from its file; a file that can't be read gets no key */
static void key_start_file(kar_t *k, int i)
{
    const kar_entry *e = &k->w_lib->e[i];
    snprintf(k->kj_path, sizeof(k->kj_path), "%s", e->path);
    k->kj_bytes = e->bytes;
    k->kj_pcm = 0;
    if (e->kind == KAR_KIND_MIDI) { key_from_midi(k, e); return; }
    uint8_t *mp3 = NULL, *cdg = NULL;
    size_t mp3_len = 0, cdg_len = 0;
    char err[80];
    int ok = kar_song_files(e, &mp3, &mp3_len, &cdg, &cdg_len, err, sizeof(err)) == 0;
    free(cdg);
    if (ok && !kar_dec_open(&k->kj_mp3, mp3, mp3_len)) ok = 0;
    else if (ok) {
        k->kj_buf = mp3;
        mp3 = NULL;
        if (!(k->kj = kf_new(k->kj_mp3.rate))) ok = 0;
    }
    free(mp3);
    if (!ok) {
        kj_stop(k);
        key_map none;
        memset(&none, 0, sizeof(none));
        none.n = 1;
        none.main = none.seg[0].key = -1;
        key_found(k, e->path, e->bytes, &none, NULL, 0);
    }
}

static int key_step(kar_t *k)
{
    if (!k->kj) {
        kar_song *s = k->w_song;
        const kar_library *wl = k->w_lib;
        if (s && !atomic_load_explicit(&s->key_ready, memory_order_relaxed) && s->lib_index >= 0 && wl && s->lib_index < wl->count &&
            wl->e[s->lib_index].kind == KAR_KIND_MIDI) {
            key_from_midi(k, &wl->e[s->lib_index]);                  /* the loaded MIDI song: from its notes, at once */
            return 1;
        }
        if (s && !atomic_load_explicit(&s->key_ready, memory_order_relaxed) && atomic_load_explicit(&s->done, memory_order_acquire)) {
            if (!(k->kj = kf_new(KAR_SR))) return 0;               /* the loaded song: from its PCM */
            k->kj_pcm = 1;
            k->kj_gen = s->gen;
            k->kj_pos = 0;
            k->kj_bytes = s->bytes;
            snprintf(k->kj_path, sizeof(k->kj_path), "%s", s->path);
        } else {
            const kar_library *lib = k->w_lib;
            while (lib && k->kj_next < lib->count &&
                   atomic_load_explicit(&lib->keys[k->kj_next], memory_order_relaxed) != KAR_KEY_UNKNOWN) k->kj_next++;
            if (!lib || k->kj_next >= lib->count) return 0;
            key_start_file(k, k->kj_next++);
            if (!k->kj) return 1;
        }
    }
    int fin = 0;
    if (k->kj_pcm) {
        const kar_song *s = k->w_song;
        if (!s || s->gen != k->kj_gen) { kj_stop(k); return 1; }  /* another song now: start again */
        const uint32_t total = song_total(s);
        uint32_t n = total > k->kj_pos ? total - k->kj_pos : 0;
        if (n > KEY_PCM_STEP) n = KEY_PCM_STEP;
        kf_push(k->kj, s->pcm + 2 * (size_t)k->kj_pos, (int)n, 2);
        k->kj_pos += n;
        fin = k->kj_pos >= total;
    } else {
        for (int budget = DECODE_STEP; budget > 0;) {
            const uint64_t got = kar_dec_read(&k->kj_mp3, DECODE_CHUNK, k->kj_in);
            if (!got) { fin = 1; break; }
            kf_push(k->kj, k->kj_in, (int)got, k->kj_mp3.channels);
            budget -= (int)got;
        }
    }
    if (fin) {
        key_map m;
        kf_finish(k->kj, &m, NULL);
        const chord_seg *ch;
        const int nc = kf_chords(k->kj, &ch);
        key_found(k, k->kj_path, k->kj_bytes, &m, ch, nc);
        kj_stop(k);
    }
    if (k->th_on) sleep_ms(KEY_REST_MS);                         /* leave the cores to the Move */
    return 1;
}

/* the loaded song's loudness profile for the TV's background, from its PCM as it is decoded */
static int viz_step(kar_t *k)
{
    kar_song *s = k->w_song;
    if (!s) return 0;
    if (s->gen != k->vz_gen) {                                   /* a new song: start again */
        viz_free(k->vz);
        k->vz = NULL;
        k->vz_gen = s->gen;
        k->vz_pos = 0;
        k->vz_done = 0;
    }
    if (k->vz_done) return 0;
    if (!k->vz && !(k->vz = viz_new(KAR_SR))) { k->vz_done = 1; return 0; }
    const uint32_t ready = atomic_load_explicit(&s->frames_ready, memory_order_acquire);
    const int done = atomic_load_explicit(&s->done, memory_order_acquire);
    if (!done) return 0;                                         /* not while decoding: that comes first */
    uint32_t n = ready > k->vz_pos ? ready - k->vz_pos : 0;
    if (n > VIZ_PCM_STEP) n = VIZ_PCM_STEP;
    if (n) viz_push(k->vz, s->pcm + 2 * (size_t)k->vz_pos, (int)n);
    k->vz_pos += n;
    if (k->vz_pos >= song_total(s)) {
        int cnt = 0;
        uint8_t *d = viz_finish(k->vz, &cnt);
        k->vz = NULL;
        k->vz_done = 1;
        if (d) {
            lk_set_viz(k->link, s->gen, viz_json(d, cnt));
            free(d);
        }
    }
    if (k->th_on) sleep_ms(KEY_REST_MS);
    return 1;
}

static void do_rescan(kar_t *k)
{
    const char *dirs[KAR_DIRS];
    for (int i = 0; i < KAR_DIRS; i++) dirs[i] = k->dirs[i];
    set_status(k, 1, "Scanning songs%s", "");
    kar_library *lib = kar_library_scan(dirs, KAR_DIRS);
    if (!lib) { set_status(k, 0, "Scan failed (out of memory)%s", ""); return; }
    if (!k->kc_loaded) kc_load(k);
    for (int i = 0; i < lib->count; i++) {               /* the keys found before */
        const int c = kc_find(k, path_hash(lib->e[i].path), lib->e[i].bytes);
        if (c >= 0) atomic_store_explicit(&lib->keys[i], k->kc[c].map.main, memory_order_relaxed);
    }
    k->kj_next = 0;
    kar_library *old = k->w_lib;
    k->w_lib = lib;
    if (k->w_song) {                                   /* the song's place may have moved */
        int at = -1;
        for (int i = 0; i < lib->count && at < 0; i++)
            if (strcmp(lib->e[i].path, k->w_song->path) == 0) at = i;
        k->w_song->lib_index = at;
    }
    lk_set_library(k->link, lib);
    atomic_store_explicit(&k->pub_lib, lib, memory_order_release);
    atomic_fetch_add_explicit(&k->keys_rev, 1, memory_order_relaxed);
    retire(k, old, 1);
    char msg[80];
    int ml = snprintf(msg, sizeof(msg), "%d song%s", lib->count, lib->count == 1 ? "" : "s");
    if (lib->skipped_midi) snprintf(msg + ml, sizeof(msg) - (size_t)ml, ", %d MIDI without lyrics", lib->skipped_midi);
    set_status(k, 0, "%s", lib->count ? msg : "No songs: add MP3+G files");
}

static void do_load(kar_t *k, int idx, int autoplay)
{
    dec_stop(k);
    if (!k->w_lib || idx < 0 || idx >= k->w_lib->count) return;
    const kar_entry *e = &k->w_lib->e[idx];
    set_status(k, 1, "Loading %s", e->name);
    uint8_t *mp3 = NULL, *cdg = NULL;
    size_t mp3_len = 0, cdg_len = 0;
    char err[80];
    kar_extra x;
    if (kar_song_files_words(e, &mp3, &mp3_len, &cdg, &cdg_len, &x, err, sizeof(err)) != 0) {
        set_status(k, 0, "%s", err);
        return;
    }
    if (!kar_dec_open(&k->mp3, mp3, mp3_len)) {
        const int midi = kar_dec_sniff(mp3, mp3_len) == KAR_DEC_MIDI;
        kar_extra_free(&x);
        free(mp3);
        free(cdg);
        if (midi && !ms_find()) set_status(k, 0, "%s", "No soundfont.sf2");
        else set_status(k, 0, "Can't decode %s", e->name);
        return;
    }
    const uint64_t src_frames = k->mp3.frames;
    double est = (double)src_frames * KAR_SR / (double)k->mp3.rate;
    if (est < 1.0 || est > 3.0 * 3600.0 * KAR_SR) {
        kar_dec_close(&k->mp3);
        kar_extra_free(&x);
        free(mp3);
        free(cdg);
        set_status(k, 0, "Bad audio length %s", e->name);
        return;
    }
    kar_song *s = calloc(1, sizeof(*s));
    uint32_t cap = (uint32_t)est + RS_TAPS + 8192;
    if (s) s->pcm = malloc((size_t)cap * 2 * sizeof(int16_t));
    if (!s || !s->pcm) {
        if (s) free(s);
        kar_dec_close(&k->mp3);
        kar_extra_free(&x);
        free(mp3);
        free(cdg);
        set_status(k, 0, "Out of memory for %s", e->name);
        return;
    }
    s->cap = cap;
    if (x.melody_mask && k->mp3.kind == KAR_DEC_MIDI && k->mp3.rate == KAR_SR) {   /* the tune apart, for the vocal cut */
        s->mel = malloc((size_t)cap * 2 * sizeof(int16_t));
        if (s->mel && !kar_dec_melody(&k->mp3, x.melody_mask)) { free(s->mel); s->mel = NULL; }
    }
    s->cdg = cdg;
    s->cdg_len = (uint32_t)cdg_len;
    s->lib_index = idx;
    snprintf(s->path, sizeof(s->path), "%s", e->path);
    s->bytes = e->bytes;
    s->id = e->id;
    {
        const int c = kc_find(k, path_hash(e->path), e->bytes);
        if (c >= 0) {
            s->keymap = k->kc[c].map;
            s->chords = chords_dup(k->kc[c].ch, k->kc[c].ch_n);
            s->n_chords = s->chords ? k->kc[c].ch_n : 0;
            atomic_store_explicit(&s->key_ready, 1, memory_order_relaxed);
        }
    }
    s->notes = x.notes;
    s->n_notes = x.notes ? x.n_notes : 0;
    if (x.lines && x.n_lines > 0) {                          /* else cue_step finds them in the pictures */
        s->n_lines = x.n_lines < DUEL_LINES ? x.n_lines : DUEL_LINES;
        memcpy(s->lines, x.lines, (size_t)s->n_lines * sizeof(s->lines[0]));
        s->lines_ms = kl_length((const uint32_t (*)[2])s->lines, s->n_lines);
        atomic_store_explicit(&s->lines_ready, 1, memory_order_relaxed);
    }
    free(x.lines);
    best_of(k, e->path, e->bytes, s->best);
    s->vocut = cut_of(k, e->path, e->bytes);
    s->gen = ++k->gen_next ? k->gen_next : ++k->gen_next;
    s->autoplay = autoplay;
    s->src_rate = k->mp3.rate;
    s->src_channels = k->mp3.channels;
    snprintf(s->name, sizeof(s->name), "%s", e->name);
    atomic_store_explicit(&s->frames_total, (uint32_t)est, memory_order_relaxed);
    rs_init(&k->rs, s->src_rate, KAR_SR);
    k->mp3_buf = mp3;
    k->dec_active = 1;

    kar_song *old = k->w_song;
    k->w_song = s;
    lk_set_words(k->link, s->gen, x.words, s->n_notes ? kn_json(s->notes, s->n_notes) : NULL);
    lk_set_viz(k->link, s->gen, NULL);                       /* the last song's is no use: plain until this one's is ready */
    atomic_store_explicit(&k->pub_song, s, memory_order_release);
    retire(k, old, 0);
    set_status(k, 0, "%s", e->name);
}

static void dec_finish(kar_t *k, kar_song *s, uint32_t ready)
{
    atomic_store_explicit(&s->frames_total, ready, memory_order_release);
    atomic_store_explicit(&s->frames_ready, ready, memory_order_release);
    atomic_store_explicit(&s->done, 1, memory_order_release);
    dec_stop(k);
}

static void dec_step(kar_t *k)
{
    kar_song *s = k->w_song;
    uint32_t ready = atomic_load_explicit(&s->frames_ready, memory_order_relaxed);
    int budget = DECODE_STEP;
    while (budget > 0) {
        const uint64_t got = s->mel ? kar_dec_read_mel(&k->mp3, DECODE_CHUNK, k->dec_in, k->dec_mel)
                                    : kar_dec_read(&k->mp3, DECODE_CHUNK, k->dec_in);
        int n = (int)got;
        if (n <= 0) {
            int w = rs_finish(&k->rs, k->dec_out, k->dec_out_cap);
            if ((uint32_t)w > s->cap - ready) w = (int)(s->cap - ready);
            memcpy(s->pcm + 2 * (size_t)ready, k->dec_out, (size_t)w * 2 * sizeof(int16_t));
            ready += (uint32_t)w;
            dec_finish(k, s, ready);
            return;
        }
        if (s->src_channels == 1)
            for (int i = n - 1; i >= 0; i--) { k->dec_in[2 * i] = k->dec_in[i]; k->dec_in[2 * i + 1] = k->dec_in[i]; }
        int w = rs_push(&k->rs, k->dec_in, n, k->dec_out, k->dec_out_cap);
        if ((uint32_t)w > s->cap - ready) w = (int)(s->cap - ready);   /* longer than the estimate: keep what fits */
        memcpy(s->pcm + 2 * (size_t)ready, k->dec_out, (size_t)w * 2 * sizeof(int16_t));
        if (s->mel) memcpy(s->mel + 2 * (size_t)ready, k->dec_mel, (size_t)(w < n ? w : n) * 2 * sizeof(int16_t));   /* 44.1 kHz: no resampling */
        if (ready + (uint32_t)w >= s->cap) {
            dec_finish(k, s, ready + (uint32_t)w);
            return;
        }
        ready += (uint32_t)w;
        atomic_store_explicit(&s->frames_ready, ready, memory_order_release);
        budget -= n;
    }
}

/* ---------------------------------------------------------------- key shift (worker) */
/* Keeps the shifted track SH_LEAD ahead of the playhead in a ring. A new shift, a new song or the
 * playhead outside what's rendered starts the other ring (never the one playing) at the playhead.
 * urgent: only while less than SH_LOW is ready (it goes before decoding then). */
static int shift_step(kar_t *k, int urgent)
{
    kar_song *s = k->w_song;
    const int want = atomic_load_explicit(&k->sh_want, memory_order_relaxed);
    if (!s || !k->ksh || want == 0) return 0;
    const int mc = s->mel ? atomic_load_explicit(&k->mc_want, memory_order_relaxed) : 0;
    const uint32_t gen = atomic_load_explicit(&k->pub_gen, memory_order_acquire);
    if (gen != s->gen) return 0;                               /* the audio thread isn't on this song yet */
    const uint32_t pos = atomic_load_explicit(&k->pub_pos, memory_order_relaxed);
    const int sdone = atomic_load_explicit(&s->done, memory_order_acquire);
    const uint32_t total = sdone ? song_total(s) : UINT32_MAX;
    const uint32_t ready = atomic_load_explicit(&s->frames_ready, memory_order_acquire);
    sh_ring *g = k->sh_w >= 0 ? &k->sh[k->sh_w] : NULL;
    uint32_t lo = g ? atomic_load_explicit(&g->lo, memory_order_relaxed) : 0, hi = g ? atomic_load_explicit(&g->hi, memory_order_relaxed) : 0;
    if (!g || atomic_load_explicit(&g->gen, memory_order_relaxed) != gen || ksh_shift(k->ksh) != want ||
        atomic_load_explicit(&g->mc, memory_order_relaxed) != mc || pos < lo || pos > hi + KAR_SR / 2) {
        if (pos >= total) return 0;
        const int using = atomic_load_explicit(&k->sh_using, memory_order_relaxed);
        const int r = using == 1 ? 1 : using == 2 ? 0 : (k->sh_w >= 0 ? k->sh_w : 0);
        g = &k->sh[r];
        const uint32_t q = atomic_load_explicit(&g->seq, memory_order_relaxed);
        atomic_store_explicit(&g->seq, q + 1u, memory_order_relaxed);
        atomic_thread_fence(memory_order_release);
        atomic_store_explicit(&g->gen, gen, memory_order_relaxed);
        atomic_store_explicit(&g->shift, want, memory_order_relaxed);
        atomic_store_explicit(&g->mc, mc, memory_order_relaxed);
        atomic_store_explicit(&g->lo, pos, memory_order_relaxed);
        atomic_store_explicit(&g->hi, pos, memory_order_relaxed);
        atomic_store_explicit(&g->seq, q + 2u, memory_order_release);
        ksh_start(k->ksh, want, pos);
        ksh_set_sub(k->ksh, s->mel, (float)mc * 0.01f);
        k->sh_w = r;
        lo = hi = pos;
    }
    if (hi >= total) return 0;                                 /* rendered to the end */
    const uint32_t lead = hi > pos ? hi - pos : 0;
    if (lead >= (urgent ? (uint32_t)SH_LOW : (uint32_t)SH_LEAD)) return 0;
    int max = SH_STEP;
    const uint32_t room = pos + SH_CAP - SH_BEHIND - hi;       /* frames left before the ring reaches back to the playhead */
    if ((uint32_t)max > room) max = (int)room;
    if (max <= 0) return 0;
    const int got = ksh_render(k->ksh, s->pcm, ready, total, k->sh_tmp, max);
    if (got <= 0) return 0;                                    /* waiting for the decoder */
    const uint32_t nhi = hi + (uint32_t)got;
    if (nhi - lo > SH_CAP) {                                   /* the oldest frames go: say so first */
        atomic_store_explicit(&g->lo, nhi - SH_CAP, memory_order_relaxed);
        atomic_thread_fence(memory_order_release);
    }
    const uint32_t at = hi % SH_CAP, first = SH_CAP - at < (uint32_t)got ? SH_CAP - at : (uint32_t)got;
    memcpy(g->pcm + 2 * (size_t)at, k->sh_tmp, (size_t)first * 2 * sizeof(int16_t));
    memcpy(g->pcm, k->sh_tmp + 2 * (size_t)first, (size_t)((uint32_t)got - first) * 2 * sizeof(int16_t));
    atomic_store_explicit(&g->hi, nhi, memory_order_release);
    return 1;
}

static void put_le(FILE *f, uint32_t v, int bytes)
{
    for (int i = 0; i < bytes; i++) fputc((int)((v >> (8 * i)) & 0xFF), f);
}

/* Worker: write debug-capture.wav (4 channels: mic L, mic R, out L, out R) and the settings. */
static int save_mic_test(kar_t *k)
{
    if (atomic_load_explicit(&k->rec_state, memory_order_acquire) != REC_FULL) return 0;
    char path[KAR_PATH_MAX + 32];
    snprintf(path, sizeof(path), "%s/debug-capture.wav", k->rec_dir);
    FILE *f = fopen(path, "wb");
    int ok = f != NULL;
    if (f) {
        const uint32_t bytes = REC_FRAMES * 8u;
        fwrite("RIFF", 1, 4, f); put_le(f, 36 + bytes, 4); fwrite("WAVEfmt ", 1, 8, f);
        put_le(f, 16, 4); put_le(f, 1, 2); put_le(f, 4, 2); put_le(f, 44100, 4);
        put_le(f, 44100 * 8, 4); put_le(f, 8, 2); put_le(f, 16, 2);
        fwrite("data", 1, 4, f); put_le(f, bytes, 4);
        ok = fwrite(k->rec, 8, REC_FRAMES, f) == REC_FRAMES;    /* the device is little-endian */
        ok = fclose(f) == 0 && ok;
    }
    snprintf(path, sizeof(path), "%s/debug-capture.txt", k->rec_dir);
    f = fopen(path, "wb");
    if (f) {
        const vocal_params *p = &k->rec_vp;
        fprintf(f, "preset=%s polish=%.2f tune=%.2f harmony=%s formant=%.2f echo=%.2f reverb=%.2f mix=%.2f mic_mute=%d\n"
                   "mic_gain=%.1f shift=%.1f formant=%.1f follow=%.1f root=%d scale=%d speaker=%d blend=%d\n",
                kar_presets[k->rec_preset].name, p->polish, p->tune, kar_harmony_names[p->harmony], p->formant, p->echo,
                p->reverb, k->rec_mix, k->rec_mute, p->mic_gain_db, p->shift_st, p->formant_st, p->follow_st,
                p->root, p->scale, p->speaker, k->rec_blend);
        fclose(f);
    }
    set_status(k, 0, "%s", ok ? "Mic test saved" : "Mic test: could not save");
    atomic_store_explicit(&k->rec_state, REC_IDLE, memory_order_release);
    return 1;
}

/* Worker: publish the OLED window (or none) for get_param("lyrics"). */
static void lyr_publish(kar_t *k, int ink)
{
    int n = 0;
    if (ink) n = cdg_oled_runs(k->lyr_bits, k->lyr_tmp, LYR_MAX);
    if (n < 0) { n = 0; ink = 0; }
    atomic_fetch_add_explicit(&k->lyr_seq, 1, memory_order_acq_rel);          /* odd: writing */
    atomic_thread_fence(memory_order_release);
    memcpy(k->lyr_text, k->lyr_tmp, (size_t)n);
    k->lyr_len = n;
    k->lyr_ink = ink;
    k->lyr_rev++;
    atomic_fetch_add_explicit(&k->lyr_seq, 1, memory_order_release);          /* even: stable */
}

/* Worker: copy the song's CD+G to <module>/now-playing.cdg, where the manager serves it to the
 * browser remote (it decodes and draws the lyrics in full colour itself). */
static void write_web_cdg(kar_t *k, const kar_song *s)
{
    char path[KAR_PATH_MAX + 24], tmp[KAR_PATH_MAX + 24];
    snprintf(path, sizeof(path), "%s/now-playing.cdg", k->rec_dir);
    snprintf(tmp, sizeof(tmp), "%s/now-playing.cdg.tmp", k->rec_dir);
    atomic_store_explicit(&k->web_cdg_gen, 0u, memory_order_release);
    if (!s || !s->cdg || s->cdg_len < CDG_PACKET) { remove(path); return; }
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    int ok = fwrite(s->cdg, 1, s->cdg_len, f) == s->cdg_len;
    ok = fclose(f) == 0 && ok;
    remove(path);                                    /* Windows' rename won't replace */
    if (ok && rename(tmp, path) == 0) atomic_store_explicit(&k->web_cdg_gen, s->gen, memory_order_release);
    else remove(tmp);
}

/* Worker: follow the playhead through the song's CD+G and redraw the window when it changes. */
static int lyrics_step(kar_t *k)
{
    kar_song *s = k->w_song;
    const uint32_t gen = s ? s->gen : 0u;
    if (gen != k->cdg_gen) {                         /* a new song (or none): start over */
        k->cdg_gen = gen;
        cdg_reset(&k->cdg);
        cdg_view_reset(&k->view);
        k->lyr_drawn_pkt = 0;
        memset(k->lyr_prev, 0, sizeof(k->lyr_prev));
        lyr_publish(k, 0);
        write_web_cdg(k, s);
        return 1;
    }
    if (!s || !s->cdg || s->cdg_len < CDG_PACKET) return 0;
    if (atomic_load_explicit(&k->pub_gen, memory_order_acquire) != gen) return 0;   /* RT hasn't picked it up yet */
    const uint32_t pos = atomic_load_explicit(&k->pub_pos, memory_order_relaxed);
    const uint32_t target = (uint32_t)((uint64_t)pos * CDG_RATE / KAR_SR);
    if (target < k->cdg.pkt) { cdg_reset(&k->cdg); k->lyr_drawn_pkt = 0; }   /* went back: replay from the start */
    cdg_run(&k->cdg, s->cdg, s->cdg_len, target, LYR_BUDGET);
    const uint32_t end = s->cdg_len / CDG_PACKET;
    if (k->cdg.pkt < target && k->cdg.pkt < end) return 1;                    /* still catching up */
    /* redraw every 6 packets (20 ms) of song, or while the window is still moving */
    if (k->cdg.pkt - k->lyr_drawn_pkt < 6 && k->view.settled && k->lyr_drawn_pkt) return 0;
    {   /* a layout still being drawn is not shown half-built: wait until it holds still (a jump, a seek or a new song shows at once) */
        const uint32_t pkt = k->cdg.pkt, sig = cdg_layout_sig(&k->cdg);
        const int jumped = !k->lyr_drawn_pkt || pkt < k->lyr_last_pkt || pkt - k->lyr_last_pkt > CDG_RATE / 4;
        k->lyr_last_pkt = pkt;
        if (jumped) { k->lyr_sig = k->lyr_sig_pub = sig; k->lyr_sig_pkt = k->lyr_hold_pkt = pkt; }
        else if (sig != k->lyr_sig) {
            if (k->lyr_sig == k->lyr_sig_pub) k->lyr_hold_pkt = pkt;
            k->lyr_sig = sig;
            k->lyr_sig_pkt = pkt;
        }
        if (k->lyr_sig != k->lyr_sig_pub) {
            if (pkt - k->lyr_sig_pkt < LYR_SETTLE && pkt - k->lyr_hold_pkt < LYR_HOLD_MAX) {
                k->lyr_drawn_pkt = pkt ? pkt : 1;
                return 0;                                  /* keep what is shown; look again in 20 ms */
            }
            k->lyr_sig_pub = k->lyr_sig;
        }
    }
    k->lyr_drawn_pkt = k->cdg.pkt ? k->cdg.pkt : 1;
    const int ink = cdg_render_oled(&k->cdg, &k->view, k->lyr_bits);
    if (memcmp(k->lyr_bits, k->lyr_prev, sizeof(k->lyr_bits)) == 0 && ink == k->lyr_ink) return 0;
    memcpy(k->lyr_prev, k->lyr_bits, sizeof(k->lyr_prev));
    lyr_publish(k, ink);
    return 0;
}

int kar_cue_count(const uint32_t *a, const uint32_t *b, int n, uint32_t t)
{
    int i = 0;
    while (i < n && a[i] <= t) i++;                  /* the next stretch */
    if (i == n || (i > 0 && t <= b[i - 1])) return 0; /* none left, or still singing the last one */
    if (i == 0 && a[0] < KAR_CUE_GAP) return 0;       /* the title card colouring in, ~1.3 s into a disc */
    const uint32_t left = a[i] - t;
    if (left > KAR_CUE_LEAD) return 0;
    return (int)((left + KAR_CUE_STEP - 1) / KAR_CUE_STEP);
}

int kar_breaks(const uint32_t *a, const uint32_t *b, int n, int title, uint32_t (*out)[2])
{
    int m = 0;
    for (int i = title ? 1 : 0; i < n && m < KAR_BREAKS; i++) {
        const uint32_t from = i ? (uint32_t)((uint64_t)b[i - 1] * 1000u / CDG_RATE) : 0u;
        const uint32_t to = (uint32_t)((uint64_t)a[i] * 1000u / CDG_RATE);
        if (to - from < KAR_BREAK_MS) continue;
        out[m][0] = from;
        out[m++][1] = to;
    }
    return m;
}

/* the first stretch is the title card colouring in */
static int cue_is_title(const kar_t *k)
{
    return k->cue_n >= 2 && k->cue_a[0] < KAR_CUE_GAP && k->cue_b[0] - k->cue_a[0] < CUE_TITLE;
}

/* Worker: read the song's CD+G ahead (a second decoder), noting when lines are coloured in;
 * recolours less than KAR_CUE_GAP apart make one sung stretch. Then tell the pads where the
 * playhead is: counting in to the next stretch, or how far the line being sung has got. */
static int cue_step(kar_t *k)
{
    kar_song *s = k->w_song;
    const uint32_t gen = s ? s->gen : 0u;
    if (gen != k->cue_gen) {
        k->cue_gen = gen;
        cdg_reset(&k->cue_cdg);
        k->cue_wipe = k->cue_last = k->cue_title = k->cue_card = 0;
        k->cue_n = k->ln_n = 0;
        k->cue_done = 0;
    }
    if (!s || !s->cdg || s->cdg_len < CDG_PACKET || atomic_load_explicit(&k->pub_gen, memory_order_acquire) != gen) {
        atomic_store_explicit(&k->pad_cue, 0, memory_order_relaxed);
        atomic_store_explicit(&k->pad_prog, -1, memory_order_relaxed);
        atomic_store_explicit(&k->pad_words, 0, memory_order_relaxed);
        return 0;
    }
    int did = 0;
    if (!k->cue_done) {
        cdg_t *c = &k->cue_cdg;
        const uint32_t total = s->cdg_len / CDG_PACKET;
        for (uint32_t i = 0; i < CUE_BUDGET && c->pkt < total; i++) {
            cdg_packet(c, s->cdg + (size_t)c->pkt * CDG_PACKET);
            const uint32_t w = c->sing_pkt;
            if (w && w != k->cue_wipe && c->hl >= 0) {
                const uint32_t t = w - 1, ms = t * 10u / 3u;
                const int late = t - k->cue_last > CUE_BURST, row = c->wipe_row_lo;
                if (!k->cue_n || t - k->cue_last > CUE_BURST) {    /* the opening title card again: the song is over */
                    const uint32_t sig = cdg_layout_sig(c);
                    if (!k->cue_n) k->cue_title = t < KAR_CUE_GAP ? sig : 0;
                    else k->cue_card = k->cue_title && sig == k->cue_title ? w : 0;
                }
                k->cue_last = t;
                if (!k->cue_card && k->ln_n && !late && abs(row - k->ln_row) < 2) k->ln_b[k->ln_n - 1] = ms;
                else if (!k->cue_card && k->ln_n < DUEL_LINES) { k->ln_a[k->ln_n] = k->ln_b[k->ln_n] = ms; k->ln_n++; }
                k->ln_row = row;
                if (k->cue_card) { /* not singing */ }
                else if (k->cue_n && t - k->cue_b[k->cue_n - 1] < KAR_CUE_GAP) k->cue_b[k->cue_n - 1] = t;
                else if (k->cue_n < CUE_MAX) { k->cue_a[k->cue_n] = k->cue_b[k->cue_n] = t; k->cue_n++; }
            }
            k->cue_wipe = w;
        }
        k->cue_done = c->pkt >= total;
        if (k->cue_done) {                               /* where a duel would pass the mic; a title card isn't a line */
            int from = 0;
            if (cue_is_title(k)) while (from < k->ln_n && k->ln_a[from] <= k->cue_b[0] * 10u / 3u) from++;
            s->n_turns = duel_turns(k->ln_a + from, k->ln_b + from, k->ln_n - from, s->turns);
            s->n_breaks = kar_breaks(k->cue_a, k->cue_b, k->cue_n, cue_is_title(k), s->breaks);
            atomic_store_explicit(&s->turns_ready, 1, memory_order_release);
            if (!atomic_load_explicit(&s->lines_ready, memory_order_relaxed)) {
                s->n_lines = kl_merge(k->ln_a + from, k->ln_b + from, k->ln_n - from, s->lines);
                s->lines_ms = kl_length((const uint32_t (*)[2])s->lines, s->n_lines);
                atomic_store_explicit(&s->lines_ready, 1, memory_order_release);
            }
        }
        did = 1;
    }
    const uint32_t pos = atomic_load_explicit(&k->pub_pos, memory_order_relaxed);
    const uint32_t t = (uint32_t)((uint64_t)pos * CDG_RATE / KAR_SR);
    atomic_store_explicit(&k->pad_cue, kar_cue_count(k->cue_a, k->cue_b, k->cue_n, t), memory_order_relaxed);
    /* the title card colouring in is not a line being sung: no progress until the first real line */
    const int title = cue_is_title(k) && t < k->cue_a[1];
    const cdg_t *lc = &k->cdg;
    const int card = title || (k->cue_card && t + 1 >= k->cue_card);
    atomic_store_explicit(&k->pad_prog, card || lc->sing_pkt != lc->wipe_pkt ? -1 : k->view.prog, memory_order_relaxed);
    /* the score's words: the lyrics decoder (at the playhead) saw words coloured in just now; not a
     * title card, nor the dashes counting down a break */
    atomic_store_explicit(&k->pad_words, !card && k->cdg_gen == gen && lc->sing_pkt && lc->hl >= 0 &&
                          lc->pkt - lc->sing_pkt < WORDS_PKTS, memory_order_relaxed);
    return did;
}

/* Worker: health.log, open for more (it starts again at 256 KB) */
static FILE *health_open(const kar_t *k)
{
    char path[KAR_PATH_MAX + 16];
    snprintf(path, sizeof(path), "%s/health.log", k->rec_dir);
    FILE *f = fopen(path, "ab");
    if (f && ftell(f) > 256 * 1024) { fclose(f); f = fopen(path, "wb"); }
    return f;
}

/* Worker: when the music stops (pause, end, or the module closing), the last seconds of the voice's way
 * through go to health.log: from 3 s after, so what the mic does on its own shows too. */
static void trace_step(kar_t *k, int closing)
{
    const uint32_t w = atomic_load_explicit(&k->tr_w, memory_order_acquire);
    if (w - k->tr_r > TRACE_SECS / 2) k->tr_r = w - TRACE_SECS / 2;
    for (; k->tr_r != w; k->tr_r++) {
        if (k->tr[k->tr_r & (TRACE_SECS - 1)].playing) { k->tr_played++; k->tr_stop = 0; }
        else if (k->tr_played && !k->tr_stop) k->tr_stop = k->tr_r + 1u;
    }
    if (k->tr_played < 5 || !(closing || (k->tr_stop && w - k->tr_stop >= 3u))) return;
    k->tr_played = 0;
    k->tr_stop = 0;
    FILE *f = health_open(k);
    if (!f) return;
    fprintf(f, "the music stopped; each second before it, levels in dB: song s | mic left, right | pitch found %% | voice, its gain | all | "
               "biggest jump %% mic, voice | longest wait ms | repeated mic blocks | speaker, gate\n");
    for (uint32_t i = w > TRACE_LOG ? w - TRACE_LOG : 0u; i != w; i++) {
        const struct trace_s *e = &k->tr[i & (TRACE_SECS - 1)];
        fprintf(f, "  %u%s | %.0f %.0f | %d | %.0f %+.1f | %.0f | %.0f %.0f | %.1f | %d | %d %d\n", e->pos / KAR_SR, e->playing ? "" : " stopped",
                (double)e->mic_l, (double)e->mic_r, 100 * e->voiced / (e->n ? e->n : 1), (double)e->voice, (double)e->gain, (double)e->out,
                100.0 * (double)e->mic_step, 100.0 * (double)e->voice_step, (double)e->late_ms, e->same, e->speaker, e->gate);
    }
    fclose(f);
}

/* Worker: one line in health.log for each HEALTH_SECS of playback. */
static void health_step(kar_t *k)
{
    const uint32_t pos = atomic_load_explicit(&k->pub_pos, memory_order_relaxed);
    const uint32_t gen = atomic_load_explicit(&k->pub_gen, memory_order_relaxed);
    if (!gen || !k->w_song || pos <= k->h_pos || pos - k->h_pos < (uint32_t)HEALTH_SECS * KAR_SR) {
        if (!gen || pos < k->h_pos) k->h_pos = pos;          /* stopped, or went back */
        return;
    }
    k->h_pos = pos;
    const uint32_t under = atomic_exchange_explicit(&k->h_underrun, 0, memory_order_relaxed);
    const uint32_t us = atomic_exchange_explicit(&k->h_render_us, 0, memory_order_relaxed);
    const uint32_t lim = atomic_exchange_explicit(&k->h_lim_milli, 1000, memory_order_relaxed);
    const uint32_t clip = atomic_exchange_explicit(&k->h_clip, 0, memory_order_relaxed);
    const uint32_t gates = atomic_exchange_explicit(&k->h_gate, 0, memory_order_relaxed);
    static const char *const spk[] = { "off", "on", "on (heard loudspeakers)", "on (heard feedback)" };
    const int sm = atomic_load_explicit(&k->h_spk, memory_order_relaxed);
    FILE *f = health_open(k);
    if (!f) return;
    fprintf(f, "%s at %u s: waited for decoder %u blocks, slowest render %u us, limiter down to %.1f dB, song in the mic: %.1f at %.1f ms, %.1f dB, "
               "speaker mode %s, gate moved %u times, howls %u, mic clipped %u blocks\n",
            k->w_song->name, pos / KAR_SR, under, us, 20.0 * log10((lim ? lim : 1) / 1000.0),
            (double)k->bl.last_z, (double)k->bl.last_ms, (double)k->bl.last_db,
            spk[sm >= 0 && sm < 4 ? sm : 0], gates, atomic_load_explicit(&k->h_howls, memory_order_relaxed), clip);
    fclose(f);
}

/* Worker: remove the files of the song RT asked for, then rescan. */
static int delete_song(kar_t *k)
{
    if (!atomic_load_explicit(&k->del_pending, memory_order_acquire)) return 0;
    int ok = remove(k->del_path) == 0;
    if (k->del_cdg[0]) ok = remove(k->del_cdg) == 0 && ok;
    atomic_store_explicit(&k->del_pending, 0, memory_order_release);
    do_rescan(k);
    set_status(k, 0, "%s", ok ? "Song deleted" : "Could not delete the song");
    return 1;
}

/* Worker: while the web page watches, rewrite meters.txt in place (no truncate, no rename: the
 * flash sees it only when the page cache is flushed). */
static void meters_step(kar_t *k)
{
    if (!atomic_load_explicit(&k->m_on, memory_order_relaxed)) {
        if (k->m_file) { fclose(k->m_file); k->m_file = NULL; }
        return;
    }
    const double now = mono_us();
    if (now - k->m_last < KAR_METER_MS * 1000.0) return;
    k->m_last = now;
    if (!k->m_file) {
        char path[KAR_PATH_MAX + 16];
        snprintf(path, sizeof(path), "%s/meters.txt", k->rec_dir);
        k->m_file = fopen(path, "wb");
        if (!k->m_file) return;
    }
    char line[KAR_METER_BYTES + 1];
    int n = snprintf(line, sizeof(line), "%u|%.1f|%d|%d|%d|%.1f|%.1f|%.1f|%.1f", ++k->m_seq,
                     atomic_load_explicit(&k->m_mic, memory_order_relaxed) * 0.1,
                     atomic_load_explicit(&k->m_clip, memory_order_relaxed),
                     atomic_load_explicit(&k->m_gate, memory_order_relaxed),
                     atomic_load_explicit(&k->m_voiced, memory_order_relaxed),
                     atomic_load_explicit(&k->m_cents, memory_order_relaxed) * 0.1,
                     atomic_load_explicit(&k->m_midi, memory_order_relaxed) * 0.1,
                     atomic_load_explicit(&k->m_trk, memory_order_relaxed) * 0.1,
                     atomic_load_explicit(&k->m_out, memory_order_relaxed) * 0.1);
    if (n < 0 || n >= KAR_METER_BYTES) return;
    memset(line + n, ' ', (size_t)(KAR_METER_BYTES - n));
    line[KAR_METER_BYTES - 1] = '\n';
    if (fseek(k->m_file, 0, SEEK_SET) == 0 && fwrite(line, 1, KAR_METER_BYTES, k->m_file) == KAR_METER_BYTES)
        fflush(k->m_file);
}

int kar_worker_step(kar_t *k)
{
    int did = free_retired(k);
    meters_step(k);
    did |= save_mic_test(k);
    did |= delete_song(k);
    did |= lyrics_step(k);
    did |= cue_step(k);
    health_step(k);
    trace_step(k, 0);
    did |= bl_step(&k->bl) != 0;
    uint32_t r = atomic_load_explicit(&k->cmd_r, memory_order_relaxed);
    uint32_t w = atomic_load_explicit(&k->cmd_w, memory_order_acquire);
    if (r != w) {
        kar_cmd c = k->cmds[r % KAR_CMD_RING];
        atomic_store_explicit(&k->cmd_r, r + 1, memory_order_release);
        if (c.op == KAR_CMD_RESCAN) do_rescan(k);
        else if (c.op == KAR_CMD_LOAD) do_load(k, c.arg, c.flag);
        else if (c.op == KAR_CMD_SCORE) best_save(k, c.arg, (uint32_t)c.flag);
        else if (c.op == KAR_CMD_VOCUT) cut_save(k, c.arg, (uint32_t)c.flag);
        return 1;
    }
    if (shift_step(k, 1)) return 1;
    if (k->dec_active) { dec_step(k); return 1; }
    if (shift_step(k, 0)) return 1;
    if (viz_step(k)) return 1;
    if (key_step(k)) return 1;
    return did;
}

int kar_debug_retired(const kar_t *k) { return k->nretired; }
const bleed_t *kar_debug_bleed(const kar_t *k) { return &k->bl; }

static void *worker_main(void *arg)
{
    kar_t *k = arg;
#ifdef __linux__
    /* Off the realtime class and off core 3 (the SPI audio core), first thing. */
    struct sched_param sp = { .sched_priority = 0 };
    sched_setscheduler(0, SCHED_OTHER, &sp);
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set); CPU_SET(1, &set); CPU_SET(2, &set);
    sched_setaffinity(0, sizeof(set), &set);
#endif
    while (!atomic_load_explicit(&k->quit, memory_order_acquire))
        if (!kar_worker_step(k)) sleep_ms(5);
    return NULL;
}

/* ================================================================ lifecycle */
kar_t *kar_create(const char *module_dir, const char *extra_dir, int start_thread)
{
    kar_t *k = calloc(1, sizeof(*k));
    if (!k) return NULL;
    k->sr = KAR_SR;
    snprintf(k->dirs[0], KAR_PATH_MAX, "%s/songs", module_dir ? module_dir : ".");
    snprintf(k->dirs[1], KAR_PATH_MAX, "%s", extra_dir ? extra_dir : "");
    {   /* a MIDI karaoke song needs a General MIDI soundfont: soundfont.sf2 in the module's folder or a songs folder, else the bundled one */
        char a[KAR_PATH_MAX], b[KAR_PATH_MAX], c[KAR_PATH_MAX], d[KAR_PATH_MAX];
        snprintf(a, sizeof(a), "%s/soundfont.sf2", module_dir ? module_dir : ".");
        snprintf(b, sizeof(b), "%s/soundfont.sf2", k->dirs[0]);
        snprintf(c, sizeof(c), "%s/soundfont.sf2", k->dirs[1]);
        snprintf(d, sizeof(d), "%s/" MS_BUNDLED, module_dir ? module_dir : ".");
        const char *const paths[] = { a, b, c[0] == '/' || c[1] == ':' ? c : "", d };
        ms_set_paths(paths, 4);
    }
    vocal_init(&k->vocal, k->sr);
    spk_init(&k->spk, k->sr);
    bl_init(&k->bl, k->sr);
    k->spk_auto = 1;
    k->jack = -1;
    blend_init(&k->blend, k->sr);
    vc_init(&k->vc, k->sr);
    k->blend_on = 1;
    k->autokey = 1;
    k->level = k->sc_level = KN_MEDIUM;
    k->echosync = 1;
    k->key_applied = -2;
    k->score_a = k->score_b = -1;
    k->q_wait = -1;
    lim_init(&k->lim, k->sr, -1.0f);
    k->vp = k->vocal.p;
    k->vp.scale = VT_SCALE_CHROMATIC;
    apply_preset(k, 0);
    k->mix = 0.5f;
    k->vgain = k->tgain = 1.0f;
    /* output room for one decode chunk at the worst rate we accept (8 kHz -> 44.1 kHz), plus the flush */
    k->dec_out_cap = (int)((double)(DECODE_CHUNK + 2 * RS_TAPS) * KAR_SR / 8000.0) + 64;
    k->dec_out = malloc((size_t)k->dec_out_cap * 2 * sizeof(int16_t));
    if (!k->dec_out) { free(k); return NULL; }
    snprintf(k->rec_dir, sizeof(k->rec_dir), "%s", module_dir ? module_dir : ".");
    k->rec = calloc(REC_FRAMES, 4 * sizeof(int16_t));      /* optional: without it the mic test refuses */
    /* the key shifter (optional: without it the track plays in its own key) */
    k->sh_w = -1;
    k->sh_src = -1;
    k->ksh = ksh_new();
    k->sh_tmp = malloc((size_t)SH_STEP * 2 * sizeof(int16_t));
    k->sh[0].pcm = malloc((size_t)SH_CAP * 2 * sizeof(int16_t));
    k->sh[1].pcm = malloc((size_t)SH_CAP * 2 * sizeof(int16_t));
    if (!k->ksh || !k->sh_tmp || !k->sh[0].pcm || !k->sh[1].pcm) {
        ksh_free(k->ksh);
        k->ksh = NULL;
    }
    atomic_store(&k->sh_using, -1);
    atomic_store(&k->h_lim_milli, 1000u);
    cdg_reset(&k->cdg);
    cdg_view_reset(&k->view);
    cdg_reset(&k->cue_cdg);
    atomic_store(&k->pad_prog, -1);
    set_status(k, 1, "Starting%s", "");
    {   /* the phone queue's link (optional: without it the module is as it was) */
        char hello[512];
        int n = snprintf(hello, sizeof(hello), "\"presets\":[");
        for (int i = 0; i < KAR_PRESETS; i++) n += snprintf(hello + n, sizeof(hello) - (size_t)n, "%s\"%s\"", i ? "," : "", kar_presets[i].name);
        n += snprintf(hello + n, sizeof(hello) - (size_t)n, "],\"harmonies\":[");
        for (int i = 0; i < KAR_HARM_COUNT; i++) n += snprintf(hello + n, sizeof(hello) - (size_t)n, "%s\"%s\"", i ? "," : "", kar_harmony_names[i]);
        snprintf(hello + n, sizeof(hello) - (size_t)n, "]");
        k->link = lk_new(LK_SOCKET, hello);
    }
    send_cmd(k, KAR_CMD_RESCAN, 0, 0);
    if (start_thread) {
        lk_start(k->link);
        if (pthread_create(&k->th, NULL, worker_main, k) == 0) k->th_on = 1;
        else set_status(k, 0, "Worker thread failed%s", "");
    }
    return k;
}

lk_link *kar_debug_link(kar_t *k) { return k->link; }

void kar_destroy(kar_t *k)
{
    if (!k) return;
    atomic_store_explicit(&k->quit, 1, memory_order_release);
    if (k->th_on) pthread_join(k->th, NULL);
    trace_step(k, 1);
    lk_free(k->link);
    if (k->m_file) fclose(k->m_file);
    dec_stop(k);
    kj_stop(k);
    viz_free(k->vz);
    kc_free(k);
    free(k->best);
    /* the audio thread is gone: everything can go */
    void *seen[MAX_RETIRED + 4];
    int ns = 0;
    for (int i = 0; i < k->nretired; i++) {
        if (k->retired[i].is_lib) kar_library_free(k->retired[i].p); else song_free(k->retired[i].p);
        seen[ns++] = k->retired[i].p;
    }
    kar_song *s = atomic_load(&k->pub_song);
    kar_library *l = atomic_load(&k->pub_lib);
    int s_seen = 0, l_seen = 0;
    for (int i = 0; i < ns; i++) { if (seen[i] == s) s_seen = 1; if (seen[i] == l) l_seen = 1; }
    if (!s_seen) song_free(s);
    if (!l_seen) kar_library_free(l);
    free(k->dec_out);
    free(k->rec);
    ksh_free(k->ksh);
    free(k->sh_tmp);
    free(k->sh[0].pcm);
    free(k->sh[1].pcm);
    ms_unload();
    free(k);
}
