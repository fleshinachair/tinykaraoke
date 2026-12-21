/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE            /* SOCK_CLOEXEC, sched_setaffinity */
#endif
#include "link.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <afunix.h>
#include <windows.h>
typedef SOCKET sock_t;
#define NO_SOCK INVALID_SOCKET
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
typedef int sock_t;
#define NO_SOCK (-1)
#endif

#define POS_MS      1000.0         /* the playhead is sent this often while playing */
#define POS_JUMP_MS 250.0          /* ... and when it is this far from where it should be */
#define LIVE_MS     90.0           /* between two meter readings (and the thread looks every 25) */
#define RETRY_MS    1000
#define POLL_MS     25

typedef struct { char *p; size_t n, cap; int bad; } sbuf;

struct lk_link {
    char path[108];
    char *hello;
    char session[24];
    /* link -> audio */
    lk_cmd cmds[LK_RING];
    _Atomic uint32_t cw, cr;
    /* audio -> link */
    lk_ack acks[LK_RING];
    _Atomic uint32_t aw, ar;
    _Atomic uint64_t pos;          /* gen << 32 | ms << 1 | playing */
    _Atomic int live_on;           /* link -> audio: the meter is wanted */
    _Atomic uint64_t live;         /* audio -> link: lk_livev packed, 0 = none yet */
    _Atomic uint64_t live2;        /* the rest of it: the pitch sung, hit or not, and since when */
    _Atomic uint64_t live3;        /* and the lines */
    _Atomic uint32_t cast;         /* audio -> link: count << 18 | what << 14 | n */
    _Atomic uint32_t sseq;         /* odd: being written */
    lk_snap snap;
    /* worker -> link, under mx */
    pthread_mutex_t mx;
    char *lib;                     /* the "library" line */
    size_t lib_n;
    uint64_t *ids;                 /* the songs' ids, in library order */
    int nids;
    uint32_t lib_rev;
    char *words, *notes;
    uint32_t words_gen, words_rev;
    char *viz;                     /* the loudness profile (viz.h): the inside of a JSON object, or NULL */
    uint32_t viz_gen, viz_rev, viz_sent;
    /* link thread */
    pthread_t th;
    int th_on;
    _Atomic int quit;
    uint32_t sseq_sent, lib_sent, words_sent, ended_gen;
    int fresh;                     /* just connected: hello is due */
    uint64_t pos_sent;
    double pos_at;
    uint32_t cast_seen;
    uint64_t live_sent, live2_sent, live3_sent;
    double live_at;
    lk_snap cur;                   /* the last snapshot read */
    sbuf out;
};

/* ---------------------------------------------------------------- text */
static void sb_add(sbuf *b, const char *s, size_t n)
{
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 4096;
        while (c < b->n + n + 1) c *= 2;
        char *p = realloc(b->p, c);
        if (!p) { b->bad = 1; return; }
        b->p = p;
        b->cap = c;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = '\0';
}

static void sb_str(sbuf *b, const char *s) { sb_add(b, s, strlen(s)); }

/* "s", escaped */
static void sb_json(sbuf *b, const char *s)
{
    char e[KAR_NAME_MAX * 6 + 1];
    sb_str(b, "\"");
    if (kar_json_escape(e, (int)sizeof(e), s) >= 0) sb_str(b, e);
    sb_str(b, "\"");
}

static void sb_kv(sbuf *b, const char *k, long v)
{
    char t[64];
    snprintf(t, sizeof(t), ",\"%s\":%ld", k, v);
    sb_str(b, t);
}

static void sb_kid(sbuf *b, const char *k, uint64_t id)
{
    char t[64];
    snprintf(t, sizeof(t), ",\"%s\":\"%016llx\"", k, (unsigned long long)id);
    sb_str(b, t);
}

static void sb_ks(sbuf *b, const char *k, const char *s)
{
    sb_str(b, ",\"");
    sb_str(b, k);
    sb_str(b, "\":");
    sb_json(b, s ? s : "");
}

static int hex4(const char *p, unsigned *v)
{
    *v = 0;
    for (int i = 0; i < 4; i++) {
        const char c = p[i];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return 0;
        *v = *v * 16 + (unsigned)d;
    }
    return 1;
}

static size_t put_utf8(char *o, unsigned c)
{
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) { o[0] = (char)(0xE0 | c >> 12); o[1] = (char)(0x80 | (c >> 6 & 63)); o[2] = (char)(0x80 | (c & 63)); return 3; }
    o[0] = (char)(0xF0 | c >> 18); o[1] = (char)(0x80 | (c >> 12 & 63)); o[2] = (char)(0x80 | (c >> 6 & 63)); o[3] = (char)(0x80 | (c & 63));
    return 4;
}

