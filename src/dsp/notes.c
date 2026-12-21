/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "notes.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const kn_level_names[KN_LEVELS] = { "Easy", "Medium", "Hard" };
const float kn_level_st[KN_LEVELS] = { 2.5f, 1.5f, 0.5f };

/* in time order, each cut short where the next begins; two that start together are a chord: the top one */
static int tidy(kar_note *a, int n)
{
    int o = 0;
    for (int i = 0; i < n; i++) {
        if (a[i].t1 <= a[i].t0) continue;
        if (o && a[i].t0 < a[o - 1].t0 + 25u) {
            if (a[i].pitch > a[o - 1].pitch) a[o - 1] = a[i];
            continue;
        }
        if (o && a[o - 1].t1 > a[i].t0) a[o - 1].t1 = a[i].t0;
        a[o++] = a[i];
    }
    return o;
}

kar_note *kn_from_ustar(const ustar_song *u, int *n)
{
    *n = 0;
    kar_note *a = malloc((size_t)(u->n_notes > 0 ? u->n_notes : 1) * sizeof(*a));
    if (!a) return NULL;
    for (int i = 0; i < u->n_notes; i++)
        a[i] = (kar_note){ u->notes[i].t0, u->notes[i].t1, u->notes[i].pitch, u->notes[i].kind };
    *n = tidy(a, u->n_notes);
    return a;
}

static int by_time(const void *x, const void *y)
{
    const kar_note *a = x, *b = y;
    return a->t0 < b->t0 ? -1 : a->t0 > b->t0 ? 1 : b->pitch - a->pitch;
}

#define SYL_MS     60u          /* a note starts with a syllable: this close */
#define LINE_MS    300u         /* around a lyric line, still the singer's */
#define TUNE_SYLS  0.7f         /* of the syllables, at least, have to have their note */
#define TUNE_MIN   0.5f
#define DBL_MS         40       /* a channel plays the tune again: its notes start this close to the tune's... */
#define DBL_OWN        75       /* ...at least this many percent of them do, */
#define DBL_COVER      25       /* and they cover this many percent of the tune, */
#define DBL_MIN_NOTES  20       /* in at least this many notes */

/* the first index whose t0 is at or after t */
static int from(const kar_note *a, int n, uint32_t t)
{
    int lo = 0, hi = n;
    while (lo < hi) { const int m = (lo + hi) / 2; if (a[m].t0 < t) lo = m + 1; else hi = m; }
    return lo;
}

typedef struct { uint32_t t; int p; } onset;
static int by_onset(const void *a, const void *b)
{
    const onset *x = a, *y = b;
    return x->t < y->t ? -1 : x->t > y->t;
}
static int onsets(const mk_song *m, int ch, onset *out)
{
    int n = 0;
    for (int i = 0; i < m->n_ev; i++) {
        const mk_ev *e = &m->ev[i];
        if (e->ch == ch && e->kind == MK_NOTE_ON && e->b) out[n++] = (onset){ e->t_ms, e->a & 127 };
    }
    qsort(out, (size_t)n, sizeof(*out), by_onset);
    return n;
}
/* how many of a's onsets have one in b within DBL_MS, the same note in any octave */
static int onsets_in(const onset *a, int na, const onset *b, int nb)
{
    int hit = 0, j0 = 0;
    for (int i = 0; i < na; i++) {
        while (j0 < nb && b[j0].t + DBL_MS < a[i].t) j0++;
        for (int j = j0; j < nb && b[j].t <= a[i].t + DBL_MS; j++)
            if ((a[i].p - b[j].p) % 12 == 0) { hit++; break; }
    }
    return hit;
}

/* the channels that play the tune again, note for note (a brass section on top of the trumpet): almost all their notes are the
 * tune's and they cover a good part of it. Accompaniment, harmonies and chords don't qualify. */
static uint16_t doubles(const mk_song *m, int lead, int cap)
{
    uint16_t mask = 0;
    onset *a = malloc((size_t)cap * sizeof(*a)), *b = malloc((size_t)cap * sizeof(*b));
    if (a && b) {
        const int na = onsets(m, lead, a);
        for (int c = 0; na > 0 && c < 16; c++) {
            if (c == lead || c == 9) continue;
            const int nb = onsets(m, c, b);
            if (nb < DBL_MIN_NOTES) continue;
            if (onsets_in(b, nb, a, na) * 100 >= DBL_OWN * nb && onsets_in(a, na, b, nb) * 100 >= DBL_COVER * na) mask |= (uint16_t)(1u << c);
        }
    }
    free(a);
    free(b);
    return mask;
}

