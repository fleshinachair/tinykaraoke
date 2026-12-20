/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "viz.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RANGE_DB   30.0f          /* below the song's loud level, this much is still told apart */
#define FLOOR_DB  (-100.0f)
#define PEAK_PCT   0.98           /* "as loud as that band gets": a drum hit isn't the measure of the song */

/* a Butterworth biquad (two of them in a row make a Linkwitz-Riley 4th order: 24 dB an octave, so 80 Hz isn't also "middle") */
typedef struct { double b0, b1, b2, a1, a2, z1, z2; } bq;

struct viz {
    int    win;                   /* samples a reading */
    int    n_in;                  /* samples in this reading so far */
    bq     lp_b[2], hp_b[2];      /* the split at 180 Hz */
    bq     lp_t[2], hp_t[2];      /* and at 2.5 kHz */
    double e[VIZ_BANDS];          /* energy so far */
    float *db;                    /* readings, dB, VIZ_BANDS each */
    int    n, cap;
};

static void bq_set(bq *q, int rate, double fc, int high)
{
    const double w = 6.283185307179586 * fc / rate, c = cos(w), al = sin(w) / (2.0 * 0.70710678118654752);
    const double a0 = 1.0 + al;
    q->b0 = (high ? 1.0 + c : 1.0 - c) / 2.0 / a0;
    q->b1 = (high ? -(1.0 + c) : 1.0 - c) / a0;
    q->b2 = q->b0;
    q->a1 = -2.0 * c / a0;
    q->a2 = (1.0 - al) / a0;
    q->z1 = q->z2 = 0.0;
}

static double bq_run(bq *q, double x)
{
    const double y = q->b0 * x + q->z1;
    q->z1 = q->b1 * x - q->a1 * y + q->z2;
    q->z2 = q->b2 * x - q->a2 * y;
    return y;
}

viz_t *viz_new(int rate)
{
    if (rate < 8000) return NULL;
    viz_t *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->win = rate / VIZ_HZ;
    for (int i = 0; i < 2; i++) {
        bq_set(&v->lp_b[i], rate, 180.0, 0);
        bq_set(&v->hp_b[i], rate, 180.0, 1);
        bq_set(&v->lp_t[i], rate, 2500.0, 0);
        bq_set(&v->hp_t[i], rate, 2500.0, 1);
    }
    return v;
}

void viz_free(viz_t *v)
{
    if (!v) return;
    free(v->db);
    free(v);
}

static float to_db(double e, int n)
{
    const double ms = e / (n > 0 ? n : 1);
    return ms < 1e-10 ? FLOOR_DB : 10.0f * log10f((float)ms);       /* full scale = 0 dB */
}

static void reading(viz_t *v)
{
    if (v->n == v->cap) {
        const int cap = v->cap ? v->cap * 2 : 4096;
        float *p = realloc(v->db, (size_t)cap * VIZ_BANDS * sizeof(float));
        if (!p) { v->n_in = 0; memset(v->e, 0, sizeof(v->e)); return; }   /* out of memory: a hole in the picture */
        v->db = p;
        v->cap = cap;
    }
    float *o = v->db + (size_t)v->n * VIZ_BANDS;
    for (int b = 0; b < VIZ_BANDS; b++) o[b] = to_db(v->e[b], v->n_in);
    v->n++;
    v->n_in = 0;
    memset(v->e, 0, sizeof(v->e));
}

void viz_push(viz_t *v, const int16_t *st, int frames)
{
    if (!v) return;
    for (int i = 0; i < frames; i++) {
        const double m = ((double)st[2 * i] + (double)st[2 * i + 1]) * (0.5 / 32768.0);
        const double bass = bq_run(&v->lp_b[1], bq_run(&v->lp_b[0], m));
        const double rest = bq_run(&v->hp_b[1], bq_run(&v->hp_b[0], m));
        const double mid = bq_run(&v->lp_t[1], bq_run(&v->lp_t[0], rest));
        const double top = bq_run(&v->hp_t[1], bq_run(&v->hp_t[0], rest));
        v->e[0] += bass * bass;
        v->e[1] += mid * mid;
        v->e[2] += top * top;
        if (++v->n_in >= v->win) reading(v);
    }
}

static uint8_t scale(float db, float top)
{
    const float x = 1.0f - (top - db) / RANGE_DB;
    return x <= 0.0f ? 0 : x >= 1.0f ? 255 : (uint8_t)(x * 255.0f + 0.5f);
}

uint8_t *viz_finish(viz_t *v, int *n)
{
    *n = 0;
    if (!v || v->n < VIZ_HZ) { viz_free(v); return NULL; }           /* under a second: nothing to draw */
    uint8_t *out = malloc((size_t)v->n * VIZ_BANDS);
    if (!out) { viz_free(v); return NULL; }
    for (int b = 0; b < VIZ_BANDS; b++) {
        int hist[102] = {0};                                        /* 1 dB steps from -100 to 0 */
        for (int i = 0; i < v->n; i++) {
            float d = v->db[(size_t)i * VIZ_BANDS + b];
            d = d < FLOOR_DB ? FLOOR_DB : d > 0.0f ? 0.0f : d;
            hist[(int)(d - FLOOR_DB)]++;
        }
        const int want = (int)((double)v->n * PEAK_PCT);
        int seen = 0, at = 0;
        while (at < 101 && (seen += hist[at]) < want) at++;
        float top = FLOOR_DB + (float)at;
        if (top < -60.0f) top = -60.0f;                              /* a silent band stays dark: no noise blown up */
        for (int i = 0; i < v->n; i++) out[(size_t)i * VIZ_BANDS + b] = scale(v->db[(size_t)i * VIZ_BANDS + b], top);
    }
    *n = v->n;
    viz_free(v);
    return out;
}

char *viz_json(const uint8_t *d, int n)
{
    static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const size_t len = (size_t)n * VIZ_BANDS, out = ((len + 2) / 3) * 4;
    char *s = malloc(out + 64);
    if (!s) return NULL;
    int at = snprintf(s, 48, "\"hz\":%d,\"d\":\"", VIZ_HZ);
    for (size_t i = 0; i < len; i += 3) {
        const unsigned x = (unsigned)d[i] << 16 | (i + 1 < len ? (unsigned)d[i + 1] << 8 : 0) | (i + 2 < len ? d[i + 2] : 0u);
        s[at++] = tab[x >> 18 & 63];
        s[at++] = tab[x >> 12 & 63];
        s[at++] = i + 1 < len ? tab[x >> 6 & 63] : '=';
        s[at++] = i + 2 < len ? tab[x & 63] : '=';
    }
    s[at++] = '"';
    s[at] = 0;
    return s;
}