/* one JSON string at p (its opening quote): decoded into out, cut at cap on a whole character. Returns what follows, or NULL. */
static const char *js_string(const char *p, char *out, size_t cap)
{
    size_t n = 0;
    int full = 0;
    if (*p++ != '"') return NULL;
    while (*p && *p != '"') {
        char u[4];
        size_t un = 1;
        if (*p == '\\') {
            p++;
            unsigned v, lo;
            switch (*p) {
            case 'n': u[0] = '\n'; p++; break;
            case 't': u[0] = '\t'; p++; break;
            case 'r': u[0] = '\r'; p++; break;
            case 'b': case 'f': u[0] = ' '; p++; break;
            case '"': case '\\': case '/': u[0] = *p++; break;
            case 'u':
                if (!hex4(p + 1, &v)) return NULL;
                p += 5;
                if (v >= 0xD800 && v < 0xDC00 && p[0] == '\\' && p[1] == 'u' && hex4(p + 2, &lo) && lo >= 0xDC00 && lo < 0xE000) {
                    v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
                    p += 6;
                } else if (v >= 0xD800 && v < 0xE000) v = '?';
                if (!v) v = ' ';
                un = put_utf8(u, v);
                break;
            default: return NULL;
            }
        } else {
            const unsigned char c = (unsigned char)*p;
            un = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
            for (size_t i = 0; i < un; i++) { if (!p[i]) return NULL; u[i] = p[i]; }
            p += un;
        }
        if (full || n + un >= cap) full = 1;
        else { memcpy(out + n, u, un); n += un; }
    }
    if (*p != '"') return NULL;
    out[n] = '\0';
    return p + 1;
}

static const char *ws(const char *p) { while (*p == ' ' || *p == '\t') p++; return p; }

/* the value of key in a flat JSON object, as text; "" if it isn't there. 0 if the line isn't one. */
static int js_get(const char *line, const char *key, char *out, size_t cap)
{
    out[0] = '\0';
    const char *p = ws(line);
    if (*p++ != '{') return 0;
    p = ws(p);
    if (*p == '}') return 1;
    for (;;) {
        char k[16], skip[LK_LINE];
        p = js_string(ws(p), k, sizeof(k));
        if (!p || *(p = ws(p)) != ':') return 0;
        p = ws(p + 1);
        const int hit = !strcmp(k, key);
        char *to = hit ? out : skip;
        const size_t room = hit ? cap : sizeof(skip);
        if (*p == '"') { if (!(p = js_string(p, to, room))) return 0; }
        else {
            size_t n = 0;
            while (*p && *p != ',' && *p != '}' && *p != ' ') {
                if (*p == '{' || *p == '[') return 0;
                if (n + 1 < room) to[n++] = *p;
                p++;
            }
            if (!n) return 0;
            to[n] = '\0';
        }
        if (hit) return 1;
        p = ws(p);
        if (*p == '}') return 1;
        if (*p++ != ',') return 0;
    }
}

/* a name as the Move's screen, "state" and the saved queue can carry it: no quotes, backslashes or controls */
static void clean_name(char *s)
{
    char *o = s;
    for (const char *p = s; *p; p++) {
        char c = *p;
        if ((unsigned char)c < 32 || c == 127) c = ' ';
        else if (c == '"') c = '\'';
        else if (c == '\\' || c == '|') c = '/';
        if (c == ' ' && (o == s || o[-1] == ' ')) continue;
        *o++ = c;
    }
    while (o > s && o[-1] == ' ') o--;
    *o = '\0';
}

/* ---------------------------------------------------------------- audio thread */
int lk_pop(lk_link *l, lk_cmd *c)
{
    if (!l) return 0;
    const uint32_t r = atomic_load_explicit(&l->cr, memory_order_relaxed);
    if (r == atomic_load_explicit(&l->cw, memory_order_acquire)) return 0;
    *c = l->cmds[r % LK_RING];
    atomic_store_explicit(&l->cr, r + 1, memory_order_release);
    return 1;
}

void lk_ack_push(lk_link *l, uint32_t seq, int ok, uint32_t id)
{
    if (!l || !seq) return;
    const uint32_t w = atomic_load_explicit(&l->aw, memory_order_relaxed);
    if (w - atomic_load_explicit(&l->ar, memory_order_acquire) >= LK_RING) return;
    l->acks[w % LK_RING] = (lk_ack){ seq, id, ok };
    atomic_store_explicit(&l->aw, w + 1, memory_order_release);
}

