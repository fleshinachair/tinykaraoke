/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "bleed.h"

#include <math.h>
#include <string.h>

#define LO_HZ     300.0f
#define HI_HZ     4200.0f
#define PEAK_Z    8.0f             /* the peak over the rest's rms: chance gives ~4 */
#define LAG_SLACK 10               /* ~0.9 ms: the singer moves the mic a foot */
#define QUIET     1e-6f            /* music under -60 dBFS says nothing */

void bl_init(bleed_t *b, float sr)
{
    memset(b, 0, sizeof(*b));
    b->sr = sr;
    for (int c = 0; c < 2; c++) {                  /* 4th-order Butterworth */
        kar_bq_lowpass(&b->lp[c][0], HI_HZ, 0.541f, sr);
        kar_bq_lowpass(&b->lp[c][1], HI_HZ, 1.307f, sr);
    }
    int bits = 0;
    while ((1 << bits) < BL_N) bits++;
    for (int i = 0; i < BL_N; i++) {
        int v = 0;
        for (int j = 0; j < bits; j++) if (i & (1 << j)) v |= 1 << (bits - 1 - j);
        b->rev[i] = (uint16_t)v;
    }
    for (int i = 0; i < BL_N / 2; i++) {
        b->tw_c[i] = cosf(2.0f * KAR_PI * (float)i / BL_N);
        b->tw_s[i] = -sinf(2.0f * KAR_PI * (float)i / BL_N);
        b->win[i] = 0.5f - 0.5f * cosf(2.0f * KAR_PI * ((float)i + 0.5f) / (BL_N / 2));
    }
    const float bin = sr / BL_DECIM / BL_N;
    b->lo = (int)(LO_HZ / bin);
    b->hi = (int)(HI_HZ / bin);
    if (b->hi > BL_N / 2 - 1) b->hi = BL_N / 2 - 1;
}

void bl_feed(bleed_t *b, const float *mic, const float *music, int n)
{
    unsigned w = atomic_load_explicit(&b->w, memory_order_relaxed);
    const unsigned rd = atomic_load_explicit(&b->r, memory_order_acquire);
    for (int i = 0; i < n; i++) {
        const float m = kar_bq_run(&b->lp[0][1], kar_bq_run(&b->lp[0][0], mic[i]));
        const float s = kar_bq_run(&b->lp[1][1], kar_bq_run(&b->lp[1][0], music[i]));
        if (++b->phase < BL_DECIM) continue;
        b->phase = 0;
        if (w - rd >= BL_RING) continue;           /* full: the worker is busy */
        b->ring[w % BL_RING][0] = m;
        b->ring[w % BL_RING][1] = s;
        w++;
    }
    atomic_store_explicit(&b->w, w, memory_order_release);
}

void bl_restart(bleed_t *b) { atomic_fetch_add_explicit(&b->epoch, 1, memory_order_release); }

static void fft(bleed_t *b)
{
    float *re = b->re, *im = b->im;
    for (int i = 0; i < BL_N; i++) {
        const int j = b->rev[i];
        if (j > i) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= BL_N; len <<= 1) {
        const int half = len >> 1, step = BL_N / len;
        for (int i = 0; i < BL_N; i += len) {
            for (int j = 0; j < half; j++) {
                const float wr = b->tw_c[j * step], wi = b->tw_s[j * step];
                const int a = i + j, c = a + half;
                const float xr = re[c] * wr - im[c] * wi, xi = re[c] * wi + im[c] * wr;
                re[c] = re[a] - xr; im[c] = im[a] - xi;
                re[a] += xr;        im[a] += xi;
            }
        }
    }
}

/* The spectrum (xr, xi)[k] as a signal in b->re, real: the conjugate goes in, as fft() only goes forward. */
static void to_time(bleed_t *b, const float *xr, const float *xi)
{
    memset(b->re, 0, sizeof(b->re));
    memset(b->im, 0, sizeof(b->im));
    for (int k = b->lo; k < b->hi; k++) {
        b->re[k] = b->re[BL_N - k] = xr[k];
        b->im[k] = -xi[k];
        b->im[BL_N - k] = xi[k];
    }
    fft(b);
}

/* the median of x[0..n), which it reorders */
static float middle(float *x, int n)
{
    int lo = 0, hi = n - 1;
    const int mid = n / 2;
    while (lo < hi) {
        const float v = x[(lo + hi) / 2];
        int i = lo, j = hi;
        while (i <= j) {
            while (x[i] < v) i++;
            while (x[j] > v) j--;
            if (i <= j) { const float t = x[i]; x[i] = x[j]; x[j] = t; i++; j--; }
        }
        if (mid <= j) hi = j;
        else if (mid >= i) lo = i;
        else break;
    }
    return x[mid];
}

