/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "midisynth.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tsf.h"

struct ms_synth {
    tsf *f;
    int rate;
    const mk_song *song;
    int idx;                    /* next event */
    uint64_t pos, total;        /* frames rendered, frames in the song */
    uint16_t muted;             /* bit per channel */
};

#define MS_PATH_MAX 400
#define MS_PATHS 4
static char g_path[MS_PATHS][MS_PATH_MAX];
static int g_npaths;
static tsf *g_master;           /* the soundfont, while any synth is open */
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

ms_synth *ms_open(int rate)
{
    if (!g_master) {
        const char *p = ms_find();
        if (!p) return NULL;
        g_master = tsf_load_filename(p);
        if (!g_master) return NULL;
    }
    ms_synth *s = calloc(1, sizeof(*s));
    s->f = s ? tsf_copy(g_master) : NULL;
    if (!s || !s->f) {
        free(s);
        if (!g_users) { tsf_close(g_master); g_master = NULL; }
        return NULL;
    }
    g_users++;
    s->rate = rate;
    tsf_set_output(s->f, TSF_STEREO_INTERLEAVED, rate, -3.0f);        /* a little headroom for a full band */
    return s;
}

void ms_free(ms_synth *s)
{
    if (!s) return;
    tsf_close(s->f);
    free(s);
    if (--g_users <= 0) { g_users = 0; tsf_close(g_master); g_master = NULL; }
}

void ms_mute(ms_synth *s, int channel, int muted)
{
    if (channel < 0 || channel > 15) return;
    if (muted) s->muted |= (uint16_t)(1u << channel); else s->muted &= (uint16_t)~(1u << channel);
}

void ms_start(ms_synth *s, const mk_song *m)
{
    tsf_reset(s->f);
    tsf_channel_set_presetnumber(s->f, 9, 0, 1);                     /* channel 10: the drum kit */
    s->song = m;
    s->idx = 0;
    s->pos = 0;
    s->total = (uint64_t)m->dur_ms * (uint64_t)s->rate / 1000u;
}

static void apply(ms_synth *s, const mk_ev *e)
{
    tsf *f = s->f;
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

int ms_render(ms_synth *s, int16_t *out, int frames)
{
    int done = 0;
    while (done < frames && s->pos < s->total) {
        if (s->idx < s->song->n_ev) {
            const uint64_t at = (uint64_t)s->song->ev[s->idx].t_ms * (uint64_t)s->rate / 1000u;
            if (at <= s->pos) { apply(s, &s->song->ev[s->idx++]); continue; }
            uint64_t n = at - s->pos;
            if (n > (uint64_t)(frames - done)) n = (uint64_t)(frames - done);
            tsf_render_short(s->f, out + 2 * done, (int)n, 0);
            done += (int)n;
            s->pos += n;
        } else {
            uint64_t n = s->total - s->pos;                            /* the tail */
            if (n > (uint64_t)(frames - done)) n = (uint64_t)(frames - done);
            tsf_render_short(s->f, out + 2 * done, (int)n, 0);
            done += (int)n;
            s->pos += n;
        }
    }
    return done;
}