kar_note *kn_from_midi(const mk_song *m, int *n_out, uint16_t *mel_mask)
{
    *n_out = 0;
    if (mel_mask) *mel_mask = 0;
    const ustar_song *u = m->lyrics;
    if (!u || u->n_notes < 4) return NULL;
    int cap = 1;
    for (int i = 0; i < m->n_ev; i++) cap += m->ev[i].kind == MK_NOTE_ON;
    kar_note *a = malloc((size_t)cap * sizeof(*a)), *best = NULL;
    float best_fit = TUNE_MIN;
    int lead = -1;
    for (int ch = 0; a && ch < 16; ch++) {
        if (ch == 9) continue;                                  /* drums */
        int n = 0, open[128], chords = 0;
        for (int i = 0; i < 128; i++) open[i] = -1;
        for (int i = 0; i < m->n_ev; i++) {
            const mk_ev *e = &m->ev[i];
            if (e->ch != ch || (e->kind != MK_NOTE_ON && e->kind != MK_NOTE_OFF)) continue;
            const int p = e->a & 127;
            if (open[p] >= 0) { a[open[p]].t1 = e->t_ms; open[p] = -1; }
            if (e->kind == MK_NOTE_ON && e->b) { open[p] = n; a[n++] = (kar_note){ e->t_ms, e->t_ms, (int16_t)(p - 60), USN_NORMAL }; }
        }
        for (int i = 0; i < 128; i++) if (open[i] >= 0) a[open[i]].t1 = m->dur_ms;
        if (n < 4) continue;
        qsort(a, (size_t)n, sizeof(*a), by_time);
        for (int i = 1; i < n; i++) chords += a[i].t0 < a[i - 1].t0 + 25u;
        /* how many syllables start with a note here, and how many of the notes under the lyrics start one */
        int syl = 0, with = 0, under = 0;
        for (int i = 0; i < u->n_notes; i++) {
            const uint32_t t = u->notes[i].t0;
            const int j = from(a, n, t > SYL_MS ? t - SYL_MS : 0u);
            syl += j < n && a[j].t0 <= t + SYL_MS;
        }
        int keep = 0;
        for (int l = 0, i = 0; l < u->n_lines; l++) {
            const int s0 = (int)u->line_first[l], s1 = (int)u->line_first[l + 1];
            if (s1 <= s0) continue;
            const uint32_t b = u->notes[s0].t0, e = u->notes[s1 - 1].t1 + LINE_MS;
            while (i < n && a[i].t0 + LINE_MS < b) i++;
            for (int s = s0; i < n && a[i].t0 < e; i++) {
                while (s < s1 && u->notes[s].t0 + SYL_MS < a[i].t0) s++;
                under++;
                with += s < s1 && a[i].t0 + SYL_MS >= u->notes[s].t0;
                a[keep++] = a[i];                               /* what it plays between the lines isn't sung */
            }
        }
        if (!under) continue;
        const float recall = (float)syl / (float)u->n_notes, fit = recall * (0.5f + 0.5f * (float)with / (float)under) * (1.0f - (float)chords / (float)n);
        if (recall < TUNE_SYLS || fit <= best_fit) continue;
        kar_note *c = malloc((size_t)keep * sizeof(*c));
        if (!c) break;
        memcpy(c, a, (size_t)keep * sizeof(*c));
        free(best);
        best = c;
        best_fit = fit;
        *n_out = tidy(best, keep);
        lead = ch;
    }
    free(a);
    if (best && mel_mask) *mel_mask = (uint16_t)((1u << lead) | doubles(m, lead, cap));
    return best;
}

char *kn_json(const kar_note *a, int n)
{
    const size_t cap = 8 + (size_t)n * 40;
    char *o = malloc(cap);
    if (!o) return NULL;
    size_t p = 0;
    o[p++] = '[';
    for (int i = 0; i < n; i++)
        p += (size_t)snprintf(o + p, cap - p, "%s[%u,%u,%d,%d]", i ? "," : "", (unsigned)a[i].t0, (unsigned)a[i].t1, a[i].pitch, a[i].kind);
    snprintf(o + p, cap - p, "]");
    return o;
}

float kn_off(float sung, int pitch)
{
    const float d = sung - 60.0f - (float)pitch;
    return d - 12.0f * roundf(d / 12.0f);
}

static void done(kn_acc *a, const kar_note *t)
{
    if (!a->skip && t->kind != USN_FREE) {
        const float len = (float)(t->t1 - t->t0) * 0.001f, w = t->kind == USN_GOLDEN ? 2.0f * len : len;
        const float h = a->hit / (KN_FULL * len);
        a->all += w;
        a->got += w * (h < 1.0f ? h : 1.0f);
    }
    a->hit = 0.0f;
    a->skip = 0;
}

void kn_feed(kn_acc *a, const kar_note *notes, int n, uint32_t t, float dt, int singing, int voiced, float sung, float tol)
{
    a->hitting = 0;
    if (!a->on || t < a->last || t > a->last + 500u) {          /* the start, or a jump: what it left out isn't scored */
        int lo = 0, hi = n;
        while (lo < hi) { const int m = (lo + hi) / 2; if (notes[m].t1 <= t) lo = m + 1; else hi = m; }
        a->i = lo;
        a->hit = 0.0f;
        a->skip = lo < n && notes[lo].t0 + 30u < t;
        a->on = 1;
    }
    a->last = t;
    while (a->i < n && notes[a->i].t1 <= t) done(a, &notes[a->i++]);
    if (a->i >= n || notes[a->i].t0 > t) return;
    const kar_note *c = &notes[a->i];
    if (c->kind == USN_RAP ? singing : singing && voiced && fabsf(kn_off(sung, c->pitch)) <= tol) {
        a->hit += dt;
        a->hitting = 1;
    }
}

int kn_score(const kn_acc *a, float min_s) { return a->all < min_s || a->all <= 0.0f ? -1 : (int)lrintf(100.0f * a->got / a->all); }