static void look(bleed_t *b)
{
    to_time(b, b->pr, b->pi);
    double sum = 0.0;
    int at = 0;
    for (int i = 0; i < BL_HOP; i++) {
        sum += (double)b->re[i] * b->re[i];
        if (fabsf(b->re[i]) > fabsf(b->re[at])) at = i;
    }
    const float z = fabsf(b->re[at]) / sqrtf((float)(sum / BL_HOP) + 1e-20f);

    /* how loud: the gain at that delay, worked out at each frequency by itself, and the middle one of them all. A voice
     * is loud at a few frequencies only, so it can't make a whisper from headphones look like a PA. */
    const float turn = 2.0f * KAR_PI * (float)at / BL_N, sign = b->re[at] < 0.0f ? -1.0f : 1.0f;
    int n = 0;
    for (int k = b->lo; k < b->hi; k++) {
        if (b->pp[k] < 1e-12f) continue;
        const float w = fmodf(turn * (float)k, 2.0f * KAR_PI);
        b->im[n++] = sign * (b->xr[k] * cosf(w) - b->xi[k] * sinf(w)) / b->pp[k];
    }
    const float gain = n ? middle(b->im, n) : 0.0f;
    const float db = gain > 1e-6f ? kar_lin_to_db(gain) : -120.0f;

    b->last_z = z;
    b->last_db = db;
    b->last_ms = (float)at * BL_DECIM * 1000.0f / b->sr;
    if (z >= PEAK_Z && db >= BL_MIN_DB) {
        const int d = at - b->lag;
        b->looks = b->looks && d <= LAG_SLACK && d >= -LAG_SLACK ? b->looks + 1 : 1;
        b->lag = at;
        if (b->looks >= BL_LOOKS) {
            b->looks = 0;
            atomic_fetch_add_explicit(&b->hits, 1, memory_order_release);
        }
    } else b->looks = 0;
}

static void clear(bleed_t *b)
{
    const size_t n = sizeof(b->pr);
    memset(b->pr, 0, n); memset(b->pi, 0, n); memset(b->xr, 0, n); memset(b->xi, 0, n); memset(b->pp, 0, n);
    b->frames = 0;
}

int bl_step(bleed_t *b)
{
    unsigned rd = atomic_load_explicit(&b->r, memory_order_relaxed);
    const unsigned w = atomic_load_explicit(&b->w, memory_order_acquire);
    const unsigned ep = atomic_load_explicit(&b->epoch, memory_order_acquire);
    if (ep != b->epoch_seen) {                     /* afresh */
        b->epoch_seen = ep;
        b->looks = 0;
        clear(b);
        atomic_store_explicit(&b->r, w, memory_order_release);
        return 0;
    }
    if (w - rd < BL_N) return 0;

    /* two real signals in one transform: the music (windowed half, then silence) and the mic */
    float pow = 0.0f;
    for (int i = 0; i < BL_N; i++) {
        const float *s = b->ring[(rd + (unsigned)i) % BL_RING];
        const float edge = i < 128 ? (float)i / 128.0f : i >= BL_N - 128 ? (float)(BL_N - 1 - i) / 128.0f : 1.0f;
        b->im[i] = s[0] * edge;
        b->re[i] = i < BL_HOP ? s[1] * b->win[i] : 0.0f;
        if (i < BL_HOP) pow += s[1] * s[1];
    }
    atomic_store_explicit(&b->r, rd + BL_HOP, memory_order_release);
    if (pow / BL_HOP < QUIET) return 1;
    fft(b);
    for (int k = b->lo; k < b->hi; k++) {
        const int c = BL_N - k;
        const float sr = 0.5f * (b->re[k] + b->re[c]), si = 0.5f * (b->im[k] - b->im[c]);       /* music */
        const float mr = 0.5f * (b->im[k] + b->im[c]), mi = 0.5f * (b->re[c] - b->re[k]);       /* mic */
        const float xr = mr * sr + mi * si, xi = mi * sr - mr * si;                             /* mic x music* */
        const float a = sqrtf(xr * xr + xi * xi);
        if (a > 1e-20f) { b->pr[k] += xr / a; b->pi[k] += xi / a; }
        b->xr[k] += xr;
        b->xi[k] += xi;
        b->pp[k] += sr * sr + si * si;
    }
    if (++b->frames >= BL_FRAMES) {
        look(b);
        clear(b);
        return 2;
    }
    return 1;
}
