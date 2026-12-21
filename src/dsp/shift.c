/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "shift.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define N       4096                  /* frame: 93 ms, bass partials resolved */
#define NH      (N / 2)
#define HS      1024                  /* synthesis hop: 4x overlap */
#define YR      16384                 /* the stretched signal's ring, per channel */
#define YM      (YR - 1)
#define TAPS    64                    /* interpolator taps (even) */
#define HALF    (TAPS / 2)
#define PHASES  512
#define AA_KEEP 0.96f                 /* shifting up: keep bins below this share of the new Nyquist */
#define AA_TAPER 24                   /* ... fading out over this many bins */
#ifndef TR_FRAC
#define TR_FRAC  0.5f                 /* a hit: the energy above TR_LO_HZ rose by this share of it since the last frame */
#endif
#ifndef TR_BIN
#define TR_BIN   4.0f                 /* ... and a bin whose energy rose this much (+6 dB) keeps the song's phase */
#endif
#define TR_LO_HZ 200.0f

struct ksh {
    int     st;
    const int16_t *sub;               /* taken off the song as it's read (ksh_set_sub), or NULL */
    float   sub_g;
    double  a;                        /* 2^(st/12) */
    int64_t m;                        /* the next synthesis frame (centred at m * HS on the stretched timeline) */
    int64_t j;                        /* the next song frame out */
    int64_t y_clear;                  /* the ring is cleared up to here (exclusive) */
    int64_t ca_prev;                  /* the last analysis centre */
    int     first;                    /* no frame yet: phases start as they are */
    float   win[N];
    float   twc[NH], tws[NH];
    int     br[N];
    float   re[N], im[N];
    float   lr[NH + 1], li[NH + 1], rr[NH + 1], ri[NH + 1];
    float   mag[NH + 1], mag_prev[NH + 1], phi[NH + 1], phi_prev[NH + 1], th[NH + 1], th_prev[NH + 1];
    float   aa[NH + 1];               /* per-bin gain: 1, or the shift-up cut */
    int     pk[NH + 1];
    float   y[2][YR];
    float   kern[PHASES + 1][TAPS];
};

static double bessel_i0(double x)
{
    double sum = 1.0, term = 1.0, q = x * x / 4.0;
    for (int k = 1; k < 40; k++) { term *= q / ((double)k * k); sum += term; if (term < 1e-12 * sum) break; }
    return sum;
}

ksh_t *ksh_new(void)
{
    ksh_t *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    for (int i = 0; i < N; i++) {
        s->win[i] = (float)(0.5 - 0.5 * cos(2.0 * M_PI * i / N));
        int r = 0;
        for (int b = 1, v = i; b < N; b <<= 1, v >>= 1) r = (r << 1) | (v & 1);
        s->br[i] = r;
    }
    for (int i = 0; i < NH; i++) {
        s->twc[i] = (float)cos(-2.0 * M_PI * i / N);
        s->tws[i] = (float)sin(-2.0 * M_PI * i / N);
    }
    /* the interpolator: Kaiser-windowed sinc, cut at 0.46 of the rate (stopband from ~0.5) */
    const double fc = 0.92, beta = 8.0, i0b = bessel_i0(beta);
    for (int ph = 0; ph <= PHASES; ph++) {
        const double frac = (double)ph / PHASES;
        double sum = 0.0;
        for (int k = 0; k < TAPS; k++) {
            const double t = (double)(k - (HALF - 1)) - frac;
            const double u = t / (double)HALF;
            const double w = fabs(u) >= 1.0 ? 0.0 : bessel_i0(beta * sqrt(1.0 - u * u)) / i0b;
            const double x = M_PI * fc * t;
            const double h = fc * (fabs(x) < 1e-9 ? 1.0 : sin(x) / x) * w;
            s->kern[ph][k] = (float)h;
            sum += h;
        }
        for (int k = 0; k < TAPS; k++) s->kern[ph][k] = (float)(s->kern[ph][k] / sum);
    }
    ksh_start(s, 0, 0);
    return s;
}

void ksh_free(ksh_t *s) { free(s); }

