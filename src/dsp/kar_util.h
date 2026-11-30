/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Small shared DSP helpers: RBJ biquads, one-pole smoothers, dB conversion.
 * Header-only, no allocation.
 */
#ifndef TINYKARAOKE_UTIL_H
#define TINYKARAOKE_UTIL_H

#include <math.h>

#ifndef KAR_PI
#define KAR_PI 3.14159265358979323846f
#endif

static inline float kar_clampf(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }
static inline float kar_db_to_lin(float db) { return powf(10.0f, db * 0.05f); }
static inline float kar_lin_to_db(float x) { return 20.0f * log10f(x > 1e-9f ? x : 1e-9f); }
/* coefficient of a one-pole smoother reaching ~63% in `ms` milliseconds */
static inline float kar_onepole_coef(float ms, float sr) { return ms <= 0.0f ? 1.0f : 1.0f - expf(-1.0f / (ms * 0.001f * sr)); }
/* flush denormals / tiny values in feedback paths */
static inline float kar_flush(float x) { return (x > -1e-15f && x < 1e-15f) ? 0.0f : x; }

/* Transposed direct form II biquad. */
typedef struct { float b0, b1, b2, a1, a2, z1, z2; } kar_biquad;

static inline float kar_bq_run(kar_biquad *q, float x)
{
    float y = q->b0 * x + q->z1;
    q->z1 = kar_flush(q->b1 * x - q->a1 * y + q->z2);
    q->z2 = kar_flush(q->b2 * x - q->a2 * y);
    return y;
}

static inline void kar_bq_set(kar_biquad *q, float b0, float b1, float b2, float a0, float a1, float a2)
{
    q->b0 = b0 / a0; q->b1 = b1 / a0; q->b2 = b2 / a0; q->a1 = a1 / a0; q->a2 = a2 / a0;
}

static inline void kar_bq_lowpass(kar_biquad *q, float f, float Q, float sr)
{
    float w = 2.0f * KAR_PI * f / sr, c = cosf(w), al = sinf(w) / (2.0f * Q);
    kar_bq_set(q, (1 - c) * 0.5f, 1 - c, (1 - c) * 0.5f, 1 + al, -2 * c, 1 - al);
}

static inline void kar_bq_highpass(kar_biquad *q, float f, float Q, float sr)
{
    float w = 2.0f * KAR_PI * f / sr, c = cosf(w), al = sinf(w) / (2.0f * Q);
    kar_bq_set(q, (1 + c) * 0.5f, -(1 + c), (1 + c) * 0.5f, 1 + al, -2 * c, 1 - al);
}

static inline void kar_bq_peak(kar_biquad *q, float f, float Q, float db, float sr)
{
    float A = powf(10.0f, db / 40.0f), w = 2.0f * KAR_PI * f / sr, c = cosf(w), al = sinf(w) / (2.0f * Q);
    kar_bq_set(q, 1 + al * A, -2 * c, 1 - al * A, 1 + al / A, -2 * c, 1 - al / A);
}

static inline void kar_bq_highshelf(kar_biquad *q, float f, float db, float sr)
{
    float A = powf(10.0f, db / 40.0f), w = 2.0f * KAR_PI * f / sr, c = cosf(w), s = sinf(w);
    float al = s / 2.0f * sqrtf(2.0f), sA = 2.0f * sqrtf(A) * al;
    kar_bq_set(q, A * ((A + 1) + (A - 1) * c + sA), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - sA),
               (A + 1) - (A - 1) * c + sA, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - sA);
}

#endif