void lk_pos(lk_link *l, uint32_t gen, uint32_t pos_ms, int playing)
{
    if (l) atomic_store_explicit(&l->pos, (uint64_t)gen << 32 | (pos_ms & 0x7FFFFFFFu) << 1 | (playing ? 1u : 0u), memory_order_relaxed);
}

void lk_publish(lk_link *l, const lk_snap *s)
{
    if (!l) return;
    const uint32_t q = atomic_load_explicit(&l->sseq, memory_order_relaxed);
    atomic_store_explicit(&l->sseq, q + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    l->snap = *s;
    atomic_store_explicit(&l->sseq, q + 2, memory_order_release);
}

int lk_live_on(const lk_link *l) { return l && atomic_load_explicit(&l->live_on, memory_order_relaxed); }

static uint64_t pack8(int v, int lo, int hi) { return (uint64_t)((v < lo ? lo : v > hi ? hi : v) + 128); }

void lk_live(lk_link *l, const lk_livev *v)
{
    if (!l) return;
    const uint64_t w = 1u | (uint64_t)(v->on != 0) << 1 | (uint64_t)(v->keyed != 0) << 2 | pack8(v->on ? v->cents : 0, -127, 127) << 8 |
                       pack8(v->score, -1, 100) << 16 | pack8(v->tune, -1, 100) << 24 | pack8(v->words, -1, 100) << 32 | pack8(v->notes, -1, 100) << 40 |
                       pack8(v->a, -1, 100) << 48 | pack8(v->b, -1, 100) << 56;
    /* the two may be a block apart when read: each makes sense alone */
    const int sung = (int)(v->sung * 16.0f + 0.5f);
    const uint64_t w2 = (uint64_t)(v->sung > 0.0f ? (sung > 2047 ? 2047 : sung) : 0) << 32 | (uint64_t)(v->hit != 0) << 43 | v->since_ms;
    const uint64_t w3 = (uint64_t)(v->line & 0xffff) | pack8(v->q, 0, 100) << 16 | pack8(v->run, 0, 99) << 24 | pack8(v->stars, 0, 50) << 32;
    atomic_store_explicit(&l->live2, w2, memory_order_relaxed);
    atomic_store_explicit(&l->live3, w3, memory_order_relaxed);
    atomic_store_explicit(&l->live, w, memory_order_relaxed);
}

void lk_cast(lk_link *l, int what, int n)
{
    if (!l) return;
    const uint32_t was = atomic_load_explicit(&l->cast, memory_order_relaxed);
    atomic_store_explicit(&l->cast, ((was >> 18) + 1u) << 18 | (uint32_t)(what & 15) << 14 | (uint32_t)(n & 16383), memory_order_relaxed);
}

/* ---------------------------------------------------------------- worker */
void lk_set_library(lk_link *l, const kar_library *lib)
{
    if (!l) return;
    sbuf b = { 0 };
    const int n = lib ? lib->count : 0;
    uint64_t *ids = malloc((size_t)(n > 0 ? n : 1) * sizeof(*ids));
    sb_str(&b, "{\"ev\":\"library\",\"songs\":[");
    for (int i = 0; i < n && ids; i++) {
        char t[32];
        ids[i] = lib->e[i].id;
        snprintf(t, sizeof(t), "%s[\"%016llx\",", i ? "," : "", (unsigned long long)ids[i]);
        sb_str(&b, t);
        sb_json(&b, lib->e[i].name);
        sb_str(&b, ",");                            /* its files, for the service's artwork (never sent on to phones) */
        sb_json(&b, lib->e[i].path);
        sb_str(&b, ",");
        sb_json(&b, lib->e[i].cdg_path);
        sb_str(&b, "]");
    }
    sb_str(&b, "]}\n");
    if (b.bad || !ids) { free(b.p); free(ids); return; }
    pthread_mutex_lock(&l->mx);
    char *old = l->lib;
    uint64_t *oldi = l->ids;
    l->lib = b.p;
    l->lib_n = b.n;
    l->ids = ids;
    l->nids = n;
    l->lib_rev++;
    pthread_mutex_unlock(&l->mx);
    free(old);
    free(oldi);
}

void lk_set_viz(lk_link *l, uint32_t gen, char *body)
{
    if (!l) { free(body); return; }
    pthread_mutex_lock(&l->mx);
    char *old = l->viz;
    l->viz = body;
    l->viz_gen = gen;
    l->viz_rev++;
    pthread_mutex_unlock(&l->mx);
    free(old);
}

void lk_set_words(lk_link *l, uint32_t gen, char *words, char *notes)
{
    if (!l) { free(words); free(notes); return; }
    pthread_mutex_lock(&l->mx);
    char *old = l->words, *oldn = l->notes;
    l->words = words;
    l->notes = notes;
    l->words_gen = gen;
    l->words_rev++;
    pthread_mutex_unlock(&l->mx);
    free(old);
    free(oldn);
}

/* ---------------------------------------------------------------- link thread: in */
static int push_cmd(lk_link *l, const lk_cmd *c)
{
    const uint32_t w = atomic_load_explicit(&l->cw, memory_order_relaxed);
    if (w - atomic_load_explicit(&l->cr, memory_order_acquire) >= LK_RING) return 0;
    l->cmds[w % LK_RING] = *c;
    atomic_store_explicit(&l->cw, w + 1, memory_order_release);
    return 1;
}

static int song_index(lk_link *l, uint64_t id)
{
    int at = -1;
    pthread_mutex_lock(&l->mx);
    for (int i = 0; i < l->nids && at < 0; i++) if (l->ids[i] == id) at = i;
    pthread_mutex_unlock(&l->mx);
    return at;
}

static void say_ack(lk_link *l, uint32_t seq, int ok, uint32_t id)
{
    if (!seq) return;
    char t[96];
    snprintf(t, sizeof(t), "{\"ev\":\"ack\",\"seq\":%u,\"ok\":%s,\"id\":%u}\n", (unsigned)seq, ok ? "true" : "false", (unsigned)id);
    sb_str(&l->out, t);
}

void lk_feed(lk_link *l, const char *line)
{
    static const struct { const char *name; int op; } ops[] = {
        { "param", LK_PARAM }, { "play", LK_PLAY }, { "pause", LK_PAUSE }, { "skip", LK_SKIP }, { "stop", LK_STOP },
        { "restart", LK_RESTART }, { "seek", LK_SEEK }, { "load", LK_LOAD }, { "queue_add", LK_QADD },
        { "queue_remove", LK_QREMOVE }, { "queue_move", LK_QMOVE }, { "queue_clear", LK_QCLEAR }, { "rescan", LK_RESCAN },
        { "join", LK_JOIN }, { "tv", LK_TV }, { "cast", LK_CAST }, { "find", LK_FIND } };
    /* the settings the phones may change; nothing else gets through */
    static const char *const params[] = { "key", "preset", "polish", "tune", "harmony", "formant", "echo", "reverb", "mix", "vocut",
                                          "mic_mute", "mic_gain", "speaker", "blend", "autokey", "echosync", "level" };
    char t[40], line_cmd[16];
    lk_cmd c;
    memset(&c, 0, sizeof(c));
    if (!js_get(line, "cmd", t, sizeof(t))) return;
    snprintf(line_cmd, sizeof(line_cmd), "%.15s", t);
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) if (!strcmp(t, ops[i].name)) c.op = ops[i].op;
    js_get(line, "seq", t, sizeof(t));
    c.seq = (uint32_t)strtoul(t, NULL, 10);
    if (!strcmp(line_cmd, "live")) {                  /* not for the audio thread's ring: only a flag */
        js_get(line, "on", t, sizeof(t));
        atomic_store_explicit(&l->live_on, t[0] == '1', memory_order_relaxed);
        l->live_sent = 0;
        say_ack(l, c.seq, 1, 0);
        return;
    }
    int ok = c.op != LK_NONE;
    if (c.op == LK_PARAM) {
        ok = 0;
        js_get(line, "key", c.key, sizeof(c.key));
        js_get(line, "val", c.val, sizeof(c.val));
        for (size_t i = 0; i < sizeof(params) / sizeof(params[0]); i++) if (!strcmp(c.key, params[i])) ok = c.val[0] != '\0';
    } else if (c.op == LK_LOAD || c.op == LK_QADD) {
        js_get(line, "song", t, sizeof(t));
        c.song = strtoull(t, NULL, 16);
        c.n = song_index(l, c.song);
        js_get(line, "who", c.val, LK_WHO);
        clean_name(c.val);
        ok = c.n >= 0;
    } else if (c.op == LK_QREMOVE || c.op == LK_QMOVE) {
        js_get(line, "id", t, sizeof(t));
        c.id = (uint32_t)strtoul(t, NULL, 10);
        js_get(line, "to", t, sizeof(t));
        c.n = atoi(t);
        ok = c.id != 0;
    } else if (c.op == LK_SEEK) {
        js_get(line, "ms", t, sizeof(t));
        c.n = atoi(t);
        ok = t[0] != '\0' && c.n >= 0;
    } else if (c.op == LK_TV || c.op == LK_CAST || c.op == LK_FIND) {
        js_get(line, "n", t, sizeof(t));
        c.n = atoi(t);
        js_get(line, "val", c.val, sizeof(c.val));
        clean_name(c.val);
        ok = t[0] != '\0' && c.n >= 0;
    } else if (c.op == LK_JOIN) {
        js_get(line, "url", c.val, sizeof(c.val));
        js_get(line, "pin", c.key, sizeof(c.key));
        clean_name(c.val);
        clean_name(c.key);
    }
    if (!ok || !push_cmd(l, &c)) say_ack(l, c.seq, 0, 0);
}

