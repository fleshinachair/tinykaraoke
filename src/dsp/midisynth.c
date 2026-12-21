/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "midisynth.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "limiter.h"
#include "tsf.h"

struct ms_synth {
    tsf *f;
    int rate;
    const mk_song *song;
    int idx;                    /* next event */
    uint64_t pos, total;        /* frames rendered, frames in the song */
    uint16_t muted;             /* bit per channel */
    limiter_t lim;
    tsf *mf;                    /* the melody channel's own synth (ms_split), or NULL */
    uint16_t mel_mask;          /* the channels it plays */
    float md[2][LIM_LOOK];      /* the melody, delayed as the limiter delays the mix */
    int mw;
};

/* A full band peaks up to 7 dB over full scale at -3 dB (measured), which used to be cut off flat: a little less
 * level, and a limiter for the peaks. */
#define MS_GAIN_DB -5.0f
#define MS_CEIL_DB -0.5f
#define MS_BLOCK 256

#define MS_PATH_MAX 400
#define MS_PATHS 4
static char g_path[MS_PATHS][MS_PATH_MAX];
static int g_npaths;
static tsf *g_master;           /* the soundfont, kept from song to song: what is unpacked stays unpacked */
static char g_from[MS_PATH_MAX];
static long long g_size, g_time; /* of the file it came from: an import can replace it */
static int g_users;

void ms_set_paths(const char *const *paths, int n)
{
    g_npaths = 0;
    for (int i = 0; i < n && g_npaths < MS_PATHS; i++)
        if (paths[i] && paths[i][0]) snprintf(g_path[g_npaths++], MS_PATH_MAX, "%s", paths[i]);
}

const char *ms_find(void)
{
    for (int i = 0; i < g_npaths; i++) {
        FILE *f = fopen(g_path[i], "rb");
        if (f) { fclose(f); return g_path[i]; }
    }
    return NULL;
}

/* the soundfont loaded from path, unless it is already: 1 if g_master is that one */
static int load(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (g_master && !strcmp(path, g_from) && g_size == (long long)st.st_size && g_time == (long long)st.st_mtime) return 1;
    tsf *f = tsf_load_filename(path);
    if (!f) return 0;
    tsf *copy = tsf_copy(f);                                         /* makes it counted: an open synth keeps the old one */
    if (!copy) { tsf_close(f); return 0; }
    tsf_close(copy);
    tsf_close(g_master);
    g_master = f;
    snprintf(g_from, sizeof(g_from), "%s", path);
    g_size = (long long)st.st_size;
    g_time = (long long)st.st_mtime;
    return 1;
}

ms_synth *ms_open(int rate)
{
    int ok = 0;
    for (int i = 0; i < g_npaths && !ok; i++) ok = load(g_path[i]);  /* one that can't be read gives way to the next */
    if (!ok) return NULL;
    ms_synth *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->f = tsf_copy(g_master);
    if (!s->f) { free(s); return NULL; }
    g_users++;
    s->rate = rate;
    tsf_set_output(s->f, TSF_STEREO_INTERLEAVED, rate, MS_GAIN_DB);
    return s;
}

void ms_free(ms_synth *s)
{
    if (!s) return;
    tsf_close(s->f);
    tsf_close(s->mf);
    free(s);
    g_users--;
}

void ms_unload(void)
{
    if (g_users > 0) return;
    tsf_close(g_master);
    g_master = NULL;
}

int ms_unpacked(void) { return g_master ? tsf_unpacked_count(g_master) : 0; }

void ms_mute(ms_synth *s, int channel, int muted)
{
    if (channel < 0 || channel > 15) return;
    if (muted) s->muted |= (uint16_t)(1u << channel); else s->muted &= (uint16_t)~(1u << channel);
}

int ms_split(ms_synth *s, uint16_t channels)
{
    channels &= (uint16_t)~(1u << 9);
    if (!channels || s->mf) return 0;
    s->mf = tsf_copy(s->f);                                          /* shares the samples */
    if (!s->mf) return 0;
    tsf_set_output(s->mf, TSF_STEREO_INTERLEAVED, s->rate, MS_GAIN_DB);
    s->mel_mask = channels;
    return 1;
}

