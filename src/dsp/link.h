/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * The link to the phone queue (sidecar/): a Unix socket, newline-delimited JSON both ways.
 * The sidecar listens on LK_SOCKET and is always running; we connect while the module is loaded,
 * and try again every second when it isn't there.
 *
 * THREADS
 *   Audio thread: lk_pop, lk_ack_push, lk_pos, lk_live_on, lk_live, lk_publish. No allocation, locks or I/O.
 *   Worker: lk_set_library, lk_set_words (a mutex shared with the link thread only, never the audio thread).
 *   Link thread: the socket, the parsing (lk_feed) and the writing (lk_collect).
 *
 * link -> audio: a single-producer ring of parsed commands; audio -> link: a ring of answers, the
 * playhead as one atomic word, and a seqlock snapshot of everything else, written when it changes.
 *
 * TO US      {"seq":7,"cmd":"queue_add","song":"<id>","who":"Sam"}   also: queue_remove {id}, queue_move {id,to},
 *            queue_clear, load {song,who}, play, pause, skip, stop, restart, seek {ms}, rescan,
 *            param {key,val}, join {url,pin}, live {on},
 *            tv {n,val} (a TV found: its place and name), cast {n,val} (LK_CAST_*, with a name or what went wrong),
 *            find {n,val} (how looking up lyrics (n 0) or pictures (n 1) stands, in words for the Remote UI)
 * FROM US    hello {session,presets,harmonies} / library {songs:[[id,name],..]} / words {gen,lines,notes} /
 *            state {...} on any change (breaks: [[from,to],..] ms, the long gaps in the singing; a duel has turns: [ms,..], and score a and b) / pos {gen,pos_ms,playing} every second, and on play, pause and a seek /
 *            live {cents,on,keyed,score,tune,words,notes,sung,hit,since,a,b,line,q,run,stars} ten times a second at most, between live {on:1} and {on:0} /
 *            viz {gen,hz,d}: the song's loudness, 3 bytes (bass, middle, top) 25 times a second, base64; no d = none (yet) /
 *            cast {do,n}: find, start (the nth TV of the last list), code (n is the four digits an Apple TV shows) or stop, from the Move's screen;
 *            also lyrics / art: look the songs without them up online (the Remote UI's buttons; the answer comes as find) /
 *            track_ended {gen,song,who} / ack {seq,ok,id}
 */
#ifndef TINYKARAOKE_LINK_H
#define TINYKARAOKE_LINK_H

#include <stddef.h>
#include <stdint.h>

#include "duel.h"
#include "library.h"

#define LK_SOCKET  "/tmp/tinykaraoke.sock"    /* or $TINYKARAOKE_SOCK */
#define LK_WHO     DUEL_WHO                   /* a singer's name, bytes with the NUL; "Ann vs Zoe" is a duel (duel.h) */
#define LK_VAL     72
#define LK_RING    64
#define LK_QUEUE   32
#define LK_LINE    1024                       /* longest line to us; a longer one is thrown away */
#define LK_OUT_MAX (16u << 20)                /* this much unsent: the other end is stuck, hang up */

enum { LK_NONE = 0, LK_PARAM, LK_PLAY, LK_PAUSE, LK_SKIP, LK_STOP, LK_RESTART, LK_SEEK, LK_LOAD, LK_QADD, LK_QREMOVE,
       LK_QMOVE, LK_QCLEAR, LK_RESCAN, LK_JOIN, LK_TV, LK_CAST, LK_FIND };
enum { LK_CAST_OFF = 0, LK_CAST_FINDING, LK_CAST_LIST, LK_CAST_STARTING, LK_CAST_ON, LK_CAST_FAILED,
       LK_CAST_CODE };                                                                                           /* what the sidecar says */
enum { LK_DO_FIND = 1, LK_DO_START, LK_DO_STOP, LK_DO_CODE, LK_DO_LYRICS, LK_DO_ART };                                              /* what the Move asks */
#define LK_TVS     8                          /* listed on the Move */

typedef struct {
    int      op;
    uint32_t seq;                /* for the answer; 0 = none wanted */
    uint32_t id;                 /* a queue entry */
    int      n;                  /* library index; place to move to; ms */
    uint64_t song;               /* the song meant: checked against the library, which may have changed */
    char     key[12], val[LK_VAL];   /* param; who is in val; join: url in val, pin in key */
} lk_cmd;

typedef struct { uint32_t seq, id; int ok; } lk_ack;

/* what the phones see; no pointers but to static strings */
typedef struct {
    uint32_t gen, cdg, dur_ms;
    int      playing, buffering, loading, ended, q_n, q_secs;
    uint64_t song;
    const char *preset, *harmony;
    int      key, polish, tune, formant, echo, reverb, mix, vocut, vocut_mel, mic_mute, mic_gain, speaker, blend, autokey, echosync;
    const char *level, *score_level;  /* how far off a note still counts */
    int      score_id, score, score_tune, score_words, score_notes, score_best, score_new;
    int      score_a, score_b;       /* a duel's two (-1: no duel, or that one didn't sing) */
    int      score_bonus, score_stars;   /* the points in score for good lines; 0-5 */
    int      turns_n;                /* a duel: when the mic changes hands, ms (duel_turns) */
    uint32_t turns[DUEL_TURNS];
    int      breaks_n;               /* long gaps in the singing, ms: from, to (kar_breaks) */
    uint32_t breaks[KAR_BREAKS][2];
    int      best;                   /* this song's best so far (at this level, if it has notes), -1 none */
    char     name[KAR_NAME_MAX], msg[96], who[LK_WHO], score_who[LK_WHO];
    struct { uint64_t song; uint32_t id; char who[LK_WHO]; } q[LK_QUEUE];
} lk_snap;

/* the singing, for a TV page's meter */
typedef struct {
    int on, cents;               /* a note is being sung; how far it is from the nearest one that fits, -127..127 */
    int keyed;                   /* ... in the song's key; 0: of all twelve, the key isn't known */
    int score, tune, words, notes;   /* so far, 0-100; -1 not yet, or the song has none (a duel: of whoever's turn it is) */
    int a, b;                    /* a duel: both scores so far, -1 not yet */
    float sung;                  /* MIDI number, as if the song played in its own key; 0 nothing */
    int hit;                     /* ... and it is the note asked for */
    uint32_t since_ms;           /* where in the song that began */
    int line, q, run;            /* the line last judged: a count of them (16 bits), 0-100, and the good ones in a row */
    int stars;                   /* tenths, 0-50: filling as the song goes by */
} lk_livev;

typedef struct lk_link lk_link;

/* hello: the inside of a JSON object sent on connecting ("\"presets\":[...]"); copied */
lk_link *lk_new(const char *path, const char *hello);
int      lk_start(lk_link *l);                /* the thread; 0 ok */
void     lk_free(lk_link *l);                 /* stops it first */

/* audio thread (l may be NULL) */
int  lk_pop(lk_link *l, lk_cmd *c);
void lk_ack_push(lk_link *l, uint32_t seq, int ok, uint32_t id);
void lk_pos(lk_link *l, uint32_t gen, uint32_t pos_ms, int playing);
int  lk_live_on(const lk_link *l);            /* somebody watches the meter */
void lk_live(lk_link *l, const lk_livev *v);
void lk_cast(lk_link *l, int what, int n);    /* LK_DO_*, n up to 16383; the latest wins */
void lk_publish(lk_link *l, const lk_snap *s);

/* worker */
void lk_set_library(lk_link *l, const kar_library *lib);
/* takes both (malloc'd): the words (NULL: the lyrics are pictures) and the tune (NULL: not known) */
void lk_set_words(lk_link *l, uint32_t gen, char *words, char *notes);
/* the song's loudness profile (viz_json, malloc'd; NULL: not ready, or none), sent as {ev:viz,gen,hz,d} */
void lk_set_viz(lk_link *l, uint32_t gen, char *body);

/* link thread (and the tests, which have no thread) */
void lk_feed(lk_link *l, const char *line);
void lk_connected(lk_link *l);                /* a new connection: say everything again */
/* what there is to say now: appended to the pending output. Returns it (*n bytes); lk_sent drops the first n. */
const char *lk_collect(lk_link *l, double now_ms, size_t *n);
void lk_sent(lk_link *l, size_t n);

#endif