/* ---------------------------------------------------------------- link thread: out */
void lk_connected(lk_link *l)
{
    l->out.n = 0;
    l->out.bad = 0;
    l->fresh = 1;
    l->sseq_sent = l->lib_sent = l->words_sent = l->viz_sent = 0;
    l->pos_sent = 0;
    l->pos_at = l->live_at = -1e12;
    l->live_sent = 0;
    l->cast_seen = atomic_load_explicit(&l->cast, memory_order_relaxed);   /* asked of nobody: forget it */
    atomic_store_explicit(&l->live_on, 0, memory_order_relaxed);   /* a new listener asks for it again */
}

static int read_snap(lk_link *l, lk_snap *s, uint32_t *rev)
{
    for (int tries = 0; tries < 8; tries++) {
        const uint32_t q = atomic_load_explicit(&l->sseq, memory_order_acquire);
        if (q & 1u) continue;
        *s = l->snap;
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&l->sseq, memory_order_relaxed) == q) { *rev = q; return q != 0; }
    }
    return 0;                                         /* being written over and over: next time */
}

static void say_state(sbuf *b, const lk_snap *s)
{
    sb_str(b, "{\"ev\":\"state\"");
    sb_kv(b, "gen", (long)s->gen);
    sb_kv(b, "cdg", (long)s->cdg);
    sb_kv(b, "dur_ms", (long)s->dur_ms);
    sb_kv(b, "playing", s->playing);
    sb_kv(b, "buffering", s->buffering);
    sb_kv(b, "loading", s->loading);
    sb_kv(b, "ended", s->ended);
    sb_kv(b, "next_in", s->q_secs);
    sb_kv(b, "best", s->best);
    if (s->gen) sb_kid(b, "song", s->song);
    sb_ks(b, "name", s->name);
    sb_ks(b, "who", s->who);
    sb_ks(b, "msg", s->msg);
    sb_str(b, ",\"params\":{\"preset\":");
    sb_json(b, s->preset ? s->preset : "");
    sb_ks(b, "harmony", s->harmony);
    const struct { const char *k; int v; } p[] = {
        { "key", s->key }, { "polish", s->polish }, { "tune", s->tune }, { "formant", s->formant }, { "echo", s->echo },
        { "reverb", s->reverb }, { "mix", s->mix }, { "vocut", s->vocut }, { "vocut_mel", s->vocut_mel }, { "mic_mute", s->mic_mute }, { "mic_gain", s->mic_gain },
        { "speaker", s->speaker }, { "blend", s->blend }, { "autokey", s->autokey }, { "echosync", s->echosync } };
    for (size_t i = 0; i < sizeof(p) / sizeof(p[0]); i++) sb_kv(b, p[i].k, p[i].v);
    sb_ks(b, "level", s->level);
    sb_str(b, "},\"score\":{\"id\":");
    char t[48];                                     /* ",[1234567890,1234567890]" is 23 */
    snprintf(t, sizeof(t), "%d", s->score_id);
    sb_str(b, t);
    sb_kv(b, "score", s->score);
    sb_kv(b, "tune", s->score_tune);
    sb_kv(b, "words", s->score_words);
    sb_kv(b, "notes", s->score_notes);
    sb_ks(b, "level", s->score_level);
    sb_kv(b, "best", s->score_best);
    sb_kv(b, "new", s->score_new);
    sb_kv(b, "a", s->score_a);
    sb_kv(b, "b", s->score_b);
    sb_kv(b, "bonus", s->score_bonus);
    sb_kv(b, "stars", s->score_stars);
    sb_ks(b, "who", s->score_who);
    sb_str(b, "},\"turns\":[");
    for (int i = 0; i < s->turns_n && i < DUEL_TURNS; i++) {
        snprintf(t, sizeof(t), i ? ",%u" : "%u", (unsigned)s->turns[i]);
        sb_str(b, t);
    }
    sb_str(b, "],\"breaks\":[");
    for (int i = 0; i < s->breaks_n && i < KAR_BREAKS; i++) {
        snprintf(t, sizeof(t), "%s[%u,%u]", i ? "," : "", (unsigned)s->breaks[i][0], (unsigned)s->breaks[i][1]);
        sb_str(b, t);
    }
    sb_str(b, "],\"queue\":[");
    for (int i = 0; i < s->q_n && i < LK_QUEUE; i++) {
        snprintf(t, sizeof(t), "%s{\"id\":%u", i ? "," : "", (unsigned)s->q[i].id);
        sb_str(b, t);
        sb_kid(b, "song", s->q[i].song);
        sb_ks(b, "who", s->q[i].who);
        sb_str(b, "}");
    }
    sb_str(b, "]}\n");
}

