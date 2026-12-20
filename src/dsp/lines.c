/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "lines.h"

#include <math.h>

#define LATE_MS   100u              /* heard and measured behind the playhead: a line's notes are in by now */
#define TAIL_MS   400u              /* a line before a pause: its last note may outlast its last word */
#define JOIN_MS   300u              /* joined later than this: not judged */
#define JUMP_MS   500u

#define SCRAP_MS  2000u             /* kl_merge: a piece shorter than this takes the next one in ... */
#define PAUSE_MS  1500u             /* ... unless this long a pause comes first ... */
#define PIECE_MS  9000u             /* ... or it would get longer than this */

int kl_merge(const uint32_t *a, const uint32_t *b, int n, uint32_t (*out)[2])
{
    int m = 0;
    for (int i = 0; i < n; i++) {
        uint32_t *p = m ? out[m - 1] : 0;
        if (p && (p[1] - p[0] < SCRAP_MS || b[i] - a[i] < SCRAP_MS / 2) && a[i] < p[1] + PAUSE_MS && b[i] - p[0] <= PIECE_MS) p[1] = b[i];
        else { out[m][0] = a[i]; out[m++][1] = b[i]; }
    }
    return m;
}

float kl_length(const uint32_t (*ln)[2], int n)
{
    float s = 0.0f;
    for (int i = 0; i < n; i++) s += (float)(ln[i][1] - ln[i][0]);
    return s;
}

static uint32_t opens(const uint32_t (*ln)[2], int i) { return ln[i][0] + LATE_MS; }
static uint32_t closes(const uint32_t (*ln)[2], int n, int i)
{
    const uint32_t e = ln[i][1] + TAIL_MS;
    return i + 1 < n && opens(ln, i + 1) < e ? opens(ln, i + 1) : e;
}

static int judge(const kl_sum *a, const kl_sum *b, int notes, float luck)
{
    if (notes) {
        const float all = b->all - a->all;
        return all <= 0.01f ? -1 : (int)lrintf(100.0f * fminf(1.0f, (b->got - a->got) / all));
    }
    const float words = b->words - a->words, voiced = b->voiced - a->voiced;
    if (words < 0.3f) return -1;                             /* nothing was coloured in */
    if (voiced < 0.5f || voiced < 0.25f * words) return 0;
    const float in = ((b->tune - a->tune) / voiced - luck) / (0.95f - luck), sung = (b->sung - a->sung) / (0.7f * words);
    return (int)lrintf(100.0f * fmaxf(0.0f, fminf(1.0f, in)) * fminf(1.0f, sung));
}

int kl_feed(kl_walk *w, const uint32_t (*ln)[2], int n, uint32_t t, int side, const kl_sum sum[2], int notes, float luck, kl_acc acc[2])
{
    int q = -1;
    if (!w->on || t < w->last || t > w->last + JUMP_MS) {    /* the start, or a jump */
        w->on = 1;
        w->open = 0;
        w->done_ms = 0.0f;
        for (w->i = 0; w->i < n && closes(ln, n, w->i) <= t; w->i++) w->done_ms += (float)(ln[w->i][1] - ln[w->i][0]);
        w->skip = w->i < n && t > opens(ln, w->i) + JOIN_MS;
    }
    w->last = t;
    if (w->i < n && w->open && t >= closes(ln, n, w->i)) {
        if (!w->skip) q = judge(&w->at, &sum[w->side], notes, luck);
        w->judged = w->side;
        if (q >= 0) {
            kl_acc *a = &acc[w->side];
            a->lines++;
            a->run = q >= KL_GOOD ? a->run + 1 : 0;
            if (a->run) a->earned += fminf(1.0f, (float)a->run / (float)KL_RUN);
        }
        w->done_ms += (float)(ln[w->i][1] - ln[w->i][0]);
        w->i++;
        w->open = w->skip = 0;
    }
    if (w->i < n && !w->open && t >= opens(ln, w->i)) {      /* in the same block as the last one's end: nothing falls between */
        w->open = 1;
        w->side = side;
        w->at = sum[side];
    }
    return q;
}

float kl_progress(const kl_walk *w, const uint32_t (*ln)[2], int n, float length)
{
    if (length <= 0.0f) return 0.0f;
    float s = w->done_ms;
    if (w->i < n && w->last > ln[w->i][0]) s += (float)((w->last < ln[w->i][1] ? w->last : ln[w->i][1]) - ln[w->i][0]);
    return fminf(1.0f, s / length);
}

int kl_bonus(const kl_acc *a, int score)
{
    return score <= 0 || score >= 100 || !a->lines ? 0 : (int)lrintf((float)(100 - score) * KL_BONUS * a->earned / (float)a->lines);
}

int kl_stars10(float score)
{
    static const float at[KL_STARS + 1] = { 0.0f, 20.0f, 40.0f, 60.0f, 75.0f, 90.0f };
    for (int i = 1; i <= KL_STARS; i++)
        if (score < at[i]) return 10 * (i - 1) + (int)(9.99f * fmaxf(0.0f, score - at[i - 1]) / (at[i] - at[i - 1]));
    return 10 * KL_STARS;
}
