/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "resample.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define RS_CHUNK 4096

static double bessel_i0(double x)
{
    double sum = 1.0, term = 1.0, q = x * x / 4.0;
    for (int k = 1; k < 40; k++) { term *= q / ((double)k * k); sum += term; if (term < 1e-12 * sum) break; }
    return sum;
}

static double sinc(double x) { return fabs(x) < 1e-9 ? 1.0 : sin(M_PI * x) / (M_PI * x); }

void rs_init(resampler_t *r, int in_rate, int out_rate)
{
    memset(r, 0, sizeof(*r));
    r->passthrough = (in_rate == out_rate);
    r->step = (double)in_rate / (double)out_rate;
    /* cutoff just under the lower Nyquist; the Kaiser window's transition (~3 kHz at 64 taps) ends near it */
    double fc = (out_rate < in_rate ? (double)out_rate / in_rate : 1.0) * 0.92;
    const double beta = 8.0, i0b = bessel_i0(beta);
    const int half = RS_TAPS / 2;
    for (int ph = 0; ph <= RS_PHASES; ph++) {
        double frac = (double)ph / RS_PHASES, sum = 0.0;
        for (int k = 0; k < RS_TAPS; k++) {
            double t = (double)(k - (half - 1)) - frac;              /* input samples from the output instant */
            double wx = (t + half) / (double)RS_TAPS;                /* 0..1 across the window */
            double u = 2.0 * wx - 1.0;                                 /* -1..1 */
            double w = (wx <= 0.0 || wx >= 1.0) ? 0.0 : bessel_i0(beta * sqrt(1.0 - u * u)) / i0b;   /* Kaiser */
            double h = fc * sinc(fc * t) * w;
            r->table[ph][k] = (float)h;
            sum += h;
        }
        for (int k = 0; k < RS_TAPS; k++) r->table[ph][k] = (float)(r->table[ph][k] / sum);   /* unity DC gain */
    }
    /* prime with half a filter of silence so output frame 0 is centred on input frame 0 */
    r->nhist = half;
    r->pos = half;
}

int rs_max_out(const resampler_t *r, int n_in)
{
    return (int)ceil((double)(n_in + RS_TAPS) / r->step) + 2;
}

static int16_t to_s16(float v)
{
    v = v * 32768.0f;
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return (int16_t)lrintf(v);
}

/* emit every output whose filter window is fully inside the history */
static int run(resampler_t *r, int16_t *out, int out_cap)
{
    const int half = RS_TAPS / 2;
    int n = 0;
    while (n < out_cap) {
        int i0 = (int)floor(r->pos);
        if (i0 + half >= r->nhist) break;
        double frac = r->pos - i0;
        double fp = frac * RS_PHASES;
        int ph = (int)fp;
        float a = (float)(fp - ph);
        const float *h0 = r->table[ph], *h1 = r->table[ph + 1];
        const float *xl = &r->hist[0][i0 - (half - 1)], *xr = &r->hist[1][i0 - (half - 1)];
        float sl = 0.0f, sr = 0.0f;
        for (int k = 0; k < RS_TAPS; k++) {
            float h = h0[k] + a * (h1[k] - h0[k]);
            sl += xl[k] * h;
            sr += xr[k] * h;
        }
        out[2 * n] = to_s16(sl);
        out[2 * n + 1] = to_s16(sr);
        n++;
        r->pos += r->step;
    }
    /* drop history no future output needs */
    int keep_from = (int)floor(r->pos) - (half - 1);
    if (keep_from > 0) {
        if (keep_from > r->nhist) keep_from = r->nhist;
        for (int c = 0; c < 2; c++)
            memmove(r->hist[c], r->hist[c] + keep_from, (size_t)(r->nhist - keep_from) * sizeof(float));
        r->nhist -= keep_from;
        r->pos -= keep_from;
    }
    return n;
}

static int push_f(resampler_t *r, const int16_t *in, int n, int16_t *out, int out_cap)
{
    int written = 0;
    while (n > 0) {
        int room = (int)(sizeof(r->hist[0]) / sizeof(float)) - r->nhist;
        int take = n < room ? n : room;
        if (take > RS_CHUNK) take = RS_CHUNK;
        for (int i = 0; i < take; i++) {
            r->hist[0][r->nhist + i] = in ? in[2 * i] * (1.0f / 32768.0f) : 0.0f;
            r->hist[1][r->nhist + i] = in ? in[2 * i + 1] * (1.0f / 32768.0f) : 0.0f;
        }
        r->nhist += take;
        if (in) in += 2 * take;
        n -= take;
        written += run(r, out + 2 * written, out_cap - written);
    }
    return written;
}

int rs_push(resampler_t *r, const int16_t *in, int n, int16_t *out, int out_cap)
{
    if (r->passthrough) {
        int m = n < out_cap ? n : out_cap;
        memcpy(out, in, (size_t)m * 2 * sizeof(int16_t));
        return m;
    }
    return push_f(r, in, n, out, out_cap);
}

int rs_finish(resampler_t *r, int16_t *out, int out_cap)
{
    if (r->passthrough) return 0;
    return push_f(r, NULL, RS_TAPS, out, out_cap);
}