const char *lk_collect(lk_link *l, double now, size_t *n)
{
    sbuf *b = &l->out;
    char t[320];
    if (l->fresh) {
        l->fresh = 0;
        sb_str(b, "{\"ev\":\"hello\",\"v\":1");
        sb_ks(b, "session", l->session);
        if (l->hello && l->hello[0]) { sb_str(b, ","); sb_str(b, l->hello); }
        sb_str(b, "}\n");
    }
    pthread_mutex_lock(&l->mx);
    if (l->lib && l->lib_rev != l->lib_sent) { sb_add(b, l->lib, l->lib_n); l->lib_sent = l->lib_rev; }
    if (l->words_rev != l->words_sent) {
        snprintf(t, sizeof(t), "{\"ev\":\"words\",\"gen\":%u,\"lines\":", (unsigned)l->words_gen);
        sb_str(b, t);
        sb_str(b, l->words ? l->words : "null");
        if (l->notes) { sb_str(b, ",\"notes\":"); sb_str(b, l->notes); }
        sb_str(b, "}\n");
        l->words_sent = l->words_rev;
    }
    if (l->viz_rev != l->viz_sent) {
        snprintf(t, sizeof(t), "{\"ev\":\"viz\",\"gen\":%u", (unsigned)l->viz_gen);
        sb_str(b, t);
        if (l->viz) { sb_str(b, ","); sb_str(b, l->viz); }
        sb_str(b, "}\n");
        l->viz_sent = l->viz_rev;
    }
    pthread_mutex_unlock(&l->mx);

    uint32_t ar = atomic_load_explicit(&l->ar, memory_order_relaxed);
    const uint32_t aw = atomic_load_explicit(&l->aw, memory_order_acquire);
    uint32_t rev;
    if (atomic_load_explicit(&l->sseq, memory_order_acquire) != l->sseq_sent && read_snap(l, &l->cur, &rev)) {
        l->sseq_sent = rev;
        say_state(b, &l->cur);
        if (!l->cur.ended) l->ended_gen = 0;
        else if (l->cur.gen && l->ended_gen != l->cur.gen) {
            l->ended_gen = l->cur.gen;
            snprintf(t, sizeof(t), "{\"ev\":\"track_ended\",\"gen\":%u", (unsigned)l->cur.gen);
            sb_str(b, t);
            sb_kid(b, "song", l->cur.song);
            sb_ks(b, "who", l->cur.who);
            sb_str(b, "}\n");
        }
    }
    /* answers after the state they made: whoever asked sees it at once */
    for (; ar != aw; ar++) {
        const lk_ack a = l->acks[ar % LK_RING];
        atomic_store_explicit(&l->ar, ar + 1, memory_order_release);
        say_ack(l, a.seq, a.ok, a.id);
    }

    const uint64_t pos = atomic_load_explicit(&l->pos, memory_order_relaxed);
    const double ms = (double)((uint32_t)pos >> 1), was = (double)((uint32_t)l->pos_sent >> 1);
    const int play = (int)(pos & 1u), wplay = (int)(l->pos_sent & 1u);
    const double expect = wplay ? was + (now - l->pos_at) : was;
    if ((pos >> 32) && (pos >> 32 != l->pos_sent >> 32 || play != wplay || (play && now - l->pos_at >= POS_MS) ||
                        ms - expect > POS_JUMP_MS || expect - ms > POS_JUMP_MS)) {
        snprintf(t, sizeof(t), "{\"ev\":\"pos\",\"gen\":%u,\"pos_ms\":%.0f,\"playing\":%d}\n", (unsigned)(pos >> 32), ms, play);
        sb_str(b, t);
        l->pos_sent = pos;
        l->pos_at = now;
    }
    const uint32_t ca = atomic_load_explicit(&l->cast, memory_order_relaxed);
    if (ca != l->cast_seen) {
        static const char *const what[] = { "", "find", "start", "stop", "code", "lyrics", "art", "" };
        l->cast_seen = ca;
        snprintf(t, sizeof(t), "{\"ev\":\"cast\",\"do\":\"%s\",\"n\":%u}\n", what[ca >> 14 & 7u], (unsigned)(ca & 16383u));
        sb_str(b, t);
    }
    const uint64_t lv = atomic_load_explicit(&l->live, memory_order_relaxed), lv2 = atomic_load_explicit(&l->live2, memory_order_relaxed);
    const uint64_t lv3 = atomic_load_explicit(&l->live3, memory_order_relaxed);
    /* since when alone is no news */
    if (lv && (lv != l->live_sent || lv3 != l->live3_sent || (lv2 >> 32) != (l->live2_sent >> 32)) && now - l->live_at >= LIVE_MS && lk_live_on(l)) {
        snprintf(t, sizeof(t), "{\"ev\":\"live\",\"on\":%d,\"cents\":%d,\"keyed\":%d,\"score\":%d,\"tune\":%d,\"words\":%d,\"notes\":%d,"
                 "\"a\":%d,\"b\":%d,\"sung\":%.2f,\"hit\":%d,\"since\":%u,"
                 "\"line\":%d,\"q\":%d,\"run\":%d,\"stars\":%d}\n",
                 (int)(lv >> 1 & 1u), (int)(lv >> 8 & 255u) - 128, (int)(lv >> 2 & 1u), (int)(lv >> 16 & 255u) - 128,
                 (int)(lv >> 24 & 255u) - 128, (int)(lv >> 32 & 255u) - 128,
                 (int)(lv >> 40 & 255u) - 128, (int)(lv >> 48 & 255u) - 128, (int)(lv >> 56 & 255u) - 128, (double)(lv2 >> 32 & 2047u) / 16.0, (int)(lv2 >> 43 & 1u), (unsigned)(lv2 & 0xffffffffu),
                 (int)(lv3 & 0xffffu), lv3 ? (int)(lv3 >> 16 & 255u) - 128 : 0, lv3 ? (int)(lv3 >> 24 & 255u) - 128 : 0, lv3 ? (int)(lv3 >> 32 & 255u) - 128 : 0);
        sb_str(b, t);
        l->live_sent = lv;
        l->live2_sent = lv2;
        l->live3_sent = lv3;
        l->live_at = now;
    }
    *n = b->n;
    return b->p;
}