void ms_start(ms_synth *s, const mk_song *m)
{
    tsf_reset(s->f);
    tsf_channel_set_presetnumber(s->f, 9, 0, 1);                     /* channel 10: the drum kit */
    if (s->mf) tsf_reset(s->mf);
    memset(s->md, 0, sizeof(s->md));
    s->mw = 0;
    lim_init(&s->lim, (float)s->rate, MS_CEIL_DB);
    s->song = m;
    s->idx = 0;
    s->pos = 0;
    s->total = (uint64_t)m->dur_ms * (uint64_t)s->rate / 1000u;
}

static void apply(ms_synth *s, const mk_ev *e)
{
    tsf *f = s->mf && ((s->mel_mask >> e->ch) & 1u) ? s->mf : s->f;               /* the melody to its own synth */
    switch (e->kind) {
    case MK_NOTE_ON:
        if (!(s->muted & (1u << e->ch))) tsf_channel_note_on(f, e->ch, e->a, (float)e->b / 127.0f);
        break;
    case MK_NOTE_OFF:  tsf_channel_note_off(f, e->ch, e->a); break;
    case MK_PROGRAM:   tsf_channel_set_presetnumber(f, e->ch, e->a, e->ch == 9); break;
    case MK_CONTROL:
        if (e->a == 0 || e->a == 32) break;                           /* bank selects: plain General MIDI */
        tsf_channel_midi_control(f, e->ch, e->a, e->b);
        break;
    case MK_BEND:      tsf_channel_set_pitchwheel(f, e->ch, e->a | (e->b << 7)); break;
    default: break;
    }
}

static int16_t s16(float v) { return (int16_t)lrintf(v * 32767.0f); }

/* n frames with no event in them, through the limiter (1.4 ms late). With a melody synth: the two added up
 * go through the limiter, and the melody alone, as late and at the same gain, into mel (if not NULL). */
static void play(ms_synth *s, int16_t *out, int16_t *mel, int n)
{
    float x[2 * MS_BLOCK], y[2 * MS_BLOCK], l[MS_BLOCK], r[MS_BLOCK];
    while (n > 0) {
        const int m = n < MS_BLOCK ? n : MS_BLOCK;
        tsf_render_float(s->f, x, m, 0);
        if (s->mf) {
            tsf_render_float(s->mf, y, m, 0);
            for (int i = 0; i < m; i++) {
                l[i] = x[2 * i] + y[2 * i];
                r[i] = x[2 * i + 1] + y[2 * i + 1];
                lim_process(&s->lim, l + i, r + i, 1);               /* a sample at a time, for its gain */
                s->md[0][s->mw] = y[2 * i];
                s->md[1][s->mw] = y[2 * i + 1];
                s->mw = (s->mw + 1) & (LIM_LOOK - 1);                 /* the limiter reads one on from where it wrote */
                if (mel) { mel[2 * i] = s16(s->md[0][s->mw] * s->lim.g); mel[2 * i + 1] = s16(s->md[1][s->mw] * s->lim.g); }
            }
            if (mel) mel += 2 * m;
        } else {
            for (int i = 0; i < m; i++) { l[i] = x[2 * i]; r[i] = x[2 * i + 1]; }
            lim_process(&s->lim, l, r, m);
        }
        for (int i = 0; i < m; i++) { out[2 * i] = s16(l[i]); out[2 * i + 1] = s16(r[i]); }
        out += 2 * m;
        n -= m;
    }
}

int ms_render(ms_synth *s, int16_t *out, int frames) { return ms_render_mel(s, out, NULL, frames); }

int ms_render_mel(ms_synth *s, int16_t *out, int16_t *mel, int frames)
{
    int done = 0;
    while (done < frames && s->pos < s->total) {
        uint64_t n = s->total - s->pos;                                /* after the last event: the tail */
        if (s->idx < s->song->n_ev) {
            const uint64_t at = (uint64_t)s->song->ev[s->idx].t_ms * (uint64_t)s->rate / 1000u;
            if (at <= s->pos) { apply(s, &s->song->ev[s->idx++]); continue; }
            if (at - s->pos < n) n = at - s->pos;
        }
        if (n > (uint64_t)(frames - done)) n = (uint64_t)(frames - done);
        play(s, out + 2 * done, mel ? mel + 2 * done : NULL, (int)n);
        done += (int)n;
        s->pos += n;
    }
    return done;
}