static int64_t floordiv(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

void ksh_start(ksh_t *s, int st, uint32_t at)
{
    if (st < -KSH_ST_MAX) st = -KSH_ST_MAX;
    if (st > KSH_ST_MAX) st = KSH_ST_MAX;
    s->st = st;
    s->sub = NULL;
    s->a = pow(2.0, st / 12.0);
    s->j = at;
    /* every frame that reaches the first sample the interpolator reads */
    const int64_t t0 = (int64_t)floor(s->a * at) - HALF;
    s->m = floordiv(t0 - NH, HS);
    s->y_clear = s->m * HS - NH;
    s->first = 1;
    /* shifting up: the stretched signal must sit under the new Nyquist (1/a of the old) */
    const float kc = s->a > 1.0 ? (float)NH / (float)s->a * AA_KEEP : (float)NH + 1.0f;
    for (int k = 0; k <= NH; k++) {
        const float d = kc - (float)k;
        s->aa[k] = d >= AA_TAPER ? 1.0f : d <= 0.0f ? 0.0f : 0.5f - 0.5f * cosf((float)M_PI * d / AA_TAPER);
    }
}

void ksh_set_sub(ksh_t *s, const int16_t *sub, float g)
{
    s->sub = g > 0.0f ? sub : NULL;
    s->sub_g = g * (1.0f / 32768.0f);
}

int ksh_shift(const ksh_t *s) { return s->st; }
uint32_t ksh_pos(const ksh_t *s) { return (uint32_t)s->j; }

static void fft(ksh_t *s)
{
    for (int len = 2; len <= N; len <<= 1) {
        const int half = len >> 1, step = N / len;
        for (int i = 0; i < N; i += len)
            for (int j = 0; j < half; j++) {
                const float wr = s->twc[j * step], wi = s->tws[j * step];
                const int a = i + j, b = a + half;
                const float tr = s->re[b] * wr - s->im[b] * wi, ti = s->re[b] * wi + s->im[b] * wr;
                s->re[b] = s->re[a] - tr; s->im[b] = s->im[a] - ti;
                s->re[a] += tr;           s->im[a] += ti;
            }
    }
}

static float princarg(float x) { return x - 2.0f * (float)M_PI * floorf(x / (2.0f * (float)M_PI) + 0.5f); }

/* one frame: analyse the song around ca, turn every bin's phase on, add it to the stretched signal */
static void frame(ksh_t *s, const int16_t *src, uint32_t lim)
{
    const int64_t ca = (int64_t)llround((double)s->m * HS / s->a);
    const int64_t at = ca - NH;
    for (int n = 0; n < N; n++) {
        const int64_t i = at + n;
        float l = 0.0f, r = 0.0f;
        if (i >= 0 && i < (int64_t)lim) {
            l = src[2 * i] * (1.0f / 32768.0f);
            r = src[2 * i + 1] * (1.0f / 32768.0f);
            if (s->sub) { l -= s->sub[2 * i] * s->sub_g; r -= s->sub[2 * i + 1] * s->sub_g; }
        }
        s->re[s->br[n]] = l * s->win[n];                /* left + i right: one transform for both */
        s->im[s->br[n]] = r * s->win[n];
    }
    fft(s);
    for (int k = 0; k <= NH; k++) {
        const int nk = (N - k) & (N - 1);
        s->lr[k] = 0.5f * (s->re[k] + s->re[nk]);
        s->li[k] = 0.5f * (s->im[k] - s->im[nk]);
        s->rr[k] = 0.5f * (s->im[k] + s->im[nk]);
        s->ri[k] = -0.5f * (s->re[k] - s->re[nk]);
        const float mr = s->lr[k] + s->rr[k], mi = s->li[k] + s->ri[k];
        s->mag[k] = mr * mr + mi * mi;
        s->phi[k] = atan2f(mi, mr);
    }
    if (s->first) {
        for (int k = 0; k <= NH; k++) s->th[k] = 0.0f;
        s->first = 0;
    } else {
        /* identity phase locking: each peak's phase runs on at its own frequency, its neighbours keep their offsets to it */
        const float dha = (float)(ca - s->ca_prev);
        float mx = 0.0f;
        for (int k = 0; k <= NH; k++) if (s->mag[k] > mx) mx = s->mag[k];
        const float floor_ = mx * 1e-10f;
        /* a hit (drums): the bins it brought keep the song's phases, so it stays sharp instead of smeared over the frame */
        const int klo = (int)(TR_LO_HZ * N / 44100.0f);
        float rise = 0.0f, all = 0.0f;
        for (int k = klo; k <= NH; k++) { const float d = s->mag[k] - s->mag_prev[k]; if (d > 0.0f) rise += d; all += s->mag[k]; }
        const int hit = all > floor_ && rise > TR_FRAC * all;
        int np = 0;
        for (int k = 2; k <= NH - 2; k++) {
            const float v = s->mag[k];
            if (v > floor_ && v > s->mag[k - 1] && v >= s->mag[k + 1] && v > s->mag[k - 2] && v >= s->mag[k + 2]) s->pk[np++] = k;
        }
        if (!np) {
            for (int k = 0; k <= NH; k++) s->th[k] = 0.0f;
        } else {
            int lo = 0;
            for (int q = 0; q < np; q++) {
                const int p = s->pk[q];
                const float om = 2.0f * (float)M_PI * (float)p / (float)N;
                const float w = om + princarg(s->phi[p] - s->phi_prev[p] - om * dha) / dha;
                const float psi = s->phi_prev[p] + s->th_prev[p] + w * (float)HS;
                const float t = hit && p >= klo && s->mag[p] > TR_BIN * s->mag_prev[p] ? 0.0f : princarg(psi - s->phi[p]);
                int hi = NH;                                   /* the region ends at the lowest bin before the next peak */
                if (q + 1 < np) {
                    const int p2 = s->pk[q + 1];
                    hi = p;
                    for (int k = p + 1; k < p2; k++) if (s->mag[k] < s->mag[hi]) hi = k;
                    if (hi == p) hi = (p + p2) / 2;
                }
                for (int k = lo; k <= hi; k++) s->th[k] = t;
                lo = hi + 1;
            }
        }
    }
    s->th[0] = s->th[NH] = 0.0f;                               /* DC and Nyquist stay real */
    memcpy(s->phi_prev, s->phi, sizeof(s->phi));
    memcpy(s->mag_prev, s->mag, sizeof(s->mag));
    memcpy(s->th_prev, s->th, sizeof(s->th));
    s->ca_prev = ca;

    /* both channels turned alike; pack Z = YL + i YR, transform back with conj(FFT(conj Z)) */
    for (int k = 0; k <= NH; k++) {
        const float c = cosf(s->th[k]) * s->aa[k], sn = sinf(s->th[k]) * s->aa[k];
        const float ar = s->lr[k] * c - s->li[k] * sn, ai = s->lr[k] * sn + s->li[k] * c;   /* YL */
        const float br = s->rr[k] * c - s->ri[k] * sn, bi = s->rr[k] * sn + s->ri[k] * c;   /* YR */
        if (k == 0 || k == NH) {
            s->re[s->br[k]] = ar; s->im[s->br[k]] = -br;
            continue;
        }
        s->re[s->br[k]] = ar - bi;     s->im[s->br[k]] = -(ai + br);           /* conj Z(k) */
        s->re[s->br[N - k]] = ar + bi; s->im[s->br[N - k]] = -(br - ai);       /* conj Z(N-k) */
    }
    fft(s);
    const int64_t cs = s->m * HS, y0 = cs - NH, y1 = cs + NH;
    for (int64_t t = s->y_clear > y0 ? s->y_clear : y0; t < y1; t++) s->y[0][t & YM] = s->y[1][t & YM] = 0.0f;
    if (y1 > s->y_clear) s->y_clear = y1;
    const float g = 1.0f / ((float)N * 1.5f);                 /* the transform's N, and Hann^2 at 4x overlap */
    for (int n = 0; n < N; n++) {
        const int64_t t = (y0 + n) & YM;
        const float w = s->win[n] * g;
        s->y[0][t] += s->re[n] * w;
        s->y[1][t] -= s->im[n] * w;                            /* conj of the result */
    }
    s->m++;
}

static int16_t to_s16(float v)
{
    v *= 32768.0f;
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return (int16_t)lrintf(v);
}

int ksh_render(ksh_t *s, const int16_t *src, uint32_t avail, uint32_t total, int16_t *out, int max)
{
    const uint32_t lim = avail < total ? avail : total;
    int n = 0;
    while (n < max && s->j < (int64_t)total) {
        const double tpos = s->a * (double)s->j;
        const int64_t i0 = (int64_t)floor(tpos);
        while (i0 + HALF >= s->m * HS - NH) {                  /* not final yet: the next frame first */
            const int64_t ca = (int64_t)llround((double)s->m * HS / s->a);
            if (ca + NH > (int64_t)avail && avail < total) return n;   /* the song isn't decoded that far */
            frame(s, src, lim);
        }
        const double fp = (tpos - (double)i0) * PHASES;
        const int ph = (int)fp;
        const float fr = (float)(fp - ph);
        const float *h0 = s->kern[ph], *h1 = s->kern[ph + 1];
        float l = 0.0f, r = 0.0f;
        const int64_t b = i0 - (HALF - 1);
        for (int k = 0; k < TAPS; k++) {
            const float h = h0[k] + fr * (h1[k] - h0[k]);
            const int64_t t = (b + k) & YM;
            l += s->y[0][t] * h;
            r += s->y[1][t] * h;
        }
        out[2 * n] = to_s16(l);
        out[2 * n + 1] = to_s16(r);
        n++;
        s->j++;
    }
    return n;
}