void lk_sent(lk_link *l, size_t n)
{
    if (n >= l->out.n) { l->out.n = 0; return; }
    memmove(l->out.p, l->out.p + n, l->out.n - n);
    l->out.n -= n;
}

/* ---------------------------------------------------------------- the socket */
static double now_ms(void)
{
#ifdef _WIN32
    return (double)GetTickCount64();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
#endif
}

static void nap(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts = { 0, (long)ms * 1000000L };
    nanosleep(&ts, NULL);
#endif
}

static void sock_close(sock_t s)
{
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

static int would_block(void)
{
#ifdef _WIN32
    return WSAGetLastError() == WSAEWOULDBLOCK;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}

static sock_t sock_open(const char *path)
{
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
#ifdef _WIN32
    sock_t s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s == NO_SOCK) return s;
    if (connect(s, (struct sockaddr *)&a, (int)sizeof(a)) != 0) { sock_close(s); return NO_SOCK; }
    u_long on = 1;
    ioctlsocket(s, (long)FIONBIO, &on);
#else
    /* close-on-exec: the host starts other programs. Non-blocking first: a listener with a full backlog can't hold us. */
    sock_t s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s == NO_SOCK) return s;
    fcntl(s, F_SETFD, FD_CLOEXEC);
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    if (connect(s, (struct sockaddr *)&a, (socklen_t)sizeof(a)) != 0) { sock_close(s); return NO_SOCK; }
#endif
    return s;
}

