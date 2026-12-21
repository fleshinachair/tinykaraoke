/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "vocut.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

void vc_init(vocut_t *v, float sr)
{
    memset(v, 0, sizeof(*v));
    v->sr = sr > 0.0f ? sr : 44100.0f;
    for (int i = 0; i < VC_N; i++) v->win[i] = (float)(0.5 - 0.5 * cos(2.0 * M_PI * i / VC_N));   /* periodic Hann */
    for (int i = 0; i < VC_N / 2; i++) {
        v->tw_c[i] = (float)cos(2.0 * M_PI * i / VC_N);
        v->tw_s[i] = (float)-sin(2.0 * M_PI * i / VC_N);
    }
    int bits = 0;
    while ((1 << bits) < VC_N) bits++;
    for (int i = 0; i < VC_N; i++) {
        int r = 0;
        for (int b = 0; b < bits; b++) if (i & (1 << b)) r |= 1 << (bits - 1 - b);
        v->rev[i] = (uint16_t)r;
    }
    for (int k = 0; k <= VC_N / 2; k++) {
        const float f = (float)k * v->sr / VC_N;
        float w;
        if (f <= VC_HI_HZ) w = fminf(1.0f, fmaxf(0.0f, (f - 70.0f) / (VC_LO_HZ - 70.0f)));
        else w = fmaxf(1.0f / 3.0f, 1.0f - (2.0f / 3.0f) * (f - VC_HI_HZ) / VC_HI_HZ);
        v->band[k] = w;
    }
    vc_new_song(v);
}

void vc_new_song(vocut_t *v)
{
    v->mono = 1;
    v->side = 0.0f;
    v->heard = 0;
    memset(v->like, 0, sizeof(v->like));
}

void vc_set(vocut_t *v, float amount)
{
    v->amount = amount < 0.0f ? 0.0f : amount > 1.0f ? 1.0f : amount;
}

/* forward, in place, on re / im */
static void fft(vocut_t *v)
{
    float *re = v->re, *im = v->im;
    for (int i = 0; i < VC_N; i++) {
        const int j = v->rev[i];
        if (j > i) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= VC_N; len <<= 1) {
        const int half = len >> 1, step = VC_N / len;
        for (int i = 0; i < VC_N; i += len)
            for (int j = 0; j < half; j++) {
                const float c = v->tw_c[j * step], s = v->tw_s[j * step];
                float *ar = re + i + j, *ai = im + i + j, *br = re + i + j + half, *bi = im + i + j + half;
                const float xr = *br * c - *bi * s, xi = *br * s + *bi * c;
                *br = *ar - xr; *bi = *ai - xi;
                *ar += xr; *ai += xi;
            }
    }
}

/* One frame: the cut (or, at 0, the frame as it is), added into the overlap; then the next hop is ready. */
static void hop(vocut_t *v)
{
    const float goal = v->mono ? 0.0f : v->amount, d = (float)VC_HOP / (VC_RAMP_S * v->sr);
    v->amt = v->amt < goal ? fminf(goal, v->amt + d) : fmaxf(goal, v->amt - d);
    for (int i = 0; i < VC_N; i++) { v->re[i] = v->inl[i] * v->win[i]; v->im[i] = v->inr[i] * v->win[i]; }
    if (v->amount > 0.0f || v->amt > 0.0f) {
        fft(v);
        float side = 0.0f, mid = 0.0f;
        const float depth = v->amt * VC_DEPTH;
        for (int k = 0; k <= VC_N / 2; k++) {
            const int m = (VC_N - k) & (VC_N - 1);
            const float zr = v->re[k], zi = v->im[k], nr = v->re[m], ni = v->im[m];
            const float lr = 0.5f * (zr + nr), li = 0.5f * (zi - ni);      /* L = (Z[k] + conj Z[N-k]) / 2 */
            const float rr = 0.5f * (zi + ni), ri = -0.5f * (zr - nr);     /* R = (Z[k] - conj Z[N-k]) / 2i */
            const float pl = lr * lr + li * li, pr = rr * rr + ri * ri, x = lr * rr + li * ri;
            const float c = 2.0f * x / (pl + pr + 1e-12f);
            v->like[k] += 0.5f * (c - v->like[k]);
            if (v->band[k] >= 0.5f) {
                side += pl + pr - 2.0f * x;                                 /* |L - R|^2 */
                mid += pl + pr + 2.0f * x;                                  /* |L + R|^2 */
            }
            if (depth <= 0.0f) continue;
            float t = (v->like[k] - VC_SAME) * (1.0f / (VC_FULL - VC_SAME));
            if (t <= 0.0f) continue;
            if (t > 1.0f) t = 1.0f;
            const float g = 1.0f - depth * v->band[k] * t * t * (3.0f - 2.0f * t);
            v->re[k] *= g; v->im[k] *= g;
            if (m != k) { v->re[m] *= g; v->im[m] *= g; }
        }
        if (mid > 1e-3f) {                       /* not silence: is it a stereo song? */
            const float r = side / mid;
            v->side += (r > v->side ? 0.3f : 0.004f) * (r - v->side);
            if (v->mono && v->side > VC_STEREO) v->mono = 0;
            else if (!v->mono && v->side < VC_MONO) v->mono = 1;
            if (v->heard < 1 << 30) v->heard++;
        }
        for (int i = 0; i < VC_N; i++) v->im[i] = -v->im[i];              /* back: conj(fft(conj X)) / N */
        fft(v);
        for (int i = 0; i < VC_N; i++) { v->re[i] *= 1.0f / VC_N; v->im[i] *= -1.0f / VC_N; }
    }
    const float sc = 2.0f / 3.0f;                /* Hann x Hann at a quarter hop adds up to 1.5 */
    for (int i = 0; i < VC_N; i++) {
        v->accl[i] += v->re[i] * v->win[i] * sc;
        v->accr[i] += v->im[i] * v->win[i] * sc;
    }
    memcpy(v->outl, v->accl, sizeof(v->outl));
    memcpy(v->outr, v->accr, sizeof(v->outr));
    memmove(v->accl, v->accl + VC_HOP, (VC_N - VC_HOP) * sizeof(float));
    memmove(v->accr, v->accr + VC_HOP, (VC_N - VC_HOP) * sizeof(float));
    memset(v->accl + VC_N - VC_HOP, 0, VC_HOP * sizeof(float));
    memset(v->accr + VC_N - VC_HOP, 0, VC_HOP * sizeof(float));
    memmove(v->inl, v->inl + VC_HOP, (VC_N - VC_HOP) * sizeof(float));
    memmove(v->inr, v->inr + VC_HOP, (VC_N - VC_HOP) * sizeof(float));
}

void vc_process(vocut_t *v, float *l, float *r, int n)
{
    const int want = v->amount > 0.0f || v->amt > 0.0f;
    for (int i = 0; i < n; i++) {
        const float cl = v->outl[v->fill], cr = v->outr[v->fill];
        v->inl[VC_N - VC_HOP + v->fill] = l[i];
        v->inr[VC_N - VC_HOP + v->fill] = r[i];
        if (++v->fill == VC_HOP) { v->fill = 0; hop(v); }
        if (want ? v->xf < VC_XF : v->xf > 0) v->xf += want ? 1 : -1;
        if (v->xf > 0) {
            const float g = (float)v->xf / VC_XF;
            l[i] += g * (cl - l[i]);
            r[i] += g * (cr - r[i]);
        }
    }
    v->on = v->xf > 0;
}

int vc_mono_heard(const vocut_t *v)
{
    return v->mono && v->heard > VC_HEARD;
}