static void *link_main(void *arg)
{
    lk_link *l = arg;
    sock_t s = NO_SOCK;
    char in[LK_LINE];
    size_t in_n = 0;
    int skip = 0, gone = 0;        /* gone: the join address has to come off the Move's screen */
#ifdef __linux__
    /* Off the realtime class and off core 3 (the SPI audio core), first thing. */
    struct sched_param sp = { .sched_priority = 0 };
    sched_setscheduler(0, SCHED_OTHER, &sp);
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set); CPU_SET(1, &set); CPU_SET(2, &set);
    sched_setaffinity(0, sizeof(set), &set);
#endif
#ifdef _WIN32
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
#endif
    while (!atomic_load_explicit(&l->quit, memory_order_acquire)) {
        if (gone) {
            const lk_cmd c = { .op = LK_JOIN };
            if (push_cmd(l, &c)) gone = 0;
        }
        if (s == NO_SOCK) {
            s = sock_open(l->path);
            if (s == NO_SOCK) {
                for (int w = 0; w < RETRY_MS && !atomic_load_explicit(&l->quit, memory_order_acquire); w += 50) nap(50);
                continue;
            }
            in_n = 0;
            skip = 0;
            lk_connected(l);
        }
        int dead = 0;
        size_t n;
        const char *p = lk_collect(l, now_ms(), &n);
        if (l->out.bad || n > LK_OUT_MAX) dead = 1;
        while (!dead && n) {
#ifdef _WIN32
            const long w = send(s, p, (int)(n > 65536 ? 65536 : n), 0);
#else
            const long w = (long)send(s, p, n > 65536 ? 65536 : n, MSG_NOSIGNAL);    /* never SIGPIPE: it would end Move */
#endif
            if (w <= 0) { dead = !would_block(); break; }
            lk_sent(l, (size_t)w);
            n = l->out.n;
        }
#ifdef _WIN32
        WSAPOLLFD pf = { .fd = s, .events = (SHORT)(POLLRDNORM | (n ? POLLWRNORM : 0)) };
        if (!dead) WSAPoll(&pf, 1, POLL_MS);
#else
        struct pollfd pf = { .fd = s, .events = (short)(POLLIN | (n ? POLLOUT : 0)) };
        if (!dead) poll(&pf, 1, POLL_MS);
#endif
        for (int reads = 0; !dead && reads < 16; reads++) {
            char chunk[2048];
            const long r = (long)recv(s, chunk, sizeof(chunk), 0);
            if (r == 0) { dead = 1; break; }
            if (r < 0) { dead = !would_block(); break; }
            for (long i = 0; i < r; i++) {
                if (chunk[i] == '\n') {
                    in[in_n] = '\0';
                    if (!skip && in_n) lk_feed(l, in);
                    in_n = 0;
                    skip = 0;
                } else if (in_n + 1 < sizeof(in)) in[in_n++] = chunk[i];
                else skip = 1;
            }
        }
        if (dead) { sock_close(s); s = NO_SOCK; gone = 1; nap(100); }
    }
    if (s != NO_SOCK) sock_close(s);
#ifdef _WIN32
    WSACleanup();
#endif
    return NULL;
}

/* ---------------------------------------------------------------- life */
lk_link *lk_new(const char *path, const char *hello)
{
    lk_link *l = calloc(1, sizeof(*l));
    if (!l) return NULL;
    const char *env = getenv("TINYKARAOKE_SOCK");
    snprintf(l->path, sizeof(l->path), "%s", env && env[0] ? env : path);
    const size_t hn = strlen(hello) + 1;
    l->hello = malloc(hn);
    if (!l->hello || pthread_mutex_init(&l->mx, NULL) != 0) { free(l->hello); free(l); return NULL; }
    memcpy(l->hello, hello, hn);
    /* one per time the module is opened: the sidecar tells a new session from its own restart by it */
    snprintf(l->session, sizeof(l->session), "%08lx%08lx", (unsigned long)time(NULL) & 0xFFFFFFFFul,
             (unsigned long)((uint64_t)(now_ms() * 1000.0) ^ (uint64_t)(uintptr_t)l) & 0xFFFFFFFFul);
    lk_connected(l);
    return l;
}

int lk_start(lk_link *l)
{
    if (!l || pthread_create(&l->th, NULL, link_main, l) != 0) return -1;
    l->th_on = 1;
    return 0;
}

void lk_free(lk_link *l)
{
    if (!l) return;
    atomic_store_explicit(&l->quit, 1, memory_order_release);
    if (l->th_on) pthread_join(l->th, NULL);
    pthread_mutex_destroy(&l->mx);
    free(l->lib);
    free(l->ids);
    free(l->words);
    free(l->notes);
    free(l->viz);
    free(l->hello);
    free(l->out.p);
    free(l);
}
