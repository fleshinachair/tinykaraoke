/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Host-native tests (scripts/test.sh). No Schwung headers; the worker is
 * driven by hand (kar_create(..., 0) + kar_worker_step) so every test is
 * deterministic. Run from the repo root: fixtures are read from tests/fixtures.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#undef malloc
#undef calloc
#undef realloc
#undef free

#include "engine.h"
#include "cdg.h"
#define LYR_TEST_MAX 20000
#include "library.h"
#include "decoder.h"
#include "midikar.h"
#include "midisynth.h"
#include "ustar.h"
#include "ustar_cdg.h"
#include "lrc.h"
#include "limiter.h"
#include "resample.h"
#include "vocal.h"
#include "speaker.h"
#include "bleed.h"
#include "blend.h"
#include "vocut.h"
#include "keyfind.h"
#include "shift.h"
#include "viz.h"
#include "dsp.h"

/* ---------------------------------------------------------------- alloc hook */
static _Thread_local int g_in_rt;   /* per thread: the worker may allocate while the audio thread runs */
static int g_rt_allocs;
void *tk_malloc(size_t n) { if (g_in_rt) g_rt_allocs++; return malloc(n); }
void *tk_calloc(size_t a, size_t b) { if (g_in_rt) g_rt_allocs++; return calloc(a, b); }
void *tk_realloc(void *p, size_t n) { if (g_in_rt) g_rt_allocs++; return realloc(p, n); }
void  tk_free(void *p) { if (g_in_rt && p) g_rt_allocs++; free(p); }

/* ---------------------------------------------------------------- harness */
static int g_checks, g_fails;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define SR 44100.0f
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* RT wrappers: everything the host calls on the audio thread goes through these */
static void rt_render(kar_t *k, const int16_t *mic, int16_t *out, int n) { g_in_rt = 1; kar_render(k, mic, out, n); g_in_rt = 0; }
static int rt_set(kar_t *k, const char *key, const char *v) { g_in_rt = 1; int r = kar_set_param(k, key, v); g_in_rt = 0; return r; }
static int rt_get(kar_t *k, const char *key, char *b, int n) { g_in_rt = 1; int r = kar_get_param(k, key, b, n); g_in_rt = 0; return r; }

#ifdef _WIN32
#include <windows.h>
static void nap_ms(int ms) { Sleep((DWORD)ms); }
#else
#include <time.h>
static void nap_ms(int ms) { struct timespec ts = { 0, ms * 1000000L }; nanosleep(&ts, NULL); }
#endif

static int has(const char *s, const char *what) { return strstr(s, what) != NULL; }
static void mkdir_p(const char *d);
/* field i (0-based) of a "pads" reading; -1e9 when it has none */
static double pad_field(const char *s, int i)
{
    while (i-- > 0 && s) { s = strchr(s, '|'); if (s) s++; }
    return s ? atof(s) : -1e9;
}

static void drain(kar_t *k) { for (int i = 0; i < 100000 && kar_worker_step(k); i++) {} }

/* autocorrelation pitch of x[0..n) in [fmin, fmax] */
static float pitch_of(const float *x, int n, float sr, float fmin, float fmax)
{
    int lo = (int)(sr / fmax), hi = (int)(sr / fmin);
    double best = -1e30;
    int bt = lo;
    for (int t = lo; t <= hi; t++) {
        double s = 0, e0 = 0, e1 = 0;
        for (int i = 0; i + t < n; i++) { s += x[i] * x[i + t]; e0 += x[i] * x[i]; e1 += x[i + t] * x[i + t]; }
        double r = s / sqrt(e0 * e1 + 1e-12);
        if (r > best) { best = r; bt = t; }
    }
    /* parabolic refine */
    double rm = 0, r0 = 0, rp = 0;
    for (int d = -1; d <= 1; d++) {
        int t = bt + d;
        double s = 0, e0 = 0, e1 = 0;
        for (int i = 0; i + t < n; i++) { s += x[i] * x[i + t]; e0 += x[i] * x[i]; e1 += x[i + t] * x[i + t]; }
        double r = s / sqrt(e0 * e1 + 1e-12);
        if (d < 0) rm = r; else if (d == 0) r0 = r; else rp = r;
    }
    double den = rm - 2 * r0 + rp, off = fabs(den) > 1e-12 ? 0.5 * (rm - rp) / den : 0.0;
    return sr / (float)(bt + off);
}

/* level of one frequency in dB re a full-scale sine (Goertzel) */
static double band_db(const float *x, int n, double f)
{
    double w = 2 * M_PI * f / SR, c = 2 * cos(w), s1 = 0, s2 = 0;
    for (int i = 0; i < n; i++) { double s = x[i] + c * s1 - s2; s2 = s1; s1 = s; }
    return 10 * log10((s1 * s1 + s2 * s2 - c * s1 * s2) / ((double)n * n / 4) + 1e-20);
}

static double rms(const float *x, int n) { double s = 0; for (int i = 0; i < n; i++) s += x[i] * x[i]; return sqrt(s / (n > 0 ? n : 1)); }

/* band_db with a Hann window: tones a few Hz apart don't leak into each other */
static double hann_db(const float *x, int n, double f)
{
    float *w = malloc(sizeof(float) * (size_t)n);
    for (int i = 0; i < n; i++) w[i] = x[i] * (float)(0.5 - 0.5 * cos(2 * M_PI * i / n));
    double d = band_db(w, n, f) + 6.02;          /* Hann coherent gain 1/2 */
    free(w);
    return d;
}

/* ================================================================ resampler */
static void test_resampler(void)
{
    printf("resampler\n");
    static resampler_t r;
    const int n_in = 48000;
    int16_t *in = malloc(sizeof(int16_t) * 2 * n_in);
    int16_t *out = malloc(sizeof(int16_t) * 2 * 60000);
    float *f = malloc(sizeof(float) * 60000);
    /* 1 kHz at 48 k -> 44.1 k: same pitch, same level, right length */
    for (int i = 0; i < n_in; i++) { in[2 * i] = in[2 * i + 1] = (int16_t)(16000 * sin(2 * M_PI * 1000.0 * i / 48000.0)); }
    rs_init(&r, 48000, 44100);
    int w = 0;
    for (int i = 0; i < n_in; i += 1000) w += rs_push(&r, in + 2 * i, 1000, out + 2 * w, 60000 - w);
    w += rs_finish(&r, out + 2 * w, 60000 - w);
    CHECK(abs(w - 44100) < 40, "48k->44.1k: %d frames out for 1 s (want ~44100)", w);
    for (int i = 0; i < w; i++) f[i] = out[2 * i] / 32768.0f;
    float p = pitch_of(f + 4000, 4096, 44100, 500, 2000);
    CHECK(fabsf(p - 1000.0f) < 1.5f, "1 kHz came out at %.2f Hz", p);
    double lv = rms(f + 4000, 30000) * sqrt(2.0) * 32768.0;
    CHECK(fabs(lv - 16000) < 300, "level %.0f (want 16000)", lv);
    /* 23.5 kHz at 48 k is above 44.1 k's Nyquist (22.05): it must be filtered, not folded down to 20.6 kHz */
    for (int i = 0; i < n_in; i++) { in[2 * i] = in[2 * i + 1] = (int16_t)(16000 * sin(2 * M_PI * 23500.0 * i / 48000.0)); }
    rs_init(&r, 48000, 44100);
    w = 0;
    for (int i = 0; i < n_in; i += 1000) w += rs_push(&r, in + 2 * i, 1000, out + 2 * w, 60000 - w);
    for (int i = 0; i < w; i++) f[i] = out[2 * i] / 32768.0f;
    double alias_db = 20 * log10(rms(f + 4000, 30000) / (16000 / 32768.0 / sqrt(2.0)) + 1e-12);
    CHECK(alias_db < -40.0, "23.5 kHz folds back at %.1f dB", alias_db);
    /* same rate passes through untouched */
    rs_init(&r, 44100, 44100);
    w = rs_push(&r, in, 1000, out, 60000);
    CHECK(w == 1000 && memcmp(in, out, 4000) == 0, "44.1k passthrough");
    /* 22.05 k mono-ish source upsampled: length doubles */
    rs_init(&r, 22050, 44100);
    w = 0;
    for (int i = 0; i < 22050; i += 1000) w += rs_push(&r, in + 2 * i, (22050 - i) < 1000 ? 22050 - i : 1000, out + 2 * w, 60000 - w);
    w += rs_finish(&r, out + 2 * w, 60000 - w);
    CHECK(abs(w - 44100) < 80, "22.05k->44.1k: %d frames", w);
    free(in); free(out); free(f);
}

/* ================================================================ limiter */
static void test_limiter(void)
{
    printf("limiter\n");
    static limiter_t m;
    lim_init(&m, SR, -1.0f);
    const float ceil_ = powf(10.0f, -1.0f / 20.0f);
    float l[512], r[512], maxo = 0;
    unsigned seed = 1;
    for (int b = 0; b < 400; b++) {
        for (int i = 0; i < 512; i++) {
            seed = seed * 1664525u + 1013904223u;
            float n = ((seed >> 8) / 16777216.0f - 0.5f) * 6.0f;          /* up to +-3: hot */
            l[i] = n; r[i] = -0.5f * n + sinf(i * 0.1f);
        }
        lim_process(&m, l, r, 512);
        for (int i = 0; i < 512; i++) { if (fabsf(l[i]) > maxo) maxo = fabsf(l[i]); if (fabsf(r[i]) > maxo) maxo = fabsf(r[i]); }
    }
    CHECK(maxo <= ceil_ + 1e-6f, "peak %.4f over the ceiling %.4f", maxo, ceil_);
    /* quiet signals pass unchanged (after the lookahead latency) */
    lim_init(&m, SR, -1.0f);
    float in[2048];
    for (int i = 0; i < 2048; i++) { in[i] = 0.3f * sinf(i * 0.05f); l[i % 512] = 0; }
    float a[2048], b2[2048];
    memcpy(a, in, sizeof(a)); memcpy(b2, in, sizeof(b2));
    lim_process(&m, a, b2, 2048);
    float err = 0;
    for (int i = LIM_LOOK; i < 2048; i++) { float e = fabsf(a[i] - in[i - (LIM_LOOK - 1)]); if (e > err) err = e; }
    CHECK(err < 1e-5f, "quiet signal altered by %.6f", err);
}

/* ================================================================ vocal chain */
static vocal_t g_v;

static void vocal_run(vocal_params *p, float freq, float amp, int n, float *ol, float *or_)
{
    vocal_init(&g_v, SR);
    vocal_set(&g_v, p);
    float in[256];
    for (int i = 0; i < n; i += 256) {
        int m = n - i < 256 ? n - i : 256;
        for (int j = 0; j < m; j++) in[j] = amp * sinf(2.0f * (float)M_PI * freq * (float)(i + j) / SR);
        g_in_rt = 1;
        vocal_process(&g_v, in, ol + i, or_ + i, m);
        g_in_rt = 0;
    }
}

static void test_vocal(void)
{
    printf("vocal chain\n");
    const int n = 44100;
    float *l = malloc(sizeof(float) * n), *r = malloc(sizeof(float) * n);
    vocal_params p;
    memset(&p, 0, sizeof(p));
    p.scale = VT_SCALE_CHROMATIC;
    p.echo_ms_l = 110; p.echo_ms_r = 165; p.echo_fb = 0.2f;

    /* silence in, silence out, no NaN */
    vocal_run(&p, 0, 0, n, l, r);
    int bad = 0;
    for (int i = 0; i < n; i++) if (!isfinite(l[i]) || fabsf(l[i]) > 1e-4f) bad++;
    CHECK(bad == 0, "silence produced %d bad samples", bad);

    /* everything at 0: the voice passes at its own pitch */
    vocal_run(&p, 226.0f, 0.3f, n, l, r);
    float f0 = pitch_of(l + n / 2, 8192, SR, 80, 800);
    CHECK(fabsf(f0 - 226.0f) < 1.5f, "dry voice at %.1f Hz (want 226)", f0);

    /* Pitch Tune at 100%: 223 Hz (24 cents over A3) snaps to A3 = 220. (Not 226: at 47 cents it is
     * inside cher's 20-cent note hysteresis, and either neighbour is a correct answer.) */
    p.tune = 1.0f;
    vocal_run(&p, 223.0f, 0.3f, n, l, r);
    {
        double e220 = band_db(l + n / 2, 16384, 220), e223 = band_db(l + n / 2, 16384, 223);
        CHECK(e220 - e223 > 15.0, "tuned voice: 220 Hz %.1f dB vs 223 Hz %.1f dB", e220, e223);
    }
    CHECK(g_v.meter_voiced == 1, "tracker voiced on a steady tone");
    CHECK(fabsf(g_v.meter_cents - 23.4f) < 6.0f, "meter says %.1f cents (want ~+23)", g_v.meter_cents);

    /* Pitch Tune at 0 leaves it alone */
    p.tune = 0.0f;
    vocal_run(&p, 226.0f, 0.3f, n, l, r);
    f0 = pitch_of(l + n / 2, 8192, SR, 80, 800);
    CHECK(fabsf(f0 - 226.0f) < 1.5f, "untuned voice at %.1f Hz", f0);

    /* harmony intervals: chromatic fixed, in a key diatonic */
    CHECK(vocal_harmony_interval(KAR_HARM_OCT_DOWN, 60, 0, VT_SCALE_MAJOR, -1) == -12, "octave down");
    CHECK(vocal_harmony_interval(KAR_HARM_THIRD, 60, 0, VT_SCALE_CHROMATIC, -1) == 4, "chromatic third = 4");
    CHECK(vocal_harmony_interval(KAR_HARM_THIRD, 60, 0, VT_SCALE_MAJOR, -1) == 4, "C major: C -> E = 4");
    CHECK(vocal_harmony_interval(KAR_HARM_THIRD, 62, 0, VT_SCALE_MAJOR, -1) == 3, "C major: D -> F = 3");
    CHECK(vocal_harmony_interval(KAR_HARM_FIFTH, 71, 0, VT_SCALE_MAJOR, -1) == 6, "C major: B -> F = 6");
    CHECK(vocal_harmony_interval(KAR_HARM_FIFTH, 60, 0, VT_SCALE_CHROMATIC, -1) == 7, "chromatic fifth = 7");
    /* on a chord: the next chord note up (+3rd), the one after (+5th); off it, the scale's */
    {
        static const struct { int harm, note, scale, chord, want; const char *what; } hc[] = {
            { KAR_HARM_THIRD, 60, VT_SCALE_MAJOR, 0, 4, "C over C: E" },
            { KAR_HARM_THIRD, 64, VT_SCALE_MAJOR, 0, 3, "E over C: G" },
            { KAR_HARM_THIRD, 67, VT_SCALE_MAJOR, 0, 5, "G over C: C" },
            { KAR_HARM_FIFTH, 60, VT_SCALE_MAJOR, 0, 7, "+5th, C over C: G" },
            { KAR_HARM_FIFTH, 64, VT_SCALE_MAJOR, 0, 8, "+5th, E over C: C" },
            { KAR_HARM_FIFTH, 67, VT_SCALE_MAJOR, 0, 9, "+5th, G over C: E" },
            { KAR_HARM_THIRD, 60, VT_SCALE_MAJOR, 21, 4, "C over Am: E" },
            { KAR_HARM_THIRD, 57, VT_SCALE_MAJOR, 21, 3, "A over Am: C" },
            { KAR_HARM_THIRD, 57, VT_SCALE_MAJOR, 9, 4, "A over A major (C major has C): C#" },
            { KAR_HARM_THIRD, 71, VT_SCALE_CHROMATIC, 7, 3, "chromatic, B over G: D" },
            { KAR_HARM_THIRD, 62, VT_SCALE_MAJOR, 0, 3, "D over C (off the chord): the scale's F" },
            { KAR_HARM_OCT_DOWN, 64, VT_SCALE_MAJOR, 0, -12, "the octave ignores the chord" },
        };
        for (size_t i = 0; i < sizeof(hc) / sizeof(hc[0]); i++) {
            const int got = vocal_harmony_interval(hc[i].harm, hc[i].note, 0, hc[i].scale, hc[i].chord);
            CHECK(got == hc[i].want, "%s: %d (want %d)", hc[i].what, got, hc[i].want);
        }
    }

    /* Harmony on a 220 Hz tone. PSOLA keeps the spectral envelope, so on a pure sine the octave-down
     * voice shows as odd multiples of 110 Hz (330 Hz) rather than a strong 110; the fifth sits at 330. */
    p.tune = 1.0f;
    vocal_run(&p, 220.0f, 0.3f, n, l, r);
    double off330 = band_db(r + n / 2, 16384, 330);
    p.harmony = KAR_HARM_OCT_DOWN;
    vocal_run(&p, 220.0f, 0.3f, n, l, r);
    double oct330 = band_db(r + n / 2, 16384, 330);
    CHECK(oct330 - off330 > 20.0, "-1 Oct adds 110 Hz periodicity: 330 Hz %.1f dB (off: %.1f)", oct330, off330);
    p.harmony = KAR_HARM_FIFTH;
    vocal_run(&p, 220.0f, 0.3f, n, l, r);
    double lead = band_db(r + n / 2, 16384, 220), fifth = band_db(r + n / 2, 16384, 330);
    CHECK(fifth > lead - 10.0 && fifth < lead + 2.0, "+5th voice at %.1f dB against the lead's %.1f dB", fifth, lead);
    p.harmony = KAR_HARM_OFF;

    /* the Formant knob on Monster / Chipmunk (follow 7 st): the pitch goes with it, all the way at either end */
    p.tune = 0.0f;
    p.follow_st = 7.0f;
    {
        static const float fk[4] = { -1.0f, -0.5f, 0.0f, 1.0f };
        for (int i = 0; i < 4; i++) {
            p.formant = fk[i];
            vocal_run(&p, 220.0f, 0.3f, n, l, r);
            const float want = 220.0f * powf(2.0f, 7.0f * fk[i] / 12.0f);
            const float f0 = pitch_of(l + n / 2, 8192, SR, want * 0.75f, want * 1.4f);   /* within the octave: a steady tone also fits 2 and 4 periods */
            CHECK(fabsf(f0 - want) < want * 0.015f, "Formant %+.0f%% on Monster/Chipmunk: voice at %.1f Hz (want %.1f)", fk[i] * 100.0f, f0, want);
        }
    }
    p.follow_st = 0.0f;
    p.formant = 0.0f;

    /* echo: an impulse comes back after 110 ms (L) and 165 ms (R) */
    p.tune = 0.0f;
    p.echo = 1.0f;
    vocal_init(&g_v, SR);
    vocal_set(&g_v, &p);
    {
        float in[256] = {0};
        memset(l, 0, sizeof(float) * n); memset(r, 0, sizeof(float) * n);
        for (int i = 0; i < 16384; i += 256) {
            if (i == 0) in[10] = 1.0f; else in[10] = 0.0f;
            vocal_process(&g_v, in, l + i, r + i, 256);
        }
        int pl = 0, pr = 0;
        for (int i = 2000; i < 16384; i++) { if (fabsf(l[i]) > fabsf(l[pl])) pl = i; if (fabsf(r[i]) > fabsf(r[pr])) pr = i; }
        CHECK(abs(pl - (10 + 4851)) < 120, "left echo at %d samples (want ~4861)", pl);
        CHECK(abs(pr - (10 + 7276)) < 120, "right echo at %d samples (want ~7286)", pr);
    }
    p.echo = 0.0f;

    /* the whole chain at full settings stays finite and bounded on a loud voice */
    p.polish = 1; p.tune = 1; p.echo = 1; p.reverb = 1; p.harmony = KAR_HARM_FIFTH; p.mic_gain_db = 24;
    vocal_run(&p, 180.0f, 0.9f, n, l, r);
    float mx = 0;
    bad = 0;
    for (int i = 0; i < n; i++) { if (!isfinite(l[i]) || !isfinite(r[i])) bad++; if (fabsf(l[i]) > mx) mx = fabsf(l[i]); }
    CHECK(bad == 0 && mx < 8.0f, "full settings: %d non-finite, peak %.2f", bad, mx);
    CHECK(g_rt_allocs == 0, "the vocal chain allocated %d times", g_rt_allocs);
    free(l); free(r);
}

/* A voice-like tone: 10 harmonics at 1/k, peak about amp; silent from n_tone on. Continues g_v
 * unless fresh. Returns the input's RMS over [from, n_tone). */
static double voc_feed(const vocal_params *p, int fresh, float freq, float amp, int n_tone, int n, int from, float *ol, float *or_)
{
    if (fresh) vocal_init(&g_v, SR);
    vocal_set(&g_v, p);
    float in[256];
    double ss = 0;
    long cnt = 0;
    for (int i = 0; i < n; i += 256) {
        int m = n - i < 256 ? n - i : 256;
        for (int j = 0; j < m; j++) {
            float x = 0.0f;
            if (i + j < n_tone)
                for (int h = 1; h <= 10; h++) x += sinf(2.0f * (float)M_PI * freq * (float)h * (float)(i + j) / SR) / (float)h;
            in[j] = x * amp * (1.0f / 1.85f);
            if (i + j >= from && i + j < n_tone) { ss += (double)in[j] * in[j]; cnt++; }
        }
        g_in_rt = 1;
        vocal_process(&g_v, in, ol + i, or_ + i, m);
        g_in_rt = 0;
    }
    return cnt ? sqrt(ss / (double)cnt) : 0.0;
}

static void test_vocoder(void)
{
    printf("vocoder\n");
    /* the carrier's notes */
    {
        int nt[3];
        vocal_vocoder_notes(55, KAR_HARM_OFF, 0, VT_SCALE_MAJOR, 0, nt);
        CHECK(nt[0] == 55 && nt[1] == -1 && nt[2] == 48, "G over C: G3 + C3 (%d %d %d)", nt[0], nt[1], nt[2]);
        vocal_vocoder_notes(55, KAR_HARM_THIRD, 0, VT_SCALE_MAJOR, -1, nt);
        CHECK(nt[0] == 55 && nt[1] == 59 && nt[2] == -1, "+3rd in C, no chord: B3 (%d %d %d)", nt[0], nt[1], nt[2]);
        vocal_vocoder_notes(64, KAR_HARM_FIFTH, 0, VT_SCALE_MAJOR, 21, nt);
        CHECK(nt[0] == 64 && nt[1] == 72 && nt[2] == 57, "E over Am, +5th: C5 (the second chord note up), bass A3 (%d %d %d)", nt[0], nt[1], nt[2]);
        vocal_vocoder_notes(64, KAR_HARM_OCT_DOWN, 0, VT_SCALE_MAJOR, -1, nt);
        CHECK(nt[1] == 52, "-1 Oct: %d", nt[1]);
        vocal_vocoder_notes(31, KAR_HARM_OFF, 0, VT_SCALE_MAJOR, 0, nt);
        CHECK(nt[0] == 31 && nt[2] == -1, "no bass under E1: %d", nt[2]);
        vocal_vocoder_notes(-1, KAR_HARM_THIRD, 0, VT_SCALE_MAJOR, 0, nt);
        CHECK(nt[0] == -1 && nt[1] == -1 && nt[2] == -1, "nothing sung yet: no notes (the drone plays)");
    }

    const int n = 2 * 44100, half = n / 2;
    float *l = malloc(sizeof(float) * n), *r = malloc(sizeof(float) * n);
    vocal_params p;
    memset(&p, 0, sizeof(p));
    p.root = 0; p.scale = VT_SCALE_MAJOR; p.chord = -1;
    p.echo_ms_l = 110; p.echo_ms_r = 165; p.echo_fb = 0.2f;
    p.vocoder = 1; p.tune = 1.0f;

    /* 205 Hz sung in C major: the vocoder plays G3 (196 Hz), not the voice's own pitch */
    const double in_rms = voc_feed(&p, 1, 205.0f, 0.3f, n, n, half, l, r);
    const double g196 = hann_db(l + half, 16384, 196.0), g205 = hann_db(l + half, 16384, 205.0);
    CHECK(g196 - g205 > 20.0, "vocoder on G3: 196 Hz %.1f dB, 205 Hz %.1f dB", g196, g205);
    CHECK(g_v.voc_live == 1 && g_v.voc_note == 55, "voc live, note %d (want 55)", g_v.voc_note);
    /* as loud as the dry voice */
    {
        double s = 0;
        for (int i = half; i < n; i++) s += 0.25 * (double)(l[i] + r[i]) * (l[i] + r[i]);
        const double db = 20 * log10(sqrt(s / (n - half)) / in_rms);
        CHECK(fabs(db) < 3.0, "vocoder level %.1f dB from the dry voice", db);
    }
    const double off494 = hann_db(l + half, 16384, 493.88), off523 = hann_db(l + half, 16384, 523.25);
    /* as bright as the voice: a saw carrier falls ~3 dB an octave, so without daft's tilt the 2-8 kHz the words carry
     * in comes out 7-12 dB under the voice's (heard as a vocoder lost in the music). A G3 voice with harmonics to 6 kHz:
     * the share of its power above ~2 kHz in, against out */
    {
        float *bin = malloc(sizeof(float) * n);
        for (int i = 0; i < n; i++) {
            float x = 0.0f;
            for (int h = 1; h <= 30; h++) x += sinf(2.0f * (float)M_PI * 196.0f * (float)h * (float)i / SR) / (float)h;
            bin[i] = x * 0.08f;
        }
        vocal_init(&g_v, SR);
        vocal_set(&g_v, &p);
        g_in_rt = 1;
        for (int i = 0; i < n; i += 256) vocal_process(&g_v, bin + i, l + i, r + i, n - i < 256 ? n - i : 256);
        g_in_rt = 0;
        double share[2];
        for (int w = 0; w < 2; w++) {
            const float a = expf(-2.0f * (float)M_PI * 2000.0f / SR);
            float z[4] = { 0 }, prev[4] = { 0 };
            double all = 0, hi = 0;
            for (int i = 0; i < n; i++) {
                float y = w ? 0.5f * (l[i] + r[i]) : bin[i];
                for (int s = 0; s < 4; s++) { const float o = a * (z[s] + y - prev[s]); prev[s] = y; z[s] = o; y = o; }
                if (i >= half) { const double x = w ? 0.5 * (l[i] + r[i]) : bin[i]; all += x * x; hi += (double)y * y; }
            }
            share[w] = 10 * log10(hi / all);
        }
        CHECK(share[1] - share[0] > -9.0, "vocoder's top end %.1f dB against the voice's", share[1] - share[0]);
        free(bin);
    }

    /* +3rd: B3 joins (seen at its 2nd harmonic, where the voice has a band open) */
    p.harmony = KAR_HARM_THIRD;
    voc_feed(&p, 1, 205.0f, 0.3f, n, n, half, l, r);
    const double th494 = hann_db(l + half, 16384, 493.88);
    CHECK(th494 - off494 > 12.0, "+3rd adds B3: 494 Hz %.1f dB (off %.1f)", th494, off494);
    p.harmony = KAR_HARM_OFF;

    /* a C major chord in the song: its root under the lead (C3, at its 4th harmonic) */
    p.chord = 0;
    voc_feed(&p, 1, 205.0f, 0.3f, n, n, half, l, r);
    const double ch523 = hann_db(l + half, 16384, 523.25);
    CHECK(ch523 - off523 > 12.0, "chord root C3: 523 Hz %.1f dB (no chord %.1f)", ch523, off523);
    p.chord = -1;

    /* silent once the voice stops */
    voc_feed(&p, 1, 205.0f, 0.3f, half, n, 0, l, r);
    {
        float mx = 0;
        for (int i = n - 11025; i < n; i++) mx = fmaxf(mx, fmaxf(fabsf(l[i]), fabsf(r[i])));
        CHECK(mx < 1e-6f, "after the voice: %.2g", mx);
    }

    /* another preset: back to the voice, and the vocoder stops running */
    p.vocoder = 0; p.tune = 0.0f;
    voc_feed(&p, 0, 226.0f, 0.3f, n, n, 0, l, r);
    {
        const float f0 = pitch_of(l + half, 8192, SR, 80, 800);
        CHECK(g_v.voc_live == 0 && fabsf(f0 - 226.0f) < 1.5f, "vocoder off: live %d, voice at %.1f Hz", g_v.voc_live, f0);
    }

    /* loud, every option: finite and bounded */
    p.vocoder = 1; p.tune = 0.5f; p.polish = 1; p.echo = 1; p.reverb = 1; p.mic_gain_db = 24; p.harmony = KAR_HARM_OFF; p.formant = 1.0f; p.chord = 12;
    voc_feed(&p, 1, 150.0f, 0.9f, n, n, 0, l, r);
    {
        int bad = 0;
        float mx = 0;
        for (int i = 0; i < n; i++) { if (!isfinite(l[i]) || !isfinite(r[i])) bad++; mx = fmaxf(mx, fmaxf(fabsf(l[i]), fabsf(r[i]))); }
        CHECK(bad == 0 && mx < 16.0f, "vocoder full settings (a peak-14 input): %d non-finite, peak %.2f", bad, mx);
    }
    CHECK(g_rt_allocs == 0, "the vocoder allocated %d times", g_rt_allocs);
    free(l); free(r);
}

/* ================================================================ library */
static void spk_run(spk_t *s, float *l, float *r, int n)
{
    for (int i = 0; i < n; i += 128) spk_process(s, l + i, r + i, n - i < 128 ? n - i : 128);
}

static void test_speaker(void)
{
    printf("speaker mode\n");
    static spk_t s;
    const int n = 2 * 44100;
    float *l = malloc(sizeof(float) * n), *r = malloc(sizeof(float) * n);

    /* the shift: two tones (so nothing looks like feedback) come out 3 Hz higher, no image below */
    spk_init(&s, SR);
    spk_set(&s, 1);
    for (int i = 0; i < n; i++) l[i] = r[i] = 0.2f * sinf(2 * KAR_PI * 1000.0f * i / SR) + 0.2f * sinf(2 * KAR_PI * 1530.0f * i / SR);
    spk_run(&s, l, r, n);
    {
        const float *t = l + n / 2;
        double up = hann_db(t, n / 2, 1003), dn = hann_db(t, n / 2, 997), orig = hann_db(t, n / 2, 1000);
        double up2 = hann_db(r + n / 2, n / 2, 1533), dn2 = hann_db(r + n / 2, n / 2, 1527);
        CHECK(fabs(up - (-14.0)) < 1.0 && up - dn > 30.0 && up - orig > 20.0 && up2 - dn2 > 30.0,
              "shift +3 Hz: 1003 %.1f, 997 %.1f, 1000 %.1f dB; 1533 %.1f, 1527 %.1f", up, dn, orig, up2, dn2);
        CHECK(spk_notches(&s) == 0, "two tones: no notch (%d)", spk_notches(&s));
    }

    /* a voice (many harmonics, vibrato) sung loud never gets notched */
    spk_init(&s, SR);
    spk_set(&s, 1);
    {
        double ph = 0;
        for (int i = 0; i < n; i++) {
            double f0 = 330.0 * (1.0 + 0.01 * sin(2 * M_PI * 5.5 * i / SR));
            ph += 2 * M_PI * f0 / SR;
            float v = 0;
            for (int h = 1; h <= 12; h++) v += (float)(sin(h * ph) / h);
            l[i] = r[i] = 0.3f * v;
        }
    }
    spk_run(&s, l, r, n);
    CHECK(spk_notches(&s) == 0 && s.catches == 0, "voice: no notch (%d)", spk_notches(&s));

    /* a steady pure tone is feedback: notched within ~0.2 s, deeper while it stays */
    spk_init(&s, SR);
    spk_set(&s, 1);
    for (int i = 0; i < n; i++) l[i] = r[i] = 0.1f * sinf(2 * KAR_PI * 2000.0f * i / SR);
    spk_run(&s, l, r, 44100 / 5);
    CHECK(spk_notches(&s) == 1 && fabsf(s.notch[0].freq - 2000.0f) < 8.0f, "tone: notch at %.1f Hz after 0.2 s (%d)",
          s.notch[0].freq, spk_notches(&s));
    spk_run(&s, l + 44100 / 5, r + 44100 / 5, n - 44100 / 5);
    CHECK(s.notch[0].depth_db <= -18.0f && hann_db(l + n - 16384, 16384, 2003) < -20.0 - 15.0,
          "tone held: notch %.0f dB, out %.1f dB", s.notch[0].depth_db, hann_db(l + n - 16384, 16384, 2003));
    spk_set(&s, 0);
    spk_set(&s, 1);
    CHECK(spk_notches(&s) == 0, "back on: notches cleared");

    /* watch (speaker mode off): it listens, never touches the sound, and warns only for feedback */
    {
        static const float amp_db[] = { -26.0f, -20.0f };
        for (int a = 0; a < 2; a++) {                          /* a held pure "ooh": steady, not hot */
            spk_init(&s, SR);
            const float amp = powf(10.0f, amp_db[a] / 20.0f);
            for (int i = 0; i < n; i++) l[i] = r[i] = amp * sinf(2 * KAR_PI * 440.0f * i / SR);
            for (int i = 0; i < n; i += 128) spk_watch(&s, l + i, r + i, n - i < 128 ? n - i : 128);
            CHECK(s.warns == 0, "watch: a steady tone at %.0f dBFS is no warning (%u)", amp_db[a], s.warns);
        }
        spk_init(&s, SR);                                      /* a loud voice (harmonics, vibrato) */
        {
            double ph = 0;
            for (int i = 0; i < n; i++) {
                double f0 = 330.0 * (1.0 + 0.01 * sin(2 * M_PI * 5.5 * i / SR));
                ph += 2 * M_PI * f0 / SR;
                float v = 0;
                for (int h = 1; h <= 12; h++) v += (float)(sin(h * ph) / h);
                l[i] = r[i] = 0.3f * v;
            }
        }
        for (int i = 0; i < n; i += 128) spk_watch(&s, l + i, r + i, n - i < 128 ? n - i : 128);
        CHECK(s.warns == 0, "watch: a loud voice is no warning (%u)", s.warns);

        spk_init(&s, SR);                                      /* a tone that grows 30 dB in 1.5 s: feedback */
        for (int i = 0; i < n; i++) {
            const float g = powf(10.0f, (-45.0f + 30.0f * fminf(1.0f, (float)i / (1.5f * SR))) / 20.0f);
            l[i] = r[i] = g * sinf(2 * KAR_PI * 1700.0f * i / SR);
        }
        for (int i = 0; i < n; i += 128) spk_watch(&s, l + i, r + i, n - i < 128 ? n - i : 128);
        CHECK(s.warns == 1, "watch: a growing tone warns, once (%u)", s.warns);

        spk_init(&s, SR);                                      /* already screaming: hot and steady */
        for (int i = 0; i < n; i++) l[i] = r[i] = 0.4f * sinf(2 * KAR_PI * 1700.0f * i / SR);
        for (int i = 0; i < n; i += 128) spk_watch(&s, l + i, r + i, n - i < 128 ? n - i : 128);
        CHECK(s.warns == 1, "watch: a hot steady tone warns (%u)", s.warns);
        const float keep = l[1000];
        spk_watch(&s, l, r, 128);
        CHECK(l[1000] == keep && s.notch[0].freq == 0.0f && s.catches == 0, "watch: sound and notches untouched");
        spk_set(&s, 1);
        spk_set(&s, 0);
        CHECK(s.w_n == 0, "watch: restarts after speaker mode was on");
    }
    for (int w = 0; w < 4; w++) {            /* a low voice's "ee" is nearly all 2nd harmonic: told by the sung pitch */
        enum { n = 44100 };
        static float l[n], r[n];
        spk_init(&s, SR);
        spk_set(&s, w & 1);
        s.voice_hz = w & 2 ? 147.0f : 220.0f;                                /* 440 is its 2nd harmonic; 330 is 2.2 x */
        for (int i = 0; i < n; i++) l[i] = r[i] = 0.4f * sinf(2.0f * (float)M_PI * 440.0f * (float)i / SR);
        if (w & 2) for (int i = 0; i < n; i++) l[i] = r[i] = 0.4f * sinf(2.0f * (float)M_PI * 330.0f * (float)i / SR);
        for (int i = 0; i + 128 <= n; i += 128) { if (s.on) spk_process(&s, l + i, r + i, 128); else spk_watch(&s, l + i, r + i, 128); }
        const unsigned heard = s.on ? s.catches : s.warns;
        CHECK(w & 2 ? heard > 0 : heard == 0, "speaker mode %s: a lone tone at %s the sung pitch (%u)", w & 1 ? "on" : "off", w & 2 ? "2.2 x" : "2 x", heard);
    }

    /* the gate: room noise drops 18 dB, singing passes */
    spk_init(&s, SR);
    spk_set(&s, 1);
    for (int i = 0; i < n; i++) l[i] = (i < n / 2 ? 0.0003f : 0.05f) * sinf(2 * KAR_PI * 300.0f * i / SR);
    for (int i = 0; i < n; i += 128) spk_gate(&s, l + i, n - i < 128 ? n - i : 128, 1.0f);
    {
        double q = 20 * log10(rms(l + n / 4, n / 4) / (0.0003 / sqrt(2)));
        double v = 20 * log10(rms(l + 3 * n / 4, n / 4) / (0.05 / sqrt(2)));
        CHECK(q < -16.0 && fabs(v) < 0.5, "gate: noise %.1f dB, voice %.1f dB", q, v);
    }

    /* a room that howls: a 10 ms trip back to the mic, loop gain 1.4 at a 1.7 kHz resonance */
    for (int on = 0; on < 2; on++) {
        spk_init(&s, SR);
        spk_set(&s, on);
        kar_biquad room;
        memset(&room, 0, sizeof(room));
        kar_bq_peak(&room, 1700.0f, 8.0f, 12.0f, SR);
        enum { D = 441, LEN = 2757 * 128 };          /* ~8 s, whole blocks */
        float *out = calloc(LEN, sizeof(float));
        float mic[128], bl[128], br[128];
        uint32_t rng = 1;
        for (int t = 0; t < LEN; t += 128) {
            for (int j = 0; j < 128; j++) {
                rng = rng * 1664525u + 1013904223u;
                const float noise = ((float)(rng >> 9) / 8388608.0f - 1.0f) * (t < 44100 ? 0.01f : 0.001f);
                mic[j] = noise + 0.35f * kar_bq_run(&room, t + j >= D ? out[t + j - D] : 0.0f);
            }
            if (on) spk_gate(&s, mic, 128, 1.0f);
            memcpy(bl, mic, sizeof(bl));
            memcpy(br, mic, sizeof(br));
            if (on) spk_process(&s, bl, br, 128);
            else spk_watch(&s, bl, br, 128);
            for (int j = 0; j < 128; j++) out[t + j] = tanhf(bl[j]);    /* the speaker clips */
        }
        const double end = 20 * log10(rms(out + LEN - 44100, 44100) + 1e-9);
        if (!on) CHECK(end > -10.0 && s.warns >= 1 && s.warns <= 2, "speaker mode off: the room howls (%.1f dBFS) and the watch says so (%u)", end, s.warns);
        else CHECK(end < -40.0 && s.catches > 0 && s.warns == 0, "speaker mode on: quiet (%.1f dBFS, %u catches, %d notches)",
                   end, s.catches, spk_notches(&s));
        printf("  room loop, speaker %s: last second %.1f dBFS, %d notches\n", on ? "on " : "off", end, spk_notches(&s));
        free(out);
    }
    free(l);
    free(r);
}

static void test_library(void)
{
    printf("library\n");
    {   /* the order: by artist, whatever disc it came from; and going by the letter */
        static const char *const n[][2] = { { "VSPH01-101 - 10CC - I'm Not in Love", "10CC - I'm Not in Love" }, { "SF001 - Cher - Believe", "Cher - Believe" },
            { "VSPH10-811 - The Weeknd - Starboy", "Weeknd - Starboy" }, { "UB40 - Kingston Town", "UB40 - Kingston Town" }, { "ABBA - SOS", "ABBA - SOS" },
            { "KSF 12 - The Who - My - Way", "Who - My - Way" }, { "The", "The" }, { "", "" }, { "AC1", "AC1" }, { "Them - Gloria", "Them - Gloria" } };
        for (size_t i = 0; i < sizeof(n) / sizeof(n[0]); i++) CHECK(!strcmp(kar_sort_name(n[i][0]), n[i][1]), "'%s' sorts by '%s'", n[i][0], kar_sort_name(n[i][0]));
        mkdir_p("build/order");
        static const char *const f[] = { "VSPH10-811 - The Weeknd - Starboy", "VSPH04-611 - Michael Jackson - Thriller", "VSPH01-608 - Michael Jackson - Man in the Mirror",
                                         "VSPH03-501 - Jacksons - Can You Feel It", "99 Red", "VSPH10-419 - Kinks - Sunny Afternoon" };
        char p[200];
        for (int i = 0; i < 6; i++) { snprintf(p, sizeof(p), "build/order/%s.zip", f[i]); FILE *z = fopen(p, "wb"); if (z) fclose(z); }
        const char *od[] = { "build/order" };
        kar_library *l = kar_library_scan(od, 1);
        static const int want[] = { 4, 3, 5, 2, 1, 0 };
        CHECK(l && l->count == 6, "6 files (%d)", l ? l->count : -1);
        for (int i = 0; l && l->count == 6 && i < 6; i++) CHECK(!strcmp(l->e[i].name, f[want[i]]), "%d is %s", i, l->e[i].name);
        if (l && l->count == 6) {
            int at[7] = { 0 };
            for (int i = 1; i < 7; i++) at[i] = kar_letter_jump(l, at[i - 1], 1);
            CHECK(at[1] == 1 && at[2] == 2 && at[3] == 3 && at[4] == 5 && at[5] == 5, "forward: %d %d %d %d %d", at[1], at[2], at[3], at[4], at[5]);
            CHECK(kar_letter_jump(l, 4, -1) == 3 && kar_letter_jump(l, 3, -1) == 2 && kar_letter_jump(l, 0, -1) == 0 && kar_letter_jump(l, 5, -1) == 3 && kar_letter_jump(l, 9, 1) == 9, "and back");
        }
        kar_library_free(l);
    }
    const char *dirs[] = { "tests/fixtures/songs", "tests/fixtures/does-not-exist" };
    kar_library *lib = kar_library_scan(dirs, 2);
    CHECK(lib && lib->count == 2, "found %d songs (want 2)", lib ? lib->count : -1);
    if (!lib || lib->count != 2) { kar_library_free(lib); return; }
    CHECK(strcmp(lib->e[0].name, "Loose Test - Pair") == 0, "first is '%s'", lib->e[0].name);
    CHECK(strcmp(lib->e[1].name, "Tone Test - Sine 440") == 0, "second is '%s'", lib->e[1].name);
    CHECK(lib->e[0].kind == KAR_KIND_LOOSE && kar_has_ext(lib->e[0].cdg_path, ".cdg"), "loose pair with its .CDG");
    CHECK(lib->e[1].kind == KAR_KIND_ZIP, "zip entry");
    CHECK(lib->skipped_mp3 == 1, "skipped %d .mp3 without a .cdg (want 1)", lib->skipped_mp3);
    uint8_t *mp3, *cdg;
    size_t ml, cl;
    char err[80];
    CHECK(kar_song_files(&lib->e[1], &mp3, &ml, &cdg, &cl, err, sizeof(err)) == 0, "zip unpack: %s", err);
    CHECK(cl == 600 * 24, "zip .cdg is %zu bytes (want %d)", cl, 600 * 24);
    CHECK(ml > 1000 && mp3[0] != 0, "zip .mp3 %zu bytes", ml);
    free(mp3); free(cdg);
    CHECK(kar_song_files(&lib->e[0], &mp3, &ml, &cdg, &cl, err, sizeof(err)) == 0, "loose read: %s", err);
    CHECK(cl == 300 * 24, "loose .cdg %zu bytes", cl);
    free(mp3); free(cdg);
    kar_entry bad = lib->e[1];
    snprintf(bad.path, sizeof(bad.path), "tests/fixtures/songs/Orphan.mp3");
    CHECK(kar_song_files(&bad, &mp3, &ml, &cdg, &cl, err, sizeof(err)) != 0 && strlen(err) > 0, "an mp3 is not a zip");
    kar_library_free(lib);
}

/* ================================================================ engine */
static int status_field(kar_t *k, int field, char *out, int outlen)
{
    char b[256];
    if (rt_get(k, "status", b, sizeof(b)) < 0) return -1;
    char *p = b;
    for (int i = 0; i < field; i++) { p = strchr(p, '|'); if (!p) return -1; p++; }
    char *e = strchr(p, '|');
    int n = e ? (int)(e - p) : (int)strlen(p);
    if (n >= outlen) n = outlen - 1;
    memcpy(out, p, (size_t)n);
    out[n] = '\0';
    return 0;
}

static float status_f(kar_t *k, int field) { char b[64]; return status_field(k, field, b, sizeof(b)) ? -1.0f : (float)atof(b); }

#ifdef _WIN32
#include <direct.h>
static void mkdir_p(const char *d) { _mkdir(d); }
#else
#include <sys/stat.h>
static void mkdir_p(const char *d) { mkdir(d, 0755); }
#endif
static void copy_file(const char *from, const char *to)
{
    FILE *a = fopen(from, "rb"), *b = fopen(to, "wb");
    char buf[4096];
    size_t n;
    while (a && b && (n = fread(buf, 1, sizeof(buf), a)) > 0) fwrite(buf, 1, n, b);
    if (a) fclose(a);
    if (b) fclose(b);
}

static char state_probe[4096];

/* ---------------------------------------------------------------- key shifter */
/* a pure tone's frequency from its interpolated zero crossings (upward) */
static double zc_freq(const int16_t *x, int stride, int n)
{
    double first = -1.0, last = -1.0;
    int c = 0;
    for (int i = 1; i < n; i++) {
        const double a = x[(i - 1) * stride], b = x[i * stride];
        if (a < 0.0 && b >= 0.0) {
            const double t = (i - 1) + a / (a - b);
            if (first < 0.0) first = t;
            last = t;
            c++;
        }
    }
    return c > 1 ? (c - 1) * (double)SR / (last - first) : 0.0;
}

static double rms16(const int16_t *x, int stride, int n)
{
    double s = 0.0;
    for (int i = 0; i < n; i++) s += (double)x[i * stride] * x[i * stride];
    return sqrt(s / (n > 0 ? n : 1)) / 32768.0;
}

static void test_shift(void)
{
    const int len = 4 * 44100;
    int16_t *src = malloc((size_t)len * 2 * sizeof(int16_t)), *out = malloc((size_t)len * 2 * sizeof(int16_t));
    ksh_t *sh = ksh_new();
    CHECK(src && out && sh, "shifter made");
    if (!src || !out || !sh) { free(src); free(out); ksh_free(sh); return; }

    /* a tone in each channel lands a whole number of semitones away, at the same level */
    static const int sts[] = { 1, 2, -3, 6, -6 };
    for (int i = 0; i < len; i++) {
        src[2 * i] = (int16_t)(0.5 * 32767.0 * sin(2.0 * M_PI * 440.0 * i / SR));
        src[2 * i + 1] = (int16_t)(0.25 * 32767.0 * sin(2.0 * M_PI * 261.63 * i / SR));
    }
    for (size_t q = 0; q < sizeof(sts) / sizeof(sts[0]); q++) {
        ksh_start(sh, sts[q], 0);
        const int got = ksh_render(sh, src, (uint32_t)len, (uint32_t)len, out, len);
        const double r = pow(2.0, sts[q] / 12.0);
        const int a = 44100, n = 2 * 44100;                   /* the middle: a steady tone */
        const double fl = zc_freq(out + 2 * a, 2, n), fr = zc_freq(out + 2 * a + 1, 2, n);
        const double gl = 20.0 * log10(rms16(out + 2 * a, 2, n) / (0.5 / sqrt(2.0)));
        const double gr = 20.0 * log10(rms16(out + 2 * a + 1, 2, n) / (0.25 / sqrt(2.0)));
        CHECK(got == len && fabs(fl / (440.0 * r) - 1.0) < 0.001 && fabs(fr / (261.63 * r) - 1.0) < 0.001 &&
              fabs(gl) < 1.0 && fabs(gr) < 1.0,
              "shift %+d: %.2f / %.2f Hz (want %.2f / %.2f), level %+.2f / %+.2f dB, %d frames",
              sts[q], fl, fr, 440.0 * r, 261.63 * r, gl, gr, got);
    }

    /* starting partway: full level from the first frame (no fade in) */
    ksh_start(sh, 3, 100000);
    CHECK(ksh_pos(sh) == 100000 && ksh_shift(sh) == 3, "starts where asked");
    int got = ksh_render(sh, src, (uint32_t)len, (uint32_t)len, out, 44100);
    const double head = rms16(out, 2, 256), body = rms16(out + 2 * 20000, 2, 4096);
    CHECK(got == 44100 && fabs(20.0 * log10(head / body)) < 1.0, "a start partway is complete at once (%.2f dB)", 20.0 * log10(head / body));

    /* in step with the song: a burst's energy stays where it was */
    memset(src, 0, (size_t)len * 2 * sizeof(int16_t));
    const int c0 = 2 * 44100, bw = 2205;                      /* 100 ms burst centred at 2 s */
    for (int i = -bw; i < bw; i++) {
        const double e = 0.5 + 0.5 * cos(M_PI * i / bw);
        src[2 * (c0 + i)] = src[2 * (c0 + i) + 1] = (int16_t)(0.5 * 32767.0 * e * sin(2.0 * M_PI * 700.0 * i / SR));
    }
    for (int q = 0; q < 2; q++) {
        const int st = q ? -5 : 5;
        ksh_start(sh, st, 0);
        got = ksh_render(sh, src, (uint32_t)len, (uint32_t)len, out, len);
        double sw = 0.0, s = 0.0;
        for (int i = 0; i < got; i++) { const double v = (double)out[2 * i] * out[2 * i]; sw += v * i; s += v; }
        const double ms = (sw / (s > 0.0 ? s : 1.0) - c0) * 1000.0 / SR;
        CHECK(fabs(ms) < 5.0, "shift %+d keeps time: the burst %+.2f ms off", st, ms);
    }

    /* the stereo image stays: left alone stays left */
    for (int i = 0; i < len; i++) { src[2 * i] = (int16_t)(0.5 * 32767.0 * sin(2.0 * M_PI * 330.0 * i / SR)); src[2 * i + 1] = 0; }
    ksh_start(sh, -2, 0);
    got = ksh_render(sh, src, (uint32_t)len, (uint32_t)len, out, len);
    const double lft = rms16(out + 2 * 44100, 2, 88200), rgt = rms16(out + 2 * 44100 + 1, 2, 88200);
    CHECK(got == len && 20.0 * log10(rgt / lft + 1e-12) < -60.0, "left stays left (%.1f dB in the right)", 20.0 * log10(rgt / lft + 1e-12));

    /* waits for the decoder, and gives the same frames as all at once */
    for (int i = 0; i < len; i++) {
        const double t = i / SR;
        src[2 * i] = (int16_t)(8000.0 * sin(2.0 * M_PI * 196.0 * t) + 5000.0 * sin(2.0 * M_PI * 1234.5 * t * (1.0 + 0.1 * t)));
        src[2 * i + 1] = (int16_t)(6000.0 * sin(2.0 * M_PI * 523.25 * t));
    }
    int16_t *ref = malloc((size_t)len * 2 * sizeof(int16_t));
    if (ref) {
        ksh_start(sh, 4, 0);
        const int all = ksh_render(sh, src, (uint32_t)len, (uint32_t)len, ref, len);
        ksh_start(sh, 4, 0);
        int done = 0, waits = 0, over = 0;
        for (uint32_t avail = 4410; done < len; avail += 4410) {
            const uint32_t av = avail < (uint32_t)len ? avail : (uint32_t)len;
            const int w = ksh_render(sh, src, av, av >= (uint32_t)len ? (uint32_t)len : UINT32_MAX, out + 2 * done, len - done);
            if (w < len - done) waits++;
            done += w;
            if ((uint32_t)done > av) over++;                  /* never ahead of what was decoded */
            if (av >= (uint32_t)len && w == 0) break;
        }
        CHECK(all == len && done == len && waits > 10 && !over && !memcmp(ref, out, (size_t)len * 2 * sizeof(int16_t)),
              "waits for the song to decode and gives the same frames (%d waits, %d ahead)", waits, over);
        free(ref);
    }

    /* drum hits stay sharp: little of a hit leaks into the 30 ms before it */
    {
        const int period = 22050;
        uint32_t rnd = 1;
        for (int i = 0; i < len; i++) {
            const int ph = i % period;
            double v = 0.0;
            if (ph < 8000) { rnd = rnd * 1664525u + 1013904223u; v = ((double)(rnd >> 9) / 4194304.0 - 1.0) * exp(-ph / 1500.0); }
            src[2 * i] = src[2 * i + 1] = (int16_t)(v * 16000.0);
        }
        ksh_start(sh, 3, 0);
        got = ksh_render(sh, src, (uint32_t)len, (uint32_t)len, out, len);
        double pre = 0.0, post = 0.0;
        for (int h = 2; h < 7; h++) {
            const int c = h * period;
            for (int i = c - 1323; i < c - 88; i++) pre += (double)out[2 * i] * out[2 * i];
            for (int i = c; i < c + 1323; i++) post += (double)out[2 * i] * out[2 * i];
        }
        const double db = 10.0 * log10(post / (pre > 0.0 ? pre : 1e-9));
        CHECK(got == len && db > 18.0, "a hit shifted +3 stays sharp: the 30 ms before it %.1f dB down", db);
    }

    /* shifting up doesn't fold the top down */
    for (int i = 0; i < len; i++) src[2 * i] = src[2 * i + 1] = (int16_t)(0.5 * 32767.0 * sin(2.0 * M_PI * 19000.0 * i / SR));
    ksh_start(sh, 6, 0);
    got = ksh_render(sh, src, (uint32_t)len, (uint32_t)len, out, len);
    const double al = 20.0 * log10(rms16(out + 2 * 44100, 2, 88200) / (0.5 / sqrt(2.0)) + 1e-12);
    CHECK(got == len && al < -50.0, "19 kHz shifted up 6 doesn't alias (%.1f dB)", al);

    ksh_free(sh);
    free(src);
    free(out);
}

static void test_engine(void)
{
    printf("engine\n");
    kar_t *k = kar_create("tests/fixtures", NULL, 0);
    CHECK(k != NULL, "create");
    if (!k) return;
    drain(k);
    char b[1024];
    CHECK(rt_get(k, "song_count", b, sizeof(b)) > 0 && atoi(b) == 2, "song_count %s", b);
    CHECK(rt_get(k, "song:1", b, sizeof(b)) > 0 && strcmp(b, "Tone Test - Sine 440") == 0, "song:1 = %s", b);
    CHECK(rt_get(k, "module_id", b, sizeof(b)) > 0 && strcmp(b, "tinykaraoke") == 0, "module_id");
    CHECK(rt_get(k, "song:9", b, sizeof(b)) < 0, "out of range song");

    /* load the 48 kHz mono tone with autoplay */
    CHECK(rt_set(k, "play_song", "1") == 0, "play_song");
    drain(k);
    int16_t out[2 * 128];
    static float L[44100];
    int frames = 0;
    for (int blk = 0; blk < 344; blk++) {                   /* ~1 s */
        rt_render(k, NULL, out, 128);
        for (int i = 0; i < 128; i++) L[frames + i] = out[2 * i] / 32768.0f;
        frames += 128;
    }
    float dur = status_f(k, 3), pos = status_f(k, 2);
    CHECK(fabsf(dur - 2.0f) < 0.08f, "duration %.3f s (want ~2.0; mp3 padding allowed)", dur);
    CHECK(fabsf(pos - frames / SR) < 0.002f, "position %.4f after %d frames", pos, frames);
    CHECK(status_f(k, 1) == 1.0f, "playing");
    float p = pitch_of(L + 22050, 8192, SR, 200, 1000);
    CHECK(fabsf(p - 440.0f) < 1.5f, "track plays at %.2f Hz (want 440 after 48k->44.1k)", p);
    double lv = rms(L + 22050, 8192) * sqrt(2.0);
    CHECK(fabs(lv - 0.5) < 0.05, "track level %.3f (want ~0.5)", lv);

    /* pause: fades to silence, position holds */
    rt_set(k, "transport", "pause");
    for (int blk = 0; blk < 10; blk++) rt_render(k, NULL, out, 128);
    float hold = status_f(k, 2);
    for (int blk = 0; blk < 10; blk++) rt_render(k, NULL, out, 128);
    int quiet = 1;
    for (int i = 0; i < 256; i++) if (abs(out[i]) > 2) quiet = 0;
    CHECK(quiet, "paused output is silent");
    CHECK(status_f(k, 2) == hold, "paused position holds");

    /* seek, restart, stop */
    rt_set(k, "seek", "1.5");
    CHECK(fabsf(status_f(k, 2) - 1.5f) < 0.001f, "seek to 1.5 s");
    rt_set(k, "transport", "restart");
    rt_render(k, NULL, out, 128);
    CHECK(fabsf(status_f(k, 2) - 128 / SR) < 0.001f, "restart plays from 0");
    rt_set(k, "transport", "stop");
    for (int blk = 0; blk < 10; blk++) rt_render(k, NULL, out, 128);
    CHECK(status_f(k, 2) == 0.0f && status_f(k, 1) == 0.0f, "stop rewinds");

    /* play to the end */
    rt_set(k, "transport", "play");
    for (int blk = 0; blk < 800; blk++) rt_render(k, NULL, out, 128);
    CHECK(status_f(k, 8) == 1.0f && status_f(k, 1) == 0.0f, "ended and stopped at the end");

    /* load another song: the old one is freed once the audio thread has moved on */
    rt_set(k, "cue", "0");
    drain(k);
    CHECK(kar_debug_retired(k) >= 1, "old song waits for the audio thread");
    rt_render(k, NULL, out, 128);
    drain(k);
    CHECK(kar_debug_retired(k) == 0, "old song freed after a render (%d left)", kar_debug_retired(k));
    CHECK(status_f(k, 1) == 0.0f, "cue doesn't play");
    CHECK(status_f(k, 6) == 0.0f, "current song index 0");
    rt_set(k, "transport", "play");
    for (int blk = 0; blk < 200; blk++) {
        rt_render(k, NULL, out, 128);
        for (int i = 0; i < 128; i++) L[blk * 128 + i] = out[2 * i] / 32768.0f;
    }
    p = pitch_of(L + 8000, 8192, SR, 600, 2000);
    CHECK(fabsf(p - 1000.0f) < 2.0f, "loose pair left channel %.1f Hz (want 1000)", p);

    /* mix: 0 = track only, 1 = mic only */
    rt_set(k, "mix", "100");
    rt_set(k, "transport", "restart");
    for (int blk = 0; blk < 300; blk++) rt_render(k, NULL, out, 128);   /* the 20 ms gain glide settles */
    quiet = 1;
    for (int i = 0; i < 256; i++) if (abs(out[i]) > 4) quiet = 0;
    CHECK(quiet, "mix 100%% (mic only) mutes the track");
    rt_set(k, "mix", "50");

    /* mic through the chain: a tone on the input comes out */
    {
        int16_t mic[2 * 128];
        rt_set(k, "transport", "pause");
        rt_set(k, "preset", "Classic Pub K");
        double e = 0;
        for (int blk = 0; blk < 100; blk++) {
            for (int i = 0; i < 128; i++) mic[2 * i] = mic[2 * i + 1] = (int16_t)(8000 * sinf(2 * (float)M_PI * 300 * (blk * 128 + i) / SR));
            rt_render(k, mic, out, 128);
            if (blk > 50) for (int i = 0; i < 256; i++) e += (double)out[i] * out[i];
        }
        CHECK(e > 1e6, "mic reaches the output (energy %.0f)", e);
        rt_set(k, "mic_mute", "1");
        for (int blk = 0; blk < 200; blk++) {
            for (int i = 0; i < 128; i++) mic[2 * i] = mic[2 * i + 1] = (int16_t)(8000 * sinf(2 * (float)M_PI * 300 * (blk * 128 + i) / SR));
            rt_render(k, mic, out, 128);
        }
        quiet = 1;
        for (int i = 0; i < 256; i++) if (abs(out[i]) > 2) quiet = 0;
        CHECK(quiet, "Mute Mic silences the vocal (tails included, after 0.6 s)");
        rt_set(k, "mic_mute", "0");
    }

    /* params and state round trip */
    CHECK(rt_set(k, "preset", "Arena Ballad") == 0, "preset by name");
    CHECK(rt_get(k, "reverb", b, sizeof(b)) > 0 && atoi(b) == 70, "preset sets Reverb 70 (%s)", b);
    CHECK(rt_set(k, "key", "-3") == 0 && rt_set(k, "harmony", "+3rd") == 0 && rt_set(k, "tune", "64") == 0, "set");
    CHECK(rt_set(k, "vkey", "G") == 0 && rt_set(k, "vscale", "Minor") == 0, "key/scale");
    CHECK(rt_set(k, "key", "99") == 0 && rt_get(k, "key", b, sizeof(b)) > 0 && atoi(b) == 6, "key clamps to +6");
    rt_set(k, "key", "-3");
    CHECK(rt_set(k, "harmony", "nope") < 0 && rt_set(k, "bogus", "1") < 0, "rejects bad values");
    /* the Formant knob: -100..100, its own param; a saved "Formant -/+" Harmony becomes Harmony Off + the knob */
    CHECK(rt_set(k, "formant", "-35") == 0 && rt_get(k, "formant", b, sizeof(b)) > 0 && !strcmp(b, "-35"), "formant -35 (%s)", b);
    CHECK(rt_set(k, "formant", "180") == 0 && rt_get(k, "formant", b, sizeof(b)) > 0 && !strcmp(b, "100"), "formant clamps to 100 (%s)", b);
    CHECK(rt_set(k, "formant", "x") < 0, "formant rejects a non-number");
    CHECK(rt_set(k, "harmony", "Formant -") == 0 && rt_get(k, "formant", b, sizeof(b)) > 0 && !strcmp(b, "-100"), "old Harmony 'Formant -' sets the knob to -100 (%s)", b);
    CHECK(rt_get(k, "harmony", b, sizeof(b)) > 0 && !strcmp(b, "Off"), "... and Harmony Off (%s)", b);
    CHECK(rt_set(k, "preset", "Monster/Chipmunk") == 0 && rt_get(k, "formant", b, sizeof(b)) > 0 && !strcmp(b, "-100"), "Monster/Chipmunk starts at Formant -100 (%s)", b);
    CHECK(rt_set(k, "formant", "60") == 0 && rt_set(k, "reset", "formant") == 0 && rt_get(k, "formant", b, sizeof(b)) > 0 && !strcmp(b, "-100"),
          "reset puts Formant back to the preset's (%s)", b);
    rt_set(k, "preset", "Arena Ballad");
    rt_set(k, "key", "-3"); rt_set(k, "harmony", "+3rd"); rt_set(k, "tune", "64");
    CHECK(rt_set(k, "formant", "-35") == 0 && rt_get(k, "formant", b, sizeof(b)) > 0 && !strcmp(b, "-35"), "formant -35 again, for the round trip");
    {
        kar_t *m = kar_create("build", NULL, 0);                    /* writes build/debug-capture.* */
        remove("build/debug-capture.wav");
        CHECK(m && rt_set(m, "mic_test", "1") == 0, "mic test starts");
        CHECK(m && rt_set(m, "mic_test", "1") != 0, "mic test already running");
        int16_t mi[256], o[256];
        for (int i = 0; i < 256; i++) mi[i] = (int16_t)(i * 50);
        for (int b = 0; m && b < 6 * 44100 / 128 + 2; b++) kar_render(m, mi, o, 128);
        for (int i = 0; m && i < 4; i++) kar_worker_step(m);
        FILE *f = fopen("build/debug-capture.wav", "rb");
        long size = 0;
        if (f) { fseek(f, 0, SEEK_END); size = ftell(f); fclose(f); }
        CHECK(size == 44 + 6L * 44100 * 8, "mic test wav size %ld", size);
        CHECK(m && rt_set(m, "mic_test", "1") == 0, "mic test can run again");
        kar_destroy(m);
    }
    {
        /* a rescan that adds a song ahead of the loaded one keeps the highlight on the loaded one */
        remove("build/rescan/songs/zz.mp3"); remove("build/rescan/songs/zz.cdg");
        remove("build/rescan/songs/aa.mp3"); remove("build/rescan/songs/aa.cdg");
        mkdir_p("build/rescan"); mkdir_p("build/rescan/songs");
        const char *src = "tests/fixtures/songs/Loose Test - Pair";
        char from[256];
        snprintf(from, sizeof(from), "%s.mp3", src); copy_file(from, "build/rescan/songs/zz.mp3");
        snprintf(from, sizeof(from), "%s.CDG", src); copy_file(from, "build/rescan/songs/zz.cdg");
        kar_t *r = kar_create("build/rescan", NULL, 0);
        int16_t o[256];
        char b[2048];
        for (int i = 0; i < 20; i++) { kar_worker_step(r); kar_render(r, NULL, o, 128); }
        CHECK(rt_set(r, "play_song", "0") == 0, "load for rescan");
        for (int i = 0; i < 200; i++) { kar_worker_step(r); kar_render(r, NULL, o, 128); }
        snprintf(from, sizeof(from), "%s.mp3", src); copy_file(from, "build/rescan/songs/aa.mp3");
        snprintf(from, sizeof(from), "%s.CDG", src); copy_file(from, "build/rescan/songs/aa.cdg");
        rt_set(r, "rescan", "1");
        for (int i = 0; i < 200; i++) { kar_worker_step(r); kar_render(r, NULL, o, 128); }
        CHECK(rt_get(r, "state", b, sizeof(b)) > 0 && strstr(b, "\"song\":\"1\",\"songs\":\"2\""), "index follows the song: %s", b);
        /* delete: the name has to match; both files of a loose pair go */
        CHECK(rt_set(r, "delete_song", "0|zz") != 0 && rt_set(r, "delete_song", "7|aa") != 0 &&
              rt_set(r, "delete_song", "0") != 0, "delete refuses a mismatch");
        CHECK(rt_set(r, "delete_song", "0|aa") == 0, "delete aa");
        for (int i = 0; i < 50; i++) { kar_worker_step(r); kar_render(r, NULL, o, 128); }
        FILE *gone = fopen("build/rescan/songs/aa.mp3", "rb"), *gone2 = fopen("build/rescan/songs/aa.cdg", "rb");
        FILE *kept = fopen("build/rescan/songs/zz.mp3", "rb");
        CHECK(!gone && !gone2 && kept, "only aa's two files are deleted");
        if (gone) fclose(gone);
        if (gone2) fclose(gone2);
        if (kept) fclose(kept);
        CHECK(rt_get(r, "state", b, sizeof(b)) > 0 && strstr(b, "\"song\":\"0\",\"songs\":\"1\""), "after delete: %s", b);
        kar_destroy(r);
    }
    {   /* speaker mode: toggles, runs on the audio thread, shows in state */
        char b[64];
        rt_set(k, "speaker", "0");                     /* the pure tones above passed for feedback: it was on */
        rt_render(k, NULL, out, 128);
        CHECK(rt_set(k, "speaker", "toggle") == 0 && rt_get(k, "speaker", b, sizeof(b)) > 0 && b[0] == '1', "speaker on (%s)", b);
        int16_t mic[256], o[256];
        for (int i = 0; i < 256; i++) mic[i] = (int16_t)(3000 * sin(i * 0.3));
        for (int i = 0; i < 40; i++) rt_render(k, mic, o, 128);
        CHECK(k != NULL && rt_get(k, "state", state_probe, sizeof(state_probe)) > 0 && strstr(state_probe, "\"speaker\":\"1\"") &&
              strstr(state_probe, "\"notches\":\"0\""),
              "state has speaker mode");
    }
    CHECK(rt_set(k, "blend", "0") == 0, "auto blend off (restored below: on by default)");
    char state[1024];
    CHECK(rt_get(k, "state", state, sizeof(state)) > 0, "state");
    kar_t *k2 = kar_create("tests/fixtures", NULL, 0);
    CHECK(rt_set(k2, "state", state) == 0, "restore state");
    const char *keys[] = { "key", "preset", "polish", "tune", "harmony", "formant", "echo", "reverb", "mix", "vkey", "vscale", "speaker", "blend" };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        char a1[64], a2[64];
        rt_get(k, keys[i], a1, sizeof(a1));
        rt_get(k2, keys[i], a2, sizeof(a2));
        CHECK(strcmp(a1, a2) == 0, "state round trip %s: %s vs %s", keys[i], a1, a2);
    }
    CHECK(rt_get(k, "state", state, 20) < 0, "state into a too-small buffer fails cleanly");
    {
        char big[4096], dg[96], esc[32];
        CHECK(rt_get(k, "state", big, sizeof(big)) > 0 && strstr(big, "\"list\":\"") && big[strlen(big) - 1] == '}',
              "state carries the song list: %s", big);
        CHECK(rt_get(k, "rui_poll", dg, sizeof(dg)) > 0 && strchr(dg, ':'), "rui_poll %s", dg);
        CHECK(kar_json_escape(esc, sizeof(esc), "a\"b\\c\n") == 8 && !strcmp(esc, "a\\\"b\\\\c "), "json escape: %s", esc);
        CHECK(kar_json_escape(esc, 3, "abcdef") < 0, "json escape overflow");
        CHECK(rt_set(k, "mic_clash", "8,2") == 0 && rt_set(k, "mic_clash", "nonsense") != 0, "mic_clash parsing");
        CHECK(rt_set(k, "clash_mute", "1") == 0, "clash_mute");
        CHECK(rt_get(k, "state", big, sizeof(big)) > 0 &&
              strstr(big, "\"clash\":\"8\",\"clashMuted\":\"2\",\"muteReq\":\"1\""), "clash in state: %s", big);
    }
    CHECK(rt_get(k, "meters", b, sizeof(b)) > 0 && strchr(b, '|'), "meters %s", b);
    kar_destroy(k2);

    CHECK(g_rt_allocs == 0, "audio-thread entry points allocated %d times", g_rt_allocs);
    kar_destroy(k);
}

/* the worker thread for real, with the audio thread running alongside */
/* the key shifter in the engine: the worker renders ahead, the audio thread switches without a gap */
static void test_shift_engine(void)
{
    kar_t *k = kar_create("tests/fixtures", NULL, 0);
    CHECK(k != NULL, "create");
    if (!k) return;
    drain(k);
    int16_t out[2 * 128];
    static float L[3 * 44100];
    const int allocs = g_rt_allocs;
    rt_set(k, "key", "2");
    rt_set(k, "play_song", "1");                           /* the 2 s 440 Hz tone, autoplay */
    drain(k);
    rt_render(k, NULL, out, 128);
    CHECK(status_f(k, 2) == 0.0f && status_f(k, 4) == 1.0f, "shifted, not ready yet: waits (pos %.3f, buffering %.0f)", status_f(k, 2), status_f(k, 4));
    drain(k);                                              /* the worker renders the shifted track */
    int n = 0, gaps = 0;
    for (int blk = 0; blk < 120; blk++) {
        rt_render(k, NULL, out, 128);
        for (int i = 0; i < 128; i++) L[n + i] = out[2 * i] / 32768.0f;
        if (status_f(k, 4) != 0.0f) gaps++;
        n += 128;
    }
    float p = pitch_of(L + 4096, 8192, SR, 200, 1000);
    CHECK(gaps == 0 && fabsf(p - 440.0f * powf(2.0f, 2.0f / 12.0f)) < 1.5f, "key +2: %.2f Hz (want %.2f), %d gaps", p, 440.0f * powf(2.0f, 2.0f / 12.0f), gaps);

    /* a key change while it plays: the old key carries on until the new one is there, then fades over */
    rt_set(k, "key", "-1");
    n = 0;
    float lo_db = 0.0f;
    double ref = 0.0;
    for (int blk = 0; blk < 150; blk++) {
        if (blk == 5) drain(k);                            /* the worker gets to it a few blocks later */
        const float before = status_f(k, 2);
        rt_render(k, NULL, out, 128);
        double e = 0.0;                                    /* the level over the last 512 frames */
        for (int i = 0; i < 128; i++) L[n + i] = out[2 * i] / 32768.0f;
        for (int i = n + 128 - 512; i < n + 128; i++) if (i >= 0) e += (double)L[i] * L[i];
        e = sqrt(e / 512.0);
        if (blk < 3) ref = blk == 2 ? e : 0.0;
        else if (ref > 0.0 && 20.0 * log10(e / ref + 1e-9) < lo_db) lo_db = (float)(20.0 * log10(e / ref + 1e-9));
        if (status_f(k, 4) != 0.0f || status_f(k, 2) <= before) gaps++;
        n += 128;
    }
    p = pitch_of(L + 8192, 8192, SR, 200, 1000);
    CHECK(gaps == 0 && lo_db > -4.0f && fabsf(p - 440.0f * powf(2.0f, -1.0f / 12.0f)) < 1.5f,
          "key +2 -> -1 while playing: %.2f Hz, %d gaps, quietest block %.1f dB", p, gaps, lo_db);

    /* a seek: waits for the shifted track there, rather than play the song's own key */
    rt_set(k, "seek", "0.25");
    rt_render(k, NULL, out, 128);
    CHECK(fabsf(status_f(k, 2) - 0.25f) < 0.001f && status_f(k, 4) == 1.0f, "after a seek: waits at %.3f", status_f(k, 2));
    drain(k);
    n = 0;
    gaps = 0;
    for (int blk = 0; blk < 120; blk++) {
        rt_render(k, NULL, out, 128);
        for (int i = 0; i < 128; i++) L[n + i] = out[2 * i] / 32768.0f;
        if (status_f(k, 4) != 0.0f) gaps++;
        n += 128;
    }
    p = pitch_of(L + 4096, 8192, SR, 200, 1000);
    CHECK(gaps == 0 && fabsf(p - 440.0f * powf(2.0f, -1.0f / 12.0f)) < 1.5f, "after the seek: %.2f Hz, %d gaps", p, gaps);

    /* back to the song's own key: at once, no worker needed */
    rt_set(k, "key", "0");
    n = 0;
    gaps = 0;
    for (int blk = 0; blk < 100; blk++) {
        rt_render(k, NULL, out, 128);
        for (int i = 0; i < 128; i++) L[n + i] = out[2 * i] / 32768.0f;
        if (status_f(k, 4) != 0.0f) gaps++;
        n += 128;
    }
    p = pitch_of(L + 4096, 8192, SR, 200, 1000);
    CHECK(gaps == 0 && fabsf(p - 440.0f) < 1.5f, "key 0: %.2f Hz at once, %d gaps", p, gaps);
    CHECK(g_rt_allocs == allocs, "no allocation on the audio thread while shifting (%d)", g_rt_allocs - allocs);
    kar_destroy(k);
}

static void test_threaded(void)
{
    printf("engine, threaded\n");
    kar_t *k = kar_create("tests/fixtures", NULL, 1);
    int16_t out[256];
    char b[64];
    int count = 0;
    for (int i = 0; i < 2000 && count != 2; i++) {
        rt_render(k, NULL, out, 128);
        if (rt_get(k, "song_count", b, sizeof(b)) > 0) count = atoi(b);
        if (count != 2) nap_ms(1);
    }
    CHECK(count == 2, "threaded scan found %d", count);
    for (int round = 0; round < 6; round++) {
        rt_set(k, "play_song", round & 1 ? "0" : "1");
        for (int i = 0; i < 300; i++) rt_render(k, NULL, out, 128);
    }
    /* the key shifter against a running worker: keys and seeks thrown at it, then it settles */
    rt_set(k, "play_song", "1");
    static const char *const ks[] = { "3", "-2", "5", "0", "-6", "1" };
    for (int round = 0; round < 12; round++) {
        rt_set(k, "key", ks[round % 6]);
        if (round % 3 == 2) rt_set(k, "seek", round & 1 ? "0.4" : "1.1");
        for (int i = 0; i < 40; i++) { rt_render(k, NULL, out, 128); if (i % 4 == 0) nap_ms(1); }
    }
    rt_set(k, "key", "3");
    rt_set(k, "seek", "0.2");
    static float tl[4096];
    int waits = 0, n = 0;
    for (int i = 0; i < 400; i++) {
        rt_render(k, NULL, out, 128);
        if (i % 3 == 0) nap_ms(1);
        if (i >= 200) {
            if (status_f(k, 4) != 0.0f) waits++;
            for (int j = 0; j < 128 && n < 4096; j++) tl[n++] = out[2 * j] / 32768.0f;
        }
    }
    const float tp = pitch_of(tl, 4096, SR, 200, 1000);
    CHECK(waits == 0 && fabsf(tp - 440.0f * powf(2.0f, 3.0f / 12.0f)) < 2.0f, "threaded shifting settles: %.2f Hz, %d waits", tp, waits);
    CHECK(g_rt_allocs == 0, "threaded: audio thread allocated %d times", g_rt_allocs);
    kar_destroy(k);
}

/* the real MP3+G songs from tools/ustar2mp3g.py, when present (not committed) */
/* ---------------------------------------------------------------- CD+G */
static void pk(uint8_t *p, int instr, const int *d, int nd)
{
    memset(p, 0, CDG_PACKET);
    p[0] = 9;
    p[1] = (uint8_t)instr;
    for (int i = 0; i < nd; i++) p[4 + i] = (uint8_t)d[i];
}

/* palette: 0 dark blue, 1 white, 2 yellow, 3 black (outline) */
static void pk_palette(uint8_t *p)
{
    const int rgb[4][3] = { { 1, 2, 7 }, { 15, 15, 15 }, { 15, 13, 0 }, { 0, 0, 0 } };
    int d[16] = { 0 };
    for (int i = 0; i < 4; i++) {
        d[2 * i] = (rgb[i][0] << 2) | (rgb[i][1] >> 2);
        d[2 * i + 1] = ((rgb[i][1] & 3) << 4) | rgb[i][2];
    }
    pk(p, 30, d, 16);
}

/* a solid 6x12 tile: colour c at (row, col), or XOR with x */
static void pk_tile(uint8_t *p, int xor_with, int c, int row, int col)
{
    int d[16] = { 0, c, row, col };
    if (xor_with) d[1] = xor_with;
    for (int i = 0; i < 12; i++) d[4 + i] = 63;
    pk(p, xor_with ? 38 : 6, d, 16);
}

/* the same with a letter's gaps: 4 pixels of ink, 2 clear */
static void pk_letter(uint8_t *p, int xor_with, int c, int row, int col)
{
    pk_tile(p, xor_with, c, row, col);
    for (int i = 0; i < 12; i++) p[8 + i] = 60;
}

/* a countdown dash: 4 rows of ink in the middle of the tile */
static void pk_dash(uint8_t *p, int xor_with, int c, int row, int col)
{
    pk_tile(p, xor_with, c, row, col);
    for (int i = 0; i < 12; i++) p[8 + i] = i >= 4 && i < 8 ? 62 : 0;
}

/* only words coloured in are sung: not the dashes or the bar some discs count a break down with */
static void test_cdg_words(void)
{
    printf("cd+g, words or a countdown\n");
    static cdg_t c;
    uint8_t p[CDG_PACKET];
    const int pre[2] = { 0, 0 };
    static const struct { void (*draw)(uint8_t *, int, int, int, int); int n, sung; const char *what; } t[] = {
        { pk_letter, 20, 1, "a line of words" }, { pk_letter, 2, 1, "one short word" },
        { pk_dash, 18, 0, "a row of dashes" }, { pk_tile, 30, 0, "a solid bar" },
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        cdg_reset(&c);
        pk_palette(p); cdg_packet(&c, p);
        pk(p, 1, pre, 2); cdg_packet(&c, p);
        for (int col = 0; col < t[i].n; col++) { t[i].draw(p, 0, 1, 2, 10 + col); cdg_packet(&c, p); }
        for (int col = 0; col < 20; col++) { pk_letter(p, 0, 1, 4, 10 + col); cdg_packet(&c, p); }     /* the next verse, under it */
        int sung = 0;
        for (int col = 0; col < t[i].n; col++) { t[i].draw(p, 1 ^ 2, 0, 2, 10 + col); cdg_packet(&c, p); sung += c.sing_pkt == c.pkt; }
        CHECK(c.wipe_pkt == c.pkt && sung == (t[i].sung ? t[i].n : 0), "%s: %d of %d recolours are words", t[i].what, sung, t[i].n);
    }
}

static void test_cdg(void)
{
    printf("cd+g\n");
    static cdg_t c;
    uint8_t p[CDG_PACKET];
    cdg_reset(&c);
    pk_palette(p); cdg_packet(&c, p);
    CHECK(c.pal[1] == 0xFFF && c.pal[2] == 0xFD0 && c.pal[0] == 0x127, "palette %03x %03x %03x", c.pal[0], c.pal[1], c.pal[2]);
    int pre[2] = { 0, 0 };
    pk(p, 1, pre, 2); cdg_packet(&c, p);
    CHECK(c.px[100][100] == 0 && c.ink[1] && c.ink[2] && !c.ink[3] && !c.ink[0], "memory preset, ink: white/yellow yes, black/bg no");
    int bd[1] = { 3 };
    pk(p, 2, bd, 1); cdg_packet(&c, p);
    CHECK(c.px[0][0] == 3 && c.px[CDG_H - 1][CDG_W - 1] == 3 && c.px[CDG_VIS_Y][CDG_VIS_X] == 0, "border preset");

    /* a bit pattern: bit 5 is the leftmost pixel */
    int td[16] = { 3, 1, 4, 10, 32, 1 };
    pk(p, 6, td, 16); cdg_packet(&c, p);
    CHECK(c.px[48][60] == 1 && c.px[48][61] == 3 && c.px[49][65] == 1 && c.px[49][64] == 3, "tile bits");

    /* draw white (not a wipe), then XOR white -> yellow (a wipe) */
    cdg_reset(&c);
    pk_palette(p); cdg_packet(&c, p);
    pk(p, 1, pre, 2); cdg_packet(&c, p);
    for (int col = 2; col < 40; col++) { pk_tile(p, 0, 1, 6, col); cdg_packet(&c, p); pk_tile(p, 0, 1, 7, col); cdg_packet(&c, p); }
    CHECK(c.wipe_pkt == 0 && c.hl == -1, "drawing text is not a wipe");
    for (int col = 2; col < 12; col++) { pk_tile(p, 1 ^ 2, 0, 6, col); cdg_packet(&c, p); pk_tile(p, 1 ^ 2, 0, 7, col); cdg_packet(&c, p); }
    CHECK(c.px[72][12] == 2 && c.hl == 2 && c.wipe_row_lo == 6 && c.wipe_row_hi == 7 && c.wipe_x == 71,
          "wipe: hl %d rows %d-%d x %d", c.hl, c.wipe_row_lo, c.wipe_row_hi, c.wipe_x);

    /* the window: the line (228 x 24 screen px) zoomed to fill the width, the sung part underlined */
    cdg_view v;
    uint8_t bits[CDG_OLED_ROW * CDG_OLED_H];
    cdg_view_reset(&v);
    CHECK(cdg_render_oled(&c, &v, bits) == 1 && v.cur == 0 && v.lines == 1 && v.zoom > 175 && v.zoom < 185,
          "one line, zoom %d", v.zoom);
#define BIT(x, y) ((bits[(y) * CDG_OLED_ROW + ((x) >> 3)] >> (7 - ((x) & 7))) & 1)
    CHECK(BIT(10, 0) == 0 && BIT(10, 5) == 1 && BIT(120, 22) == 1 && BIT(10, 23) == 0, "text stretched to rows 1 to 22, full width");
    CHECK(BIT(10, 24) == 1 && BIT(30, 25) == 1 && BIT(45, 24) == 0 && v.sung_x > 30 && v.sung_x < 38,
          "underline under the sung part, to x %d", v.sung_x);
    char runs[4096];
    int n = cdg_oled_runs(bits, runs, sizeof(runs));
    CHECK(n > 0 && strchr(runs, '/') && strspn(runs, "0123456789abcdef/") == (size_t)n, "runs text");
    CHECK(cdg_oled_runs(bits, runs, 8) < 0, "runs: small buffer refused");

    {   /* with three more lines under it, the sung one is taller still, and at least the next one stays */
        static cdg_t m;
        m = c;
        const int hl = m.px[72][12];                       /* the sung colour: ink */
        for (int l = 0; l < 3; l++) for (int y = 0; y < 16; y++) for (int x = 12; x < 240; x++) m.px[108 + 24 * l + y][x] = (uint8_t)hl;
        uint8_t mb[CDG_OLED_ROW * CDG_OLED_H];
        cdg_render_oled(&m, &v, mb);
#define MBIT(x, y) ((mb[(y) * CDG_OLED_ROW + ((x) >> 3)] >> (7 - ((x) & 7))) & 1)
        int rows = 0;
        while (rows < 60 && MBIT(60, 1 + rows)) rows++;
        CHECK(v.cur == 0 && v.lines >= 2 && rows == 22, "among other lines: %d rows, %d lines", rows, v.lines);
#undef MBIT
    }

    /* scroll copy one tile row up: rows wrap round */
    int sd[3] = { 0, 0, 2 << 4 };
    const uint8_t top_px = c.px[0][100], row12 = c.px[12][100];
    pk(p, 24, sd, 3); cdg_packet(&c, p);
    CHECK(c.px[CDG_H - 12][100] == top_px && c.px[0][100] == row12 && c.wipe_row_lo == 5, "scroll copy");

    /* packets that are not CD+G are skipped but counted */
    memset(p, 0, sizeof(p));
    uint32_t before = c.pkt;
    cdg_packet(&c, p);
    CHECK(c.pkt == before + 1, "non-CD+G packet counted");
}

/* auto blend: run `secs` of 128-sample blocks of a music sine (amplitude ma, hz) and a dry voice
 * of mean square vms; returns the music's output RMS (dB) over the last half second */
static float blend_run(blend_t *b, int on, float secs, float ma, float hz, float vms, int voiced, double *ph)
{
    static float tl[128], tr[128];
    const int blocks = (int)(secs * 44100.0f / 128.0f), tail = (int)(0.5f * 44100.0f / 128.0f);
    double acc = 0.0;
    long cnt = 0;
    for (int k = 0; k < blocks; k++) {
        for (int i = 0; i < 128; i++, *ph += hz / 44100.0) tl[i] = tr[i] = ma * (float)sin(2.0 * 3.14159265358979 * *ph);
        blend_process(b, on, vms, voiced, tl, tr, 128);
        if (k >= blocks - tail) for (int i = 0; i < 128; i++, cnt++) acc += (double)tl[i] * tl[i];
    }
    return cnt ? (float)(10.0 * log10(acc / (double)cnt + 1e-20)) : -200.0f;
}

static void test_blend(void)
{
    printf("auto blend\n");
    static blend_t b;
    double ph = 0.0;
    const float music = 0.1414f;                        /* a sine at -20 dBFS RMS */
    blend_init(&b, 44100.0f);
    blend_run(&b, 1, 4.0f, music, 300.0f, 0.0f, 0, &ph);
    CHECK(fabsf(b.gain_db) < 0.01f, "music, no voice: gain stays 0 (%.2f)", b.gain_db);
    blend_run(&b, 1, 5.0f, music, 300.0f, 2.512e-3f, 1, &ph);       /* the voice at -26 dB */
    CHECK(fabsf(b.gain_db - 8.0f) < 1.0f, "a quiet voice is brought up to the music +2: %.1f dB (want ~8)", b.gain_db);
    const float held = b.gain_db;
    blend_run(&b, 1, 3.0f, music, 300.0f, 1e-8f, 0, &ph);            /* a pause: room noise */
    CHECK(fabsf(b.gain_db - held) < 0.01f, "between phrases the gain holds (%.2f vs %.2f)", b.gain_db, held);
    blend_run(&b, 1, 6.0f, music, 300.0f, 0.0398f, 1, &ph);          /* a loud voice, -14 dB */
    CHECK(fabsf(b.gain_db + 4.0f) < 1.0f, "a loud voice is brought down: %.1f dB (want ~-4)", b.gain_db);
    blend_run(&b, 1, 4.0f, music, 300.0f, 1.0f, 1, &ph);             /* shouting at 0 dB: limited */
    CHECK(b.gain_db >= -BLEND_RANGE_DB - 0.01f, "the cut is limited to %.0f dB (%.1f)", BLEND_RANGE_DB, b.gain_db);
    b.boost_max = BLEND_SPEAKER_DB;                                    /* speaker mode: boost capped */
    blend_run(&b, 1, 5.0f, music, 300.0f, 2.512e-3f, 1, &ph);
    CHECK(fabsf(b.gain_db - BLEND_SPEAKER_DB) < 0.1f, "speaker mode: a quiet voice gets only +%.0f dB (%.1f)", BLEND_SPEAKER_DB, b.gain_db);
    b.cut_max = BLEND_SPEAKER_CUT_DB;                                  /* ... and the music takes the rest */
    blend_run(&b, 1, 5.0f, music, 300.0f, 2.512e-3f, 1, &ph);
    CHECK(fabsf(b.gain_db - BLEND_SPEAKER_DB) < 0.1f && fabsf(b.music_db + 9.0f) < 1.0f,
          "speaker mode: voice +%.0f and the music %.1f dB (want ~-9: the voice 6 dB over the music)", b.gain_db, b.music_db);
    blend_run(&b, 1, 5.0f, music, 300.0f, 1e-8f, 0, &ph);            /* a pause: holds */
    CHECK(fabsf(b.music_db + 9.0f) < 1.0f, "between phrases the music cut holds (%.1f)", b.music_db);
    blend_run(&b, 1, 12.0f, music, 300.0f, 0.0398f, 1, &ph);         /* a loud voice (-14 dB): no boost, the music still gives way */
    CHECK(fabsf(b.music_db + BLEND_SPEAKER_FLOOR_DB) < 0.5f, "speaker mode: the music is always %.0f dB down while singing (%.1f)",
          BLEND_SPEAKER_FLOOR_DB, b.music_db);
    blend_run(&b, 1, 12.0f, music, 300.0f, 1.0e-6f, 1, &ph);         /* a whisper: the cut is limited */
    CHECK(b.music_db >= -BLEND_SPEAKER_CUT_DB - 0.01f, "the music cut is limited to %.0f dB (%.1f)", BLEND_SPEAKER_CUT_DB, b.music_db);
    b.cut_max = 0.0f;
    b.boost_max = BLEND_RANGE_DB;
    blend_run(&b, 1, 12.0f, 0.0f, 300.0f, 2.512e-3f, 1, &ph);        /* the song ends: back to 0 */
    CHECK(fabsf(b.music_db) < 0.01f, "off speaker mode the music isn't cut (%.2f)", b.music_db);
    CHECK(fabsf(b.gain_db) < 0.5f, "no music: home to 0 dB (%.1f)", b.gain_db);

    /* room for the words: the 2.5 kHz band dips 4 dB while singing, the bass doesn't */
    blend_init(&b, 44100.0f);
    const float ref = blend_run(&b, 1, 1.0f, music, 2500.0f, 0.0f, 0, &ph);
    const float sung = blend_run(&b, 1, 1.0f, music, 2500.0f, 2.512e-3f, 1, &ph);
    CHECK(fabsf(sung - ref + 4.0f) < 0.5f, "2.5 kHz while singing: %.1f dB (want -4)", sung - ref);
    const float after = blend_run(&b, 1, 2.0f, music, 2500.0f, 1e-8f, 0, &ph);
    CHECK(fabsf(after - ref) < 0.3f, "and back after: %.2f dB", after - ref);
    blend_init(&b, 44100.0f);
    const float bref = blend_run(&b, 1, 1.0f, music, 200.0f, 0.0f, 0, &ph);
    const float bsung = blend_run(&b, 1, 1.0f, music, 200.0f, 2.512e-3f, 1, &ph);
    CHECK(fabsf(bsung - bref) < 0.6f, "200 Hz while singing: %.2f dB (want ~0)", bsung - bref);
    blend_init(&b, 44100.0f);
    const float oref = blend_run(&b, 0, 1.0f, music, 2500.0f, 0.0f, 0, &ph);
    const float osung = blend_run(&b, 0, 1.0f, music, 2500.0f, 2.512e-3f, 1, &ph);
    CHECK(fabsf(osung - oref) < 0.05f && fabsf(b.gain_db) < 0.01f, "off: no dip, no gain (%.2f dB, %.2f)", osung - oref, b.gain_db);
    printf("  voice gain: -26 dB voice -> %+.1f dB; word band dip while singing %.1f dB\n", held, sung - ref);
}

/* key finder: chords of 4 MIDI notes (+ a bass an octave below the first), chord_s each, round and round */
typedef struct { int n; const int (*ch)[4]; } kf_prog;

static void kf_play(keyfind_t *f, int sr, kf_prog p, float chord_s, float secs, int transpose, float cents)
{
    static int16_t buf[2 * 2048];
    const long total = (long)(secs * (float)sr);
    const double tune = pow(2.0, cents / 1200.0);
    for (long t0 = 0; t0 < total; t0 += 2048) {
        const int n = total - t0 < 2048 ? (int)(total - t0) : 2048;
        for (int i = 0; i < n; i++) {
            const double t = (double)(t0 + i) / sr;
            const int c = (int)(t / chord_s) % p.n;
            double v = 0.0;
            for (int j = 0; j < 5; j++) {
                const int midi = (j < 4 ? p.ch[c][j] : p.ch[c][0] - 12) + transpose;
                const double hz = 440.0 * pow(2.0, (midi - 69) / 12.0) * tune;
                for (int h = 1; h <= 4; h++) v += sin(2.0 * M_PI * hz * h * t) / h;
            }
            buf[2 * i] = buf[2 * i + 1] = (int16_t)(v * 1500.0);
        }
        kf_push(f, buf, n, 2);
    }
}

static int kf_run(int sr, kf_prog p, float secs, int transpose, float cents, key_map *m, kf_info *inf)
{
    keyfind_t *f = kf_new(sr);
    if (!f) return -1;
    kf_play(f, sr, p, 2.0f, secs, transpose, cents);
    kf_finish(f, m, inf);
    kf_free(f);
    return m->main;
}

/* power at frequency f over [a, b) of x */
static double vc_tone(const float *x, int a, int b, double f)
{
    double c = 0.0, s = 0.0;
    for (int i = a; i < b; i++) { c += x[i] * cos(2.0 * M_PI * f * i / SR); s += x[i] * sin(2.0 * M_PI * f * i / SR); }
    return (c * c + s * s) / ((double)(b - a) * (b - a));
}
static double vc_part(const float *l, const float *r, int a, int b, const double *fs, int nf)
{
    double p = 0.0;
    for (int j = 0; j < nf; j++) p += vc_tone(l, a, b, fs[j]) + vc_tone(r, a, b, fs[j]);
    return p;
}

static void test_vocut(void)
{
    printf("vocal cut\n");
    enum { LEN = 44100 * 4 };
    static float L[LEN], R[LEN], L0[LEN], R0[LEN];
    static vocut_t v;
    double voice[6], gtr[6], pad[6], bass[1] = { 55.0 };
    for (int h = 0; h < 6; h++) { voice[h] = 220.0 * (h + 1); gtr[h] = 330.0 * (h + 1) * 1.003; pad[h] = 523.25 * (h + 1) * 0.997; }
    /* a song: the singer in the centre, a guitar mostly left, a pad in stereo (other phases each side), the bass in the centre */
    for (int i = 0; i < LEN; i++) {
        const double t = i / (double)SR;
        double vo = 0.0, g = 0.0, pl = 0.0, pr = 0.0;
        for (int h = 0; h < 6; h++) {
            vo += 0.08 / (h + 1) * sin(2.0 * M_PI * voice[h] * t);
            g += 0.06 / (h + 1) * sin(2.0 * M_PI * gtr[h] * t + h);
            pl += 0.05 / (h + 1) * sin(2.0 * M_PI * pad[h] * t);
            pr += 0.05 / (h + 1) * sin(2.0 * M_PI * pad[h] * t + 1.3 + h);
        }
        const double b = 0.15 * sin(2.0 * M_PI * 55.0 * t);
        L0[i] = (float)(vo + 0.9 * g + pl + b);
        R0[i] = (float)(vo + 0.2 * g + pr + b);
    }
    /* at 0: straight through, not a sample late */
    vc_init(&v, SR);
    memcpy(L, L0, sizeof(L)); memcpy(R, R0, sizeof(R));
    for (int i = 0; i < LEN; i += 128) vc_process(&v, L + i, R + i, 128);
    CHECK(!memcmp(L, L0, sizeof(L)) && !memcmp(R, R0, sizeof(R)), "at 0 the music is untouched");
    /* all the way */
    vc_init(&v, SR);
    vc_set(&v, 1.0f);
    memcpy(L, L0, sizeof(L)); memcpy(R, R0, sizeof(R));
    for (int i = 0; i < LEN; i += 128) vc_process(&v, L + i, R + i, 128);
    const int a = 44100 * 2, b = LEN, d = VC_N;         /* out[i] is in[i - VC_N] */
    const double *fs[4] = { voice, gtr, pad, bass };
    const int nf[4] = { 6, 6, 6, 1 };
    double db[4];
    for (int c = 0; c < 4; c++) db[c] = 10.0 * log10(vc_part(L, R, a, b, fs[c], nf[c]) / vc_part(L0, R0, a - d, b - d, fs[c], nf[c]));
    CHECK(!v.mono && v.amt == 1.0f, "a stereo song: cut (mono %d, amount %.2f)", v.mono, v.amt);
    CHECK(db[0] < -10.0, "the singer in the centre goes down: %.1f dB", db[0]);
    CHECK(db[1] > -1.5 && db[2] > -1.0 && db[3] > -1.0, "the rest stays: guitar %.1f, pad %.1f, bass %.1f dB", db[1], db[2], db[3]);
    /* off again: back to the music as it comes, through a crossfade */
    vc_set(&v, 0.0f);
    memcpy(L, L0, sizeof(L)); memcpy(R, R0, sizeof(R));
    for (int i = 0; i < LEN; i += 128) vc_process(&v, L + i, R + i, 128);
    CHECK(!v.on && !memcmp(L + 44100, L0 + 44100, sizeof(float) * (LEN - 44100)), "turned off: the music is as it was again");
    /* a mono song: nothing to cut, and it isn't touched */
    vc_init(&v, SR);
    vc_set(&v, 1.0f);
    for (int i = 0; i < LEN; i++) L[i] = R[i] = 0.5f * (L0[i] + R0[i]);
    for (int i = 0; i < LEN; i += 128) vc_process(&v, L + i, R + i, 128);
    double e0 = 0.0, e1 = 0.0;
    for (int i = a; i < b; i++) { const double x = 0.5 * (L0[i - d] + R0[i - d]); e0 += x * x; e1 += (double)L[i] * L[i]; }
    CHECK(vc_mono_heard(&v) && fabs(10.0 * log10(e1 / e0)) < 0.1, "a mono song is left whole (%.2f dB), and said to be mono", 10.0 * log10(e1 / e0));

    /* the setting: kept, in the state, reset by Shift + touch; a mono song is reported */
    kar_t *k = kar_create("tests/fixtures", NULL, 0);
    CHECK(k != NULL, "create");
    if (!k) return;
    drain(k);
    char s[8192];
    CHECK(rt_set(k, "vocut", "80") == 0 && rt_get(k, "vocut", s, sizeof(s)) > 0 && atoi(s) == 80, "vocut 80: %s", s);
    CHECK(rt_set(k, "play_song", "1") == 0, "play the tone (mono)");
    drain(k);
    int16_t out[2 * 128];
    for (int blk = 0; blk < 344 * 3; blk++) { rt_render(k, NULL, out, 128); if (blk % 64 == 0) drain(k); }
    CHECK(rt_get(k, "state", s, sizeof(s)) > 0 && strstr(s, "\"vocut\":\"80\",\"vocutMono\":\"1\""), "state says vocut 80 and a mono song");
    CHECK(rt_set(k, "reset", "vocut") == 0 && rt_get(k, "vocut", s, sizeof(s)) > 0 && atoi(s) == 0, "reset: %s", s);
    kar_destroy(k);
}

static void test_keyfind(void)
{
    printf("key finder\n");
    static const int c_major[4][4] = { { 60, 64, 67, 72 }, { 55, 59, 62, 67 }, { 57, 60, 64, 69 }, { 53, 57, 60, 65 } };   /* C G Am F */
    static const int a_minor[4][4] = { { 57, 60, 64, 69 }, { 62, 65, 69, 74 }, { 64, 67, 71, 76 }, { 57, 60, 64, 69 } };   /* Am Dm Em Am */
    static const int dim7[3][4] = { { 60, 63, 66, 69 }, { 61, 64, 67, 70 }, { 62, 65, 68, 71 } };                         /* every note alike */
    const kf_prog pc = { 4, c_major }, pa = { 4, a_minor }, pd = { 3, dim7 };
    key_map m;
    kf_info inf;

    CHECK(kf_run(44100, pc, 60.0f, 0, 0.0f, &m, &inf) == 0 && m.n == 1, "C G Am F: C major (%s, %d sections, r %.2f, margin %.2f)",
          kf_name(m.main), m.n, inf.r, inf.margin);
    CHECK(kf_run(48000, pc, 40.0f, 7, 0.0f, &m, &inf) == 7, "the same in G at 48 kHz: %s", kf_name(m.main));
    CHECK(kf_run(44100, pa, 60.0f, 0, 0.0f, &m, &inf) == 21, "Am Dm Em Am: A minor (%s, r %.2f)", kf_name(m.main), inf.r);
    CHECK(kf_run(44100, pc, 40.0f, 3, 35.0f, &m, &inf) == 3 && fabsf(inf.tuning_cents - 35.0f) < 8.0f,
          "Eb tuned 35 cents sharp: %s, tuning %+.0f", kf_name(m.main), inf.tuning_cents);
    CHECK(kf_run(44100, pc, 40.0f, 0, -45.0f, &m, &inf) == 0, "45 cents flat is still C: %s (tuning %+.0f)", kf_name(m.main), inf.tuning_cents);
    CHECK(kf_run(44100, pd, 40.0f, 0, 0.0f, &m, &inf) == -1 && m.n == 1 && m.seg[0].key == -1,
          "every note alike: no key (%s, r %.2f)", kf_name(m.main), inf.r);
    {   /* nothing at all */
        keyfind_t *f = kf_new(44100);
        static int16_t z[44100 * 2];
        for (int i = 0; i < 5; i++) kf_push(f, z, 44100, 2);
        kf_finish(f, &m, &inf);
        kf_free(f);
        CHECK(m.main == -1 && m.n == 1 && m.seg[0].key == -1 && inf.windows == 0, "silence: no key");
    }
    {   /* up a semitone for the last choruses, after a quiet intro */
        keyfind_t *f = kf_new(44100);
        static int16_t z[44100 * 2];
        for (int i = 0; i < 6; i++) kf_push(f, z, 44100, 2);
        kf_play(f, 44100, pc, 2.0f, 64.0f, 0, 0.0f);
        kf_play(f, 44100, pc, 2.0f, 40.0f, 1, 0.0f);
        kf_finish(f, &m, &inf);
        kf_free(f);
        CHECK(m.n == 2 && m.seg[0].key == 0 && m.seg[1].key == 1 && m.main == 0 && fabsf(m.seg[1].ms / 1000.0f - 70.0f) < 4.5f,
              "C, then Db from 70 s: %d sections, %s / %s at %.1f s", m.n, kf_name(m.seg[0].key), m.n > 1 ? kf_name(m.seg[1].key) : "",
              m.n > 1 ? m.seg[1].ms / 1000.0f : 0.0f);
        CHECK(kf_key_at(&m, 0) == 0 && kf_key_at(&m, 69000) == 0 && kf_key_at(&m, 80000) == 1, "key at a time");
    }
    {   /* a passing chord or two in another key is not a key change */
        keyfind_t *f = kf_new(44100);
        kf_play(f, 44100, pc, 2.0f, 40.0f, 0, 0.0f);
        kf_play(f, 44100, pc, 2.0f, 8.0f, 2, 0.0f);
        kf_play(f, 44100, pc, 2.0f, 40.0f, 0, 0.0f);
        kf_finish(f, &m, &inf);
        kf_free(f);
        CHECK(m.n == 1 && m.main == 0, "8 s in D inside C: still one key (%d sections, %s)", m.n, kf_name(m.main));
    }
    CHECK(!strcmp(kf_name(0), "C") && !strcmp(kf_name(10), "Bb") && !strcmp(kf_name(21), "Am") && !strcmp(kf_name(13), "C#m") &&
          !strcmp(kf_name(-1), ""), "key names");

    /* chords: the progression read back, every chord, its changes within 0.3 s */
    static const struct { int sr, transpose; float chord_s; int want[4]; const char *what; } cc[] = {
        { 44100, 0, 2.0f, { 0, 7, 21, 5 }, "C G Am F, 2 s each" },
        { 48000, 7, 2.0f, { 7, 2, 16, 0 }, "G D Em C at 48 kHz" },
        { 44100, 0, 1.0f, { 0, 7, 21, 5 }, "C G Am F, 1 s each" },
    };
    for (size_t j = 0; j < sizeof(cc) / sizeof(cc[0]); j++) {
        keyfind_t *f = kf_new(cc[j].sr);
        const float secs = 16.0f * cc[j].chord_s;
        kf_play(f, cc[j].sr, pc, cc[j].chord_s, secs, cc[j].transpose, 0.0f);
        kf_finish(f, &m, &inf);
        const chord_seg *ch;
        const int nc = kf_chords(f, &ch);
        const uint32_t per = (uint32_t)(cc[j].chord_s * 1000.0f);
        int right = 0, tot = 0, hint = 0, on_time = 0;
        for (uint32_t t = 50; t < (uint32_t)(secs * 1000.0f); t += 50) {
            const uint32_t in = t % per;
            if (in < 300 || in > per - 300) continue;                   /* a change is on_time */
            tot++;
            right += kf_chord_at(ch, nc, t, &hint) == cc[j].want[(t / per) % 4];
        }
        for (int i = 1; i < nc; i++) { const uint32_t d = ch[i].ms % per; on_time += d <= 300 || d >= per - 300; }
        CHECK(right == tot && on_time == nc - 1 && nc == 16, "%s: %d/%d right, %d changes (%d on time)", cc[j].what, right, tot, nc - 1, on_time);
        kf_free(f);
    }
    {   /* silence then music: no chord, then the first */
        keyfind_t *f = kf_new(44100);
        static int16_t z[44100 * 2];
        for (int i = 0; i < 4; i++) kf_push(f, z, 44100, 2);
        kf_play(f, 44100, pc, 2.0f, 8.0f, 0, 0.0f);
        kf_finish(f, &m, &inf);
        const chord_seg *ch;
        const int nc = kf_chords(f, &ch);
        CHECK(nc >= 2 && ch[0].chord == -1 && ch[1].chord == 0 && fabsf(ch[1].ms / 1000.0f - 4.0f) < 0.3f,
              "silence: no chord, then C at %.2f s", nc >= 2 ? ch[1].ms / 1000.0f : 0.0f);
        CHECK(kf_chord_at(ch, nc, 1000, NULL) == -1 && kf_chord_at(ch, nc, 5000, NULL) == 0 && kf_chord_at(NULL, 0, 5000, NULL) == -1,
              "chord at a time");
        kf_free(f);
    }
    CHECK(kf_chord_has(0, 4) && kf_chord_has(0, 7) && !kf_chord_has(0, 3) && kf_chord_has(21, 0) && kf_chord_has(21, 4) &&
          !kf_chord_has(21, 1) && !kf_chord_has(-1, 0), "chord notes");

    /* tempo: a kick on every beat, a snare on 2 and 4, hats on the 8ths, over held chords */
    static const struct { int sr; float bpm; } tt[] = { { 44100, 100.0f }, { 44100, 128.0f }, { 48000, 87.0f }, { 44100, 172.0f } };
    for (size_t j = 0; j < sizeof(tt) / sizeof(tt[0]); j++) {
        keyfind_t *f = kf_new(tt[j].sr);
        const int sr = tt[j].sr;
        const long total = 40L * sr;
        const double beat = 60.0 / tt[j].bpm;
        static int16_t buf[2 * 2048];
        uint32_t rnd = 1;
        for (long t0 = 0; t0 < total; t0 += 2048) {
            const int n = total - t0 < 2048 ? (int)(total - t0) : 2048;
            for (int i = 0; i < n; i++) {
                const double t = (double)(t0 + i) / sr, ph = fmod(t, beat);
                const int b = (int)(t / beat);
                double v = 0.0;
                v += 0.6 * sin(2.0 * M_PI * (50.0 * ph + 100.0 * 0.03 * (1.0 - exp(-ph / 0.03)))) * exp(-ph / 0.15);  /* kick: 150 -> 50 Hz */
                rnd = rnd * 1664525u + 1013904223u;
                const double nz = (double)(rnd >> 9) / 4194304.0 - 1.0, h8 = fmod(t, beat * 0.5);
                if (b & 1) v += 0.3 * nz * exp(-ph / 0.05);                                         /* snare on 2 and 4 */
                v += 0.08 * nz * exp(-h8 / 0.015);                                                  /* hats on the 8ths */
                for (int q = 0; q < 3; q++) v += 0.08 * sin(2.0 * M_PI * 261.63 * pow(2.0, (q * 4 - (q == 2)) / 12.0) * t);
                buf[2 * i] = buf[2 * i + 1] = (int16_t)(v * 20000.0);
            }
            kf_push(f, buf, n, 2);
        }
        kf_finish(f, &m, &inf);
        /* past 160 half-time is as good a reading (the echo's note lengths come out the same) */
        const float got = kf_tempo(f), alt = tt[j].bpm > 160.0f ? got * 2.0f : got;
        CHECK((fabsf(got - tt[j].bpm) < 1.0f || fabsf(alt - tt[j].bpm) < 1.0f) && fabsf(m.bpm - got) < 1e-6f, "%.0f BPM at %d Hz: %.2f (beat %.2f)",
              tt[j].bpm, sr, kf_tempo(f), inf.beat);
        kf_free(f);
    }
    {
        keyfind_t *f = kf_new(44100);
        kf_play(f, 44100, pc, 2.0f, 40.0f, 0, 0.0f);
        kf_finish(f, &m, &inf);
        CHECK(m.bpm == 0.0f, "chords alone, no beat: no tempo (%.1f, beat %.2f)", m.bpm, inf.beat);
        kf_free(f);
    }
    CHECK(fabsf(kar_echo_sync(110.0f, 120.0f) - 125.0f) < 0.01f && fabsf(kar_echo_sync(165.0f, 120.0f) - 187.5f) < 0.01f &&
          kar_echo_sync(110.0f, 0.0f) == 110.0f && fabsf(kar_echo_sync(1000.0f, 120.0f) - 1000.0f) < 0.01f &&
          fabsf(kar_echo_sync(320.0f, 101.0f) - 60000.0f / 101.0f * 0.5f) < 0.01f, "echo times to note lengths");
}

/* songs' keys in the engine: found once, remembered in keys.txt, and Key/Scale set from them as the song plays */
static void test_keys_engine(void)
{
    printf("song keys, engine\n");
    const char *song = "tests/fixtures/songs/Loose Test - Pair.mp3";
    mkdir_p("build/keys");
    remove("build/keys/keys.txt");
    kar_t *k = kar_create("build/keys", "tests/fixtures/songs", 0);
    char b[2048];
    kar_worker_step(k);                                                    /* the scan, and no further */
    CHECK(rt_get(k, "songkey:0", b, sizeof(b)) > 0 && !strcmp(b, "?"), "not listened to yet: \"%s\"", b);
    drain(k);
    CHECK(rt_get(k, "songkey:0", b, sizeof(b)) >= 0 && strcmp(b, "?") != 0, "listened to: \"%s\"", b);
    CHECK(rt_get(k, "songkey:5", b, sizeof(b)) < 0, "songkey out of range");
    kar_destroy(k);
    FILE *f = fopen("build/keys/keys.txt", "rb");
    int lines = 0;
    while (f && fgets(b, sizeof(b), f)) lines++;
    if (f) fclose(f);
    CHECK(lines == 3, "keys.txt: a header and both songs (%d lines)", lines);

    /* a song in C that goes to D minor at 0.5 s, its chords C then F from 0.3 s, and none from 0.8 s
     * (written by hand: the fixture is a 1 s tone) */
    struct stat st;
    stat(song, &st);
    f = fopen("build/keys/keys.txt", "ab");
    fprintf(f, "%ld|0|0:0,500:14|0a30f80-|96.00|%s\n", (long)st.st_size, song);
    fclose(f);
    k = kar_create("build/keys", "tests/fixtures/songs", 0);
    drain(k);
    int idx = -1;
    for (int i = 0; i < 2; i++) { char nm[256]; snprintf(b, sizeof(b), "song:%d", i); rt_get(k, b, nm, sizeof(nm)); if (!strcmp(nm, "Loose Test - Pair")) idx = i; }
    snprintf(b, sizeof(b), "songkey:%d", idx);
    char v[64];
    CHECK(rt_get(k, b, v, sizeof(v)) > 0 && !strcmp(v, "C"), "remembered: %s", v);
    CHECK(rt_get(k, "state", b, sizeof(b)) > 0 && strstr(b, "\"autokey\":\"1\"") && strstr(b, "\"keys\":\"") , "state: autokey and the keys");
    {
        const char *ks = strstr(b, "\"keys\":\"");
        CHECK(ks && ks[8 + idx] == 'a', "keys letter for C: %c", ks ? ks[8 + idx] : '?');
    }
    snprintf(v, sizeof(v), "%d", idx);
    rt_set(k, "vscale", "Pentatonic");                                     /* before the song: it's replaced */
    rt_set(k, "play_song", v);
    drain(k);
    int16_t out[2 * 128];
    static int16_t mic[2 * 128];
    rt_render(k, mic, out, 128);
    CHECK(rt_get(k, "vkey", v, sizeof(v)) > 0 && !strcmp(v, "C") && rt_get(k, "vscale", b, sizeof(b)) > 0 && !strcmp(b, "Major"),
          "playing from 0: %s %s", v, b);
    CHECK(rt_get(k, "state", b, sizeof(b)) > 0 && strstr(b, "\"songKey\":\"C\""), "state: songKey C");
    rt_set(k, "seek", "0.6");
    rt_render(k, mic, out, 128);
    CHECK(rt_get(k, "vkey", v, sizeof(v)) > 0 && !strcmp(v, "D") && rt_get(k, "vscale", b, sizeof(b)) > 0 && !strcmp(b, "Minor"),
          "at 0.6 s: %s %s", v, b);
    CHECK(rt_get(k, "chord", v, sizeof(v)) >= 0 && !strcmp(v, "F"), "the chord at 0.6 s: %s", v);
    rt_set(k, "seek", "0.9");
    rt_render(k, mic, out, 128);
    CHECK(rt_get(k, "chord", v, sizeof(v)) >= 0 && !strcmp(v, ""), "no chord at 0.9 s: \"%s\"", v);
    rt_set(k, "seek", "0.1");                                              /* back: the chord before */
    rt_render(k, mic, out, 128);
    CHECK(rt_get(k, "chord", v, sizeof(v)) >= 0 && !strcmp(v, "C"), "the chord back at 0.1 s: %s", v);
    rt_set(k, "key", "2");                                                 /* the track up a tone: the key and chords too */
    rt_render(k, mic, out, 128);
    CHECK(rt_get(k, "vkey", v, sizeof(v)) > 0 && !strcmp(v, "D") && rt_get(k, "chord", b, sizeof(b)) >= 0 && !strcmp(b, "D"),
          "key +2: the tuning key %s, the chord %s", v, b);
    rt_set(k, "seek", "0.6");
    rt_render(k, mic, out, 128);
    CHECK(rt_get(k, "vkey", v, sizeof(v)) > 0 && !strcmp(v, "E") && rt_get(k, "vscale", b, sizeof(b)) > 0 && !strcmp(b, "Minor"),
          "key +2 at 0.6 s: %s %s", v, b);
    CHECK(rt_get(k, "chord", v, sizeof(v)) >= 0 && !strcmp(v, "G"), "key +2: the chord at 0.6 s: %s", v);
    rt_set(k, "key", "0");
    rt_set(k, "seek", "0.1");
    rt_render(k, mic, out, 128);
    rt_set(k, "seek", "0.6");
    rt_render(k, mic, out, 128);
    rt_set(k, "vscale", "Chromatic");                                      /* the user's hand: it stays */
    rt_set(k, "seek", "0");
    rt_render(k, mic, out, 128);
    CHECK(rt_get(k, "vscale", b, sizeof(b)) > 0 && !strcmp(b, "Chromatic"), "the user's scale stays for the song: %s", b);
    rt_set(k, "autokey", "1");                                             /* asking again: back to the song's */
    rt_render(k, mic, out, 128);
    CHECK(rt_get(k, "vscale", b, sizeof(b)) > 0 && !strcmp(b, "Major"), "auto key again: %s", b);
    rt_set(k, "autokey", "0");
    rt_set(k, "seek", "0.6");
    rt_render(k, mic, out, 128);
    CHECK(rt_get(k, "vscale", b, sizeof(b)) > 0 && !strcmp(b, "Major") && rt_get(k, "autokey", v, sizeof(v)) > 0 && !strcmp(v, "0"),
          "auto key off: left alone (%s)", b);
    CHECK(rt_get(k, "chord", v, sizeof(v)) >= 0 && !strcmp(v, ""), "auto key off: the harmony keeps to the scale (chord \"%s\")", v);
    /* echo in time: the song is 96 BPM, Clean Studio's 110 / 165 ms go to 3/16 and 1/4 of a beat */
    CHECK(rt_get(k, "echo_ms", v, sizeof(v)) > 0 && !strcmp(v, "117|156"), "echo in time at 96 BPM: %s", v);
    CHECK(rt_get(k, "state", b, sizeof(b)) > 0 && strstr(b, "\"songBpm\":\"96\"") && strstr(b, "\"echosync\":\"1\""), "state: the tempo");
    CHECK(rt_get(k, "rui_poll", v, sizeof(v)) > 0 && strstr(v, ":96"), "rui_poll carries the tempo: %s", v);
    rt_set(k, "echosync", "0");
    rt_render(k, mic, out, 128);
    CHECK(rt_get(k, "echo_ms", v, sizeof(v)) > 0 && !strcmp(v, "110|165"), "echo in time off: the preset's: %s", v);
    rt_set(k, "echosync", "toggle");
    rt_set(k, "autokey", "1");
    rt_set(k, "state", "{\"vkey\":\"F\",\"vscale\":\"Dorian\"}");          /* a restore is not the user's hand */
    rt_render(k, mic, out, 128);
    CHECK(rt_get(k, "vkey", v, sizeof(v)) > 0 && !strcmp(v, "D") && rt_get(k, "vscale", b, sizeof(b)) > 0 && !strcmp(b, "Minor"),
          "a restore doesn't stop auto key: %s %s", v, b);
    kar_destroy(k);
}

/* sing a steady note (hz, 0 = silence) into the engine for frames, in 128-frame blocks; the worker
 * runs between. Stops at the song's end. */
static void sing(kar_t *k, double hz, long frames, double *ph)
{
    static int16_t mic[2 * 128], out[2 * 128];
    char st[256];
    for (long done = 0; done < frames; done += 128) {
        for (int i = 0; i < 128; i++, *ph += hz / 44100.0) mic[2 * i] = mic[2 * i + 1] = (int16_t)(hz > 0.0 ? 9000.0 * sin(2.0 * M_PI * *ph) : 0.0);
        rt_render(k, mic, out, 128);
        if ((done & 1023) == 0) kar_worker_step(k);
        if (rt_get(k, "status", st, sizeof(st)) > 0) {
            const char *f = st;
            for (int j = 0; j < 8 && f; j++) { f = strchr(f, '|'); if (f) f++; }
            if (f && atoi(f) == 1) return;                                 /* ended */
        }
    }
}

/* render silence (a short song may have ended: the clock for a saved setting runs on) */
static void idle(kar_t *k, long frames)
{
    static int16_t mic[2 * 128], out[2 * 128];
    for (long done = 0; done < frames; done += 128) { rt_render(k, mic, out, 128); if ((done & 1023) == 0) kar_worker_step(k); }
}

static int score_of(kar_t *k, int *r)                                       /* id|score|tune|words|best|new */
{
    char b[96];
    if (rt_get(k, "score", b, sizeof(b)) <= 0) return -1;
    return sscanf(b, "%d|%d|%d|%d|%d|%d", &r[0], &r[1], &r[2], &r[3], &r[4], &r[5]) == 6 ? 0 : -1;
}

/* the score: its arithmetic, and the engine giving it at a song's end and keeping the best */
static void test_score(void)
{
    printf("score\n");
    CHECK(kar_score_acc_cents(0.0f) == 1.0f && kar_score_acc_cents(-20.0f) == 1.0f && fabsf(kar_score_acc_cents(35.0f) - 0.5f) < 1e-6f &&
          kar_score_acc_cents(-50.0f) == 0.0f && kar_score_acc_cents(80.0f) == 0.0f, "cents to in-tune");
    int sc, tu, wo;
    kar_score_acc a = { 5.0f, 5.0f, 0.0f, 0.0f };
    kar_score_result(&a, SCORE_MIN_S, &sc, &tu, &wo);
    CHECK(sc == -1 && tu == -1 && wo == -1, "5 s sung: no score");
    a = (kar_score_acc){ 60.0f, 54.0f, 30.0f, 24.0f };
    kar_score_result(&a, SCORE_MIN_S, &sc, &tu, &wo);
    CHECK(sc == 86 && tu == 90 && wo == 80, "90%% in tune, 80%% of the words: %d (%d, %d)", sc, tu, wo);
    a = (kar_score_acc){ 60.0f, 54.0f, 2.0f, 0.0f };
    kar_score_result(&a, SCORE_MIN_S, &sc, &tu, &wo);
    CHECK(sc == 90 && wo == -1, "no words to follow: the tuning alone (%d, %d)", sc, wo);

    mkdir_p("build/score");
    remove("build/score/scores.txt");
    remove("build/score/keys.txt");
    kar_t *k = kar_create("build/score", "tests/fixtures/songs", 0);
    drain(k);
    char b[4096], v[16];
    int idx = -1;
    for (int i = 0; i < 2; i++) { snprintf(b, sizeof(b), "song:%d", i); char nm[256]; rt_get(k, b, nm, sizeof(nm)); if (!strcmp(nm, "Loose Test - Pair")) idx = i; }
    snprintf(v, sizeof(v), "%d", idx);
    int r[6];
    double ph = 0.0;
    rt_set(k, "play_song", v);
    drain(k);
    sing(k, 220.0, 3 * 44100, &ph);                                         /* A3, spot on, to the end */
    CHECK(score_of(k, r) == 0 && r[0] == 1 && r[1] >= 90 && r[2] >= 90 && r[4] == -1 && r[5] == 1,
          "in tune to the end: score %d, in tune %d, words %d, best before %d, new %d", r[1], r[2], r[3], r[4], r[5]);
    const int first = r[1];
    printf("  in tune to the end: score %d (in tune %d)\n", r[1], r[2]);
    CHECK(rt_get(k, "state", b, sizeof(b)) > 0 && strstr(b, "\"scoreId\":\"1\"") && strstr(b, "\"scoreNew\":\"1\""), "state has the score");
    drain(k);
    rt_set(k, "transport", "play");                                         /* again, 45 cents sharp */
    sing(k, 220.0 * pow(2.0, 45.0 / 1200.0), 3 * 44100, &ph);
    CHECK(score_of(k, r) == 0 && r[0] == 2 && r[1] < first - 40 && r[4] == first && r[5] == 0,
          "sharp: score %d (in tune %d), best still %d, not new", r[1], r[2], r[4]);
    printf("  45 cents sharp: score %d (in tune %d)\n", r[1], r[2]);
    rt_set(k, "transport", "play");                                         /* silent: no score */
    sing(k, 0.0, 3 * 44100, &ph);
    CHECK(score_of(k, r) == 0 && r[0] == 2, "nobody sang: no new score (id %d)", r[0]);
    rt_set(k, "transport", "play");                                         /* stopped a third of the way in: none */
    sing(k, 220.0, 44100 / 3, &ph);
    rt_set(k, "transport", "stop");
    CHECK(score_of(k, r) == 0 && r[0] == 2, "stopped early: no score (id %d)", r[0]);
    drain(k);
    kar_destroy(k);

    FILE *f = fopen("build/score/scores.txt", "rb");
    int lines = 0;
    while (f && fgets(b, sizeof(b), f)) lines++;
    if (f) fclose(f);
    CHECK(lines == 1, "scores.txt: the one best (%d lines)", lines);

    k = kar_create("build/score", "tests/fixtures/songs", 0);              /* remembered next time */
    drain(k);
    rt_set(k, "play_song", v);
    drain(k);
    sing(k, 220.0, 44100 * 7 / 10, &ph);                                    /* stopped 70% in: it counts */
    rt_set(k, "transport", "stop");
    CHECK(score_of(k, r) == 0 && r[0] == 1 && r[4] == first, "stopped 70%% in: score %d, best before %d (want %d)", r[1], r[4], first);
    kar_destroy(k);

    /* the Vocal cut is a song setting: kept per song once it has rested, a song with none keeps what is set */
    mkdir_p("build/cut");
    remove("build/cut/vocut.txt");
    k = kar_create("build/cut", "tests/fixtures/songs", 0);
    drain(k);
    int ia = -1, ib = -1;
    for (int i = 0; i < 2; i++) {
        char nm[256];
        snprintf(b, sizeof(b), "song:%d", i);
        rt_get(k, b, nm, sizeof(nm));
        if (!strcmp(nm, "Loose Test - Pair")) ia = i;
        if (!strcmp(nm, "Tone Test - Sine 440")) ib = i;
    }
    CHECK(ia >= 0 && ib >= 0 && ia != ib, "two songs to switch between (%d, %d)", ia, ib);
    char va[16], vb[16];
    snprintf(va, sizeof(va), "%d", ia);
    snprintf(vb, sizeof(vb), "%d", ib);
    rt_set(k, "play_song", va); drain(k); idle(k, 4410);
    rt_set(k, "vocut", "40");
    idle(k, 3 * 44100); drain(k);                                 /* left alone: saved */
    rt_set(k, "play_song", vb); drain(k); idle(k, 4410);
    CHECK(rt_get(k, "song_name", b, sizeof(b)) > 0 && strstr(b, "Tone"), "the second song is playing (%s)", b);
    CHECK(rt_get(k, "vocut", b, sizeof(b)) > 0 && !strcmp(b, "40"), "a song with none keeps the cut set (%s)", b);
    rt_set(k, "vocut", "10");
    idle(k, 3 * 44100); drain(k);
    rt_set(k, "play_song", va); drain(k); idle(k, 4410);
    CHECK(rt_get(k, "vocut", b, sizeof(b)) > 0 && !strcmp(b, "40"), "back to the first song: its own cut (%s)", b);
    rt_set(k, "play_song", vb); drain(k); idle(k, 4410);
    CHECK(rt_get(k, "vocut", b, sizeof(b)) > 0 && !strcmp(b, "10"), "and the second: its own (%s)", b);
    rt_set(k, "play_song", va); drain(k); idle(k, 4410);
    rt_set(k, "vocut", "70");                                               /* moved, then the song changes before it rests */
    idle(k, 22050);
    rt_set(k, "play_song", vb); drain(k); idle(k, 4410);
    kar_destroy(k);
    k = kar_create("build/cut", "tests/fixtures/songs", 0);                /* remembered next time */
    drain(k);
    rt_set(k, "play_song", va); drain(k); idle(k, 4410);
    CHECK(rt_get(k, "vocut", b, sizeof(b)) > 0 && !strcmp(b, "40"), "after a restart: its cut is 40, the unfinished 70 wasn't kept (%s)", b);
    kar_destroy(k);
}

/* the pads: count-in arithmetic, and the mic meter */
static void test_pads(void)
{
    printf("pads\n");
    const uint32_t a[2] = { 2000, 6000 }, b[2] = { 3000, 7000 };
    static const struct { uint32_t t; int want; } c[] = {
        { 0, 0 }, { 799, 0 }, { 800, 8 }, { 1900, 1 }, { 1999, 1 }, { 2000, 0 }, { 2500, 0 }, { 3000, 0 },
        { 4799, 0 }, { 4800, 8 }, { 4801, 8 }, { 5850, 1 }, { 5999, 1 }, { 6000, 0 }, { 8000, 0 },
    };
    for (size_t i = 0; i < sizeof(c) / sizeof(c[0]); i++)
        CHECK(kar_cue_count(a, b, 2, c[i].t) == c[i].want, "count-in at %u: %d (want %d)",
              c[i].t, kar_cue_count(a, b, 2, c[i].t), c[i].want);
    CHECK(kar_cue_count(a, b, 0, 0) == 0, "no lyrics, no count-in");
    {   /* the TV's: an intro, a short gap, a long one; a title card isn't singing */
        static const uint32_t ga[] = { 3600, 8000, 15000 }, gb[] = { 6000, 9000, 16000 };
        uint32_t br[KAR_BREAKS][2];
        CHECK(kar_breaks(ga, gb, 3, 0, br) == 2 && br[0][0] == 0 && br[0][1] == 12000 && br[1][0] == 30000 && br[1][1] == 50000,
              "breaks: the intro and the long gap (%u-%u)", br[1][0], br[1][1]);
        CHECK(kar_breaks(ga, gb, 3, 1, br) == 1 && br[0][1] == 50000 && kar_breaks(ga, gb, 0, 0, br) == 0, "after a title card");
        static uint32_t la[40], lb[40];
        for (uint32_t i = 0; i < 40; i++) { la[i] = (i + 1) * 6000; lb[i] = la[i] + 300; }
        CHECK(kar_breaks(la, lb, 40, 0, br) == KAR_BREAKS, "never more than fit");
    }
    const uint32_t ta[2] = { 390, 4000 }, tb[2] = { 960, 5000 };       /* a title card at 1.3 s, then the first line */
    CHECK(kar_cue_count(ta, tb, 2, 0) == 0 && kar_cue_count(ta, tb, 2, 3000) == 7, "title card: no count-in; the line after: %d",
          kar_cue_count(ta, tb, 2, 3000));

    mkdir_p("build/pads"); mkdir_p("build/pads/songs");
    kar_t *k = kar_create("build/pads", NULL, 0);
    drain(k);
    static int16_t mic[2 * 128], out[2 * 128];
    char pb[96];
    float db = 0.0f;
    int clip = -1, gate = -9;
    for (int i = 0; i < 128; i++) mic[2 * i] = mic[2 * i + 1] = (int16_t)(i & 16 ? 6000 : -6000);   /* -14.7 dBFS */
    for (int i = 0; i < 40; i++) rt_render(k, mic, out, 128);
    rt_get(k, "pads", pb, sizeof(pb));
    sscanf(pb, "%f|%d|%d", &db, &clip, &gate);
    CHECK(db > -17.0f && db < -12.0f && clip == 0 && gate == -1, "mic -14.7 dBFS: %s", pb);
    {   /* 13 fields; the feedback warnings (11th) are 0 for a square wave (it has harmonics), the music's cut (12th) 0,
         * speaker mode didn't turn itself on (13th) */
        CHECK(pad_field(pb, 14) > -9e8 && pad_field(pb, 15) < -9e8 && pad_field(pb, 10) == 0 && pad_field(pb, 11) == 0.0 && pad_field(pb, 12) == 0 && pad_field(pb, 13) == -1,
              "pads: 15 fields, no warnings, no gap (%s)", pb);
    }
    mic[10] = 32767;
    rt_render(k, mic, out, 128);
    mic[10] = 6000;
    rt_get(k, "pads", pb, sizeof(pb));
    sscanf(pb, "%f|%d", &db, &clip);
    CHECK(clip == 1, "a full-scale sample shows a clip: %s", pb);
    memset(mic, 0, sizeof(mic));
    for (int i = 0; i < 400; i++) rt_render(k, mic, out, 128);     /* 1.16 s */
    rt_get(k, "pads", pb, sizeof(pb));
    sscanf(pb, "%f|%d", &db, &clip);
    CHECK(clip == 0 && db < -30.0f, "a second later: no clip, meter fallen (300 ms): %s", pb);
    {   /* the tuner reading: a steady 446 Hz is 23.5 cents sharp of A */
        const float hz = 446.0f;
        double ph = 0.0;
        float cents = 0.0f;
        int voiced = 0;
        for (int b = 0; b < 200; b++) {
            for (int i = 0; i < 128; i++, ph += hz / 44100.0) mic[2 * i] = mic[2 * i + 1] = (int16_t)(8000.0 * sin(2.0 * 3.14159265 * ph));
            rt_render(k, mic, out, 128);
        }
        rt_get(k, "pads", pb, sizeof(pb));
        sscanf(pb, "%*f|%*d|%*d|%*u|%d|%f", &voiced, &cents);
        CHECK(voiced == 1 && cents > 19.0f && cents < 28.0f, "tuner: 446 Hz reads %.1f cents (want 23.5): %s", cents, pb);
        memset(mic, 0, sizeof(mic));
    }
    rt_set(k, "speaker", "1");
    rt_render(k, mic, out, 128);
    rt_get(k, "pads", pb, sizeof(pb));
    sscanf(pb, "%f|%d|%d", &db, &clip, &gate);
    CHECK(gate == 0 || gate == 1, "speaker mode reports the gate: %s", pb);
    kar_destroy(k);
}

/* the engine end to end: a song with a drawn and wiped line shows ink */
static void test_lyrics_engine(void)
{
    printf("lyrics, engine\n");
    mkdir_p("build/lyr"); mkdir_p("build/lyr/songs");
    copy_file("tests/fixtures/songs/Loose Test - Pair.mp3", "build/lyr/songs/Lyric Test.mp3");
    FILE *f = fopen("build/lyr/songs/Lyric Test.cdg", "wb");
    uint8_t p[CDG_PACKET];
    int pre[2] = { 0, 0 };
    for (int i = 0; i < 300; i++) {                       /* 1 s */
        if (i == 0) pk_palette(p);
        else if (i == 1) pk(p, 1, pre, 2);
        else if (i >= 10 && i < 40) pk_letter(p, 0, 1, 8, i - 6);
        else if (i >= 150 && i < 170) pk_letter(p, 1 ^ 2, 0, 8, i - 146);
        else memset(p, 0, sizeof(p));
        if (f) fwrite(p, 1, sizeof(p), f);
    }
    if (f) fclose(f);
    kar_t *k = kar_create("build/lyr", NULL, 0);
    drain(k);
    char b[LYR_TEST_MAX];
    CHECK(rt_get(k, "lyrics", b, sizeof(b)) > 0 && strstr(b, "|0|"), "no song: no lyrics (%s)", b);
    rt_set(k, "play_song", "0");
    drain(k);
    int16_t out[256];
    for (int i = 0; i < 300; i++) { rt_render(k, NULL, out, 128); if (i % 8 == 0) kar_worker_step(k); }   /* ~0.87 s */
    drain(k);
    CHECK(rt_get(k, "lyrics", b, sizeof(b)) > 0 && strstr(b, "|1|") && strchr(b, '/'), "lyrics show: %.40s", b);
    {   /* the pads: singing (the wipe at 0.5 s, still fresh), so no count-in; the line is part sung */
        char pb[96];
        int cue = -9, prog = -9;
        const char *f = pb;
        CHECK(rt_get(k, "pads", pb, sizeof(pb)) > 0, "pads %s", pb);
        for (int i = 0; i < 6 && f; i++) { f = strchr(f, '|'); if (f) f++; }
        if (f) sscanf(f, "%d|%d", &cue, &prog);
        CHECK(cue == 0 && prog > 550 && prog < 750, "pads while singing: cue %d, line %d/1000 (%s)", cue, prog, pb);
    }
    {   /* the browser's copy */
        FILE *w = fopen("build/lyr/now-playing.cdg", "rb");
        long sz = -1;
        if (w) { fseek(w, 0, SEEK_END); sz = ftell(w); fclose(w); }
        CHECK(sz == 300 * CDG_PACKET, "now-playing.cdg written (%ld bytes)", sz);
        CHECK(rt_get(k, "state", state_probe, sizeof(state_probe)) > 0 && strstr(state_probe, "\"cdg\":\"") &&
              !strstr(state_probe, "\"cdg\":\"0\""), "state names it");
    }
    char key[32];
    snprintf(key, sizeof(key), "lyrics:%lu", strtoul(b, NULL, 10));
    CHECK(rt_get(k, key, b, sizeof(b)) == 1 && b[0] == '=', "same rev: \"=\"");
    rt_set(k, "seek", "0");
    rt_render(k, NULL, out, 128);
    drain(k);
    CHECK(rt_get(k, "lyrics", b, sizeof(b)) > 0 && strstr(b, "|0|"), "seek to the start: replayed, nothing drawn yet (%.20s)", b);
    {   /* at the start, the line half a second away: too close to the start to count in */
        char pb[96];
        int cue = -9, prog = -9;
        const char *f = pb;
        rt_get(k, "pads", pb, sizeof(pb));
        for (int i = 0; i < 6 && f; i++) { f = strchr(f, '|'); if (f) f++; }
        if (f) sscanf(f, "%d|%d", &cue, &prog);
        CHECK(cue == 0 && prog == -1, "pads at the start: cue %d, line %d (%s)", cue, prog, pb);
    }
    kar_destroy(k);
}

/* a disc with a title card, dashes counting down to its one verse (12 to 18 s), and the card again at
 * the end: the pads count in to the verse, and somebody who sings just the verse sang all the words */
static void test_score_breaks(void)
{
    printf("score, breaks in a disc\n");
    mkdir_p("build/breaks"); mkdir_p("build/breaks/songs");
    remove("build/breaks/scores.txt");
    enum { SECS = 23, N = SECS * CDG_RATE };
    FILE *f = fopen("build/breaks/songs/Break Test.mp3", "wb");                /* silence: 8 kHz mono WAV (the decoder looks inside) */
    const uint32_t bytes = SECS * 8000 * 2;
    const uint32_t h[11] = { 0x46464952, 36 + bytes, 0x45564157, 0x20746d66, 16, 1 | 1 << 16, 8000, 16000, 2 | 16 << 16, 0x61746164, bytes };
    static const uint8_t quiet[16000];
    if (f) { fwrite(h, 4, 11, f); for (int i = 0; i < SECS; i++) fwrite(quiet, 1, sizeof(quiet), f); fclose(f); }
    static uint8_t d[N][CDG_PACKET];
    memset(d, 0, sizeof(d));
    const int pre[2] = { 0, 0 };
    pk_palette(d[0]);
    pk(d[1], 1, pre, 2);
    for (int i = 0; i < 30; i++) {
        for (int e = 0; e < 2; e++) {                                           /* the card, at the start and at the end */
            pk_letter(d[10 + i + e * 20 * CDG_RATE], 0, 1, 5, 10 + i);
            pk_letter(d[400 + 5 * i + e * 20 * CDG_RATE], 1 ^ 2, 0, 5, 10 + i);
        }
        pk_letter(d[1010 + i], 0, 1, 8, 10 + i);                               /* the verse, drawn early */
        pk_letter(d[12 * CDG_RATE + 60 * i], 1 ^ 2, 0, 8, 10 + i);             /* and sung, 6 s */
    }
    pk(d[1000], 1, pre, 2);
    pk(d[19 * CDG_RATE], 1, pre, 2);
    for (int i = 0; i < 6; i++) { pk_dash(d[1050 + i], 0, 1, 2, 20 + i); pk_dash(d[(5 + i) * CDG_RATE], 1 ^ 2, 0, 2, 20 + i); }
    f = fopen("build/breaks/songs/Break Test.cdg", "wb");
    if (f) { fwrite(d, 1, sizeof(d), f); fclose(f); }

    kar_t *k = kar_create("build/breaks", NULL, 0);
    drain(k);
    rt_set(k, "play_song", "0");
    drain(k);
    static int16_t out[256];
    rt_render(k, NULL, out, 128);
    drain(k);
    double ph = 0.0;
    char pb[96];
    int cue = -9, prog = -9, r[6];
    sing(k, 0.0, 8L * 44100 + 22050, &ph);                                      /* 8.5 s: a dash just went, the verse is 3.5 s off */
    rt_get(k, "pads", pb, sizeof(pb));
    sscanf(pb, "%*f|%*d|%*d|%*u|%*d|%*f|%d|%d", &cue, &prog);
    CHECK(cue == 7 && prog == -1, "dashes: the pads count in to the verse: %d (want 7), no line being sung: %d", cue, prog);
    sing(k, 0.0, 3L * 44100 + 22050, &ph);
    sing(k, 220.0, 6L * 44100, &ph);
    sing(k, 0.0, 20L * 44100, &ph);                                             /* the card again, and the end */
    CHECK(score_of(k, r) == 0 && r[0] == 1 && r[3] >= 97, "sang just the verse: %d%% of the words (score %d, in tune %d)", r[3], r[1], r[2]);
    printf("  sang just the verse: %d%% of the words\n", r[3]);
    kar_destroy(k);
}

/* a line being drawn tile by tile is shown once it holds still, not half-built */
static void test_lyrics_settle(void)
{
    printf("lyrics, layout settles\n");
    mkdir_p("build/settle"); mkdir_p("build/settle/songs");
    copy_file("tests/fixtures/songs/Loose Test - Pair.mp3", "build/settle/songs/Settle Test.mp3");
    FILE *f = fopen("build/settle/songs/Settle Test.cdg", "wb");
    uint8_t p[CDG_PACKET];
    int pre[2] = { 0, 0 };
    for (int i = 0; i < 300; i++) {
        if (i == 0) pk_palette(p);
        else if (i == 1) pk(p, 1, pre, 2);
        else if (i >= 10 && i < 70 && (i - 10) % 3 == 0) pk_tile(p, 0, 1, 8, 4 + (i - 10) / 3);   /* 20 tiles, one every 10 ms */
        else memset(p, 0, sizeof(p));
        if (f) fwrite(p, 1, sizeof(p), f);
    }
    if (f) fclose(f);
    kar_t *k = kar_create("build/settle", NULL, 0);
    drain(k);
    rt_set(k, "play_song", "0");
    drain(k);
    int16_t out[256];
    char b[LYR_TEST_MAX];
    int blocks_run = 0, revs_during = 0, last_rev = -1, ink_mid = -1;
    for (; blocks_run < 190; blocks_run++) {                                  /* ~0.55 s of song */
        rt_render(k, NULL, out, 128);
        if (blocks_run % 2 == 0) kar_worker_step(k);
        if (blocks_run % 8 == 7 && rt_get(k, "lyrics", b, sizeof(b)) > 0) {
            const int rev = atoi(b);
            if (blocks_run < 100 && last_rev >= 0 && rev != last_rev) revs_during++;      /* drawing runs to ~0.2 s: 69 blocks */
            if (blocks_run >= 63 && blocks_run < 72) ink_mid = strstr(b, "|1|") != NULL;
            last_rev = rev;
        }
    }
    drain(k);
    CHECK(ink_mid == 0 && revs_during == 0, "half-built line not shown: ink at 0.2 s %d, %d redraws while drawing", ink_mid, revs_during);
    CHECK(rt_get(k, "lyrics", b, sizeof(b)) > 0 && strstr(b, "|1|") && strchr(b, '/'), "then the finished line shows: %.30s", b);
    kar_destroy(k);
}

/* ---------------------------------------------------------------- queue and meters */
static const char *queue_of(kar_t *k)
{
    static char b[256];
    if (rt_get(k, "queue", b, sizeof(b)) < 0) b[0] = '\0';
    return b;
}

static void blocks(kar_t *k, const int16_t *mic, long n)
{
    int16_t out[2 * 128];
    for (long i = 0; i < n; i++) rt_render(k, mic, out, 128);
}

#define GAP_BLOCKS (KAR_QUEUE_GAP_S * 44100 / 128)

/* render until the song has just ended */
static void to_end(kar_t *k)
{
    for (int i = 0; i < 8000 && !(status_f(k, 8) == 1.0f); i++) blocks(k, NULL, 1);
}

static void test_queue(void)
{
    printf("queue\n");
    mkdir_p("build/queue"); mkdir_p("build/queue/songs");
    const char *src = "tests/fixtures/songs/Loose Test - Pair";
    const char *const names[3] = { "aa", "bb", "cc" };
    for (int i = 0; i < 3; i++) {
        char from[256], to[256];
        snprintf(from, sizeof(from), "%s.mp3", src); snprintf(to, sizeof(to), "build/queue/songs/%s.mp3", names[i]); copy_file(from, to);
        snprintf(from, sizeof(from), "%s.CDG", src); snprintf(to, sizeof(to), "build/queue/songs/%s.cdg", names[i]); copy_file(from, to);
    }
    kar_t *k = kar_create("build/queue", NULL, 0);
    CHECK(k != NULL, "create");
    if (!k) return;
    drain(k);
    blocks(k, NULL, 1);
    const int allocs = g_rt_allocs;
    static char state[65536];

    CHECK(strcmp(queue_of(k), "0|-1|") == 0, "empty queue: %s", queue_of(k));
    CHECK(rt_set(k, "queue_add", "1|aa") != 0 && rt_set(k, "queue_add", "9|aa") != 0 && rt_set(k, "queue_add", "1") != 0 &&
          rt_set(k, "queue_next", "1") != 0, "refuses a mismatch, and next on an empty queue");
    CHECK(rt_set(k, "queue_add", "1|bb") == 0 && strcmp(queue_of(k), "1|-1|bb") == 0, "add: %s", queue_of(k));
    drain(k);
    blocks(k, NULL, 4);
    CHECK(status_f(k, 6) < 0.0f, "nothing loaded: adding doesn't start it");

    /* Play with nothing loaded starts the queue */
    rt_set(k, "transport", "toggle");
    drain(k);
    blocks(k, NULL, 4);
    CHECK(status_f(k, 6) == 1.0f && status_f(k, 1) == 1.0f && strcmp(queue_of(k), "0|-1|") == 0, "Play starts the queued song: %s", queue_of(k));

    /* order: move up, remove, stale positions refused */
    rt_set(k, "queue_add", "0|aa");
    rt_set(k, "queue_add", "2|cc");
    rt_set(k, "queue_add", "0|aa");
    CHECK(rt_set(k, "queue_up", "1|2") == 0 && strcmp(queue_of(k), "3|-1|cc") == 0, "queue_up: %s", queue_of(k));
    CHECK(rt_set(k, "queue_remove", "0|0") != 0 && rt_set(k, "queue_remove", "5|0") != 0 && rt_set(k, "queue_up", "1|2") != 0,
          "a position that no longer holds that song is left alone");
    CHECK(rt_set(k, "queue_remove", "2|0") == 0, "remove the last");
    CHECK(rt_get(k, "state", state, sizeof(state)) > 0 && strstr(state, "\"queue\":\"2,0\"") && strstr(state, "\"queueIn\":\"-1\""), "state: %s", strstr(state, "\"queue"));

    /* the song ends: the count, then the next one */
    to_end(k);
    CHECK(status_f(k, 8) == 1.0f && strcmp(queue_of(k), "2|10|cc") == 0, "ended, counting: %s", queue_of(k));
    blocks(k, NULL, GAP_BLOCKS - 100);
    drain(k);
    CHECK(status_f(k, 6) == 1.0f && strncmp(queue_of(k), "2|", 2) == 0, "still waiting: %s", queue_of(k));
    blocks(k, NULL, 200);
    drain(k);
    blocks(k, NULL, 4);
    CHECK(status_f(k, 6) == 2.0f && status_f(k, 1) == 1.0f && strcmp(queue_of(k), "1|-1|aa") == 0, "the next one starts: song %.0f, %s", status_f(k, 6), queue_of(k));

    /* Stop cancels the count and keeps the queue; Play then replays the song */
    to_end(k);
    CHECK(strcmp(queue_of(k), "1|10|aa") == 0, "counting again: %s", queue_of(k));
    rt_set(k, "transport", "stop");
    blocks(k, NULL, GAP_BLOCKS + 100);
    drain(k);
    blocks(k, NULL, 4);
    CHECK(status_f(k, 6) == 2.0f && strcmp(queue_of(k), "1|-1|aa") == 0, "Stop: no count, still queued: %s", queue_of(k));
    CHECK(rt_set(k, "queue_add", "1|bb") == 0 && strcmp(queue_of(k), "2|-1|aa") == 0, "adding doesn't restart a cancelled count");
    rt_set(k, "transport", "toggle");
    blocks(k, NULL, 4);
    drain(k);
    blocks(k, NULL, 4);
    CHECK(status_f(k, 6) == 2.0f && status_f(k, 1) == 1.0f && strcmp(queue_of(k), "2|-1|aa") == 0, "then Play replays: %s", queue_of(k));

    /* Play while counting skips the wait */
    to_end(k);
    rt_set(k, "transport", "toggle");
    drain(k);
    blocks(k, NULL, 4);
    CHECK(status_f(k, 6) == 0.0f && strcmp(queue_of(k), "1|-1|bb") == 0, "Play skips the wait: song %.0f, %s", status_f(k, 6), queue_of(k));

    /* queued after the last one finished: it follows on */
    rt_set(k, "queue_clear", "1");
    CHECK(strcmp(queue_of(k), "0|-1|") == 0, "clear");
    to_end(k);
    rt_set(k, "queue_add", "2|cc");
    CHECK(strcmp(queue_of(k), "1|10|cc") == 0, "added after the end: counts: %s", queue_of(k));
    rt_set(k, "play_song", "1");
    drain(k);
    blocks(k, NULL, 4);
    CHECK(status_f(k, 6) == 1.0f && strcmp(queue_of(k), "1|-1|cc") == 0, "a song picked by hand stops the count: %s", queue_of(k));

    /* a delete moves the library: the queue follows the files, and drops the one that went */
    rt_set(k, "queue_add", "0|aa");
    rt_set(k, "queue_add", "1|bb");
    CHECK(rt_set(k, "delete_song", "0|aa") == 0, "delete aa");
    drain(k);
    blocks(k, NULL, 4);
    drain(k);
    CHECK(strcmp(queue_of(k), "2|-1|cc") == 0 && rt_get(k, "state", state, sizeof(state)) > 0 && strstr(state, "\"queue\":\"1,0\""),
          "after the delete: %s %s", queue_of(k), strstr(state, "\"queue"));
    CHECK(rt_set(k, "queue_next", "1") == 0, "next");
    drain(k);
    blocks(k, NULL, 4);
    CHECK(status_f(k, 6) == 1.0f, "next starts cc, now song 1: %.0f", status_f(k, 6));

    /* full */
    rt_set(k, "queue_clear", "1");
    int added = 0;
    for (int i = 0; i < KAR_QUEUE_MAX + 3; i++) added += rt_set(k, "queue_add", "0|bb") == 0;
    CHECK(added == KAR_QUEUE_MAX, "holds %d, took %d", KAR_QUEUE_MAX, added);
    CHECK(rt_get(k, "state", state, sizeof(state)) > 0 && state[strlen(state) - 1] == '}', "state with a full queue");
    rt_set(k, "queue_clear", "1");

    /* meters: nothing until watched, then a fixed-size line; watching changes no rev */
    remove("build/queue/meters.txt");
    drain(k);
    FILE *f = fopen("build/queue/meters.txt", "rb");
    CHECK(f == NULL, "no meters.txt unless watched");
    if (f) fclose(f);
    blocks(k, NULL, 4);
    char poll0[64], poll1[64];
    rt_set(k, "transport", "pause");
    blocks(k, NULL, 4);
    rt_get(k, "rui_poll", poll0, sizeof(poll0));
    CHECK(rt_set(k, "watch", "1") == 0, "watch");
    rt_get(k, "rui_poll", poll1, sizeof(poll1));
    CHECK(strcmp(poll0, poll1) == 0, "watch doesn't bump rev: %s %s", poll0, poll1);
    rt_set(k, "transport", "play");
    int16_t mic[2 * 128];
    for (int i = 0; i < 128; i++) mic[2 * i] = mic[2 * i + 1] = (int16_t)(i % 64 < 32 ? 16000 : -16000);
    blocks(k, mic, 100);
    nap_ms(KAR_METER_MS + 20);
    drain(k);
    char line[KAR_METER_BYTES * 2 + 1] = "";
    f = fopen("build/queue/meters.txt", "rb");
    size_t got = f ? fread(line, 1, sizeof(line) - 1, f) : 0;
    if (f) fclose(f);
    line[got] = '\0';
    unsigned seq = 0;
    float mdb = -999, cents, midi, trk, odb;
    int clip, gate, voiced;
    const int fields = sscanf(line, "%u|%f|%d|%d|%d|%f|%f|%f|%f", &seq, &mdb, &clip, &gate, &voiced, &cents, &midi, &trk, &odb);
    CHECK(got == KAR_METER_BYTES && fields == 9 && seq > 0 && mdb > -12.0f && mdb < 1.0f && gate == -1 && trk > -30.0f && odb > -30.0f,
          "meters.txt (%d bytes): %s", (int)got, line);
    blocks(k, mic, (KAR_WATCH_S + 1) * 44100 / 128);        /* no further "watch": it stops */
    nap_ms(KAR_METER_MS + 20);
    drain(k);
    remove("build/queue/meters.txt");
    nap_ms(KAR_METER_MS + 20);
    drain(k);
    f = fopen("build/queue/meters.txt", "rb");
    CHECK(f == NULL, "stops writing once nobody watches");
    if (f) fclose(f);

    CHECK(g_rt_allocs == allocs, "no allocation on the audio thread (%d)", g_rt_allocs - allocs);
    kar_destroy(k);
}

/* ================================================================ MIDI karaoke */
/* ---------------------------------------------------------------- notes: the tune, and how well it is sung */
/* feed a list as sung(t) would sing it: off semitones away, only while on; returns the share */
static int kn_sing(const kar_note *a, int n, float off, uint32_t from_ms, uint32_t to_ms, float tol, kn_acc *st)
{
    for (uint32_t t = from_ms; t < to_ms; t += 3) {
        int j = 0;
        while (j < n && a[j].t1 <= t) j++;
        const int on = j < n && a[j].t0 <= t;
        kn_feed(st, a, n, t, 0.003f, on, on, on ? 60.0f + (float)a[j].pitch + off : 0.0f, tol);
    }
    return kn_score(st, 0.0f);
}

/* sing a chart's tune (off semitones away, the song shifted by key) into the engine to the song's end */
static void sing_tune(kar_t *k, const kar_note *a, int n, double off, double skip_ms)
{
    static int16_t mic[2 * 128], out[2 * 128];
    double ph = 0.0;
    char st[256];
    for (long b = 0; b < 30 * 44100 / 128; b++) {
        double hz = 0.0;
        rt_get(k, "status", st, sizeof(st));
        const double ms = status_f(k, 2) * 1000.0;
        for (int i = 0; i < n; i++)
            if (ms >= a[i].t0 && ms < a[i].t1 && ms >= skip_ms) hz = 440.0 * pow(2.0, (60.0 + a[i].pitch + off - 69.0) / 12.0);
        for (int i = 0; i < 128; i++, ph += hz / 44100.0) {
            const double s = hz > 0.0 ? 6000.0 * sin(2.0 * M_PI * ph) + 3000.0 * sin(4.0 * M_PI * ph) + 1500.0 * sin(6.0 * M_PI * ph) : 0.0;
            mic[2 * i] = mic[2 * i + 1] = (int16_t)s;
        }
        rt_render(k, mic, out, 128);
        if ((b & 7) == 0) kar_worker_step(k);
        const char *f = st;
        for (int j = 0; j < 8 && f; j++) { f = strchr(f, '|'); if (f) f++; }
        if (f && atoi(f) == 1) return;
    }
}

static int notes_of(kar_t *k, int *r, char *level)          /* as score_of, then notes and the level */
{
    char b[96];
    level[0] = '\0';
    return rt_get(k, "score", b, sizeof(b)) > 0 &&
           sscanf(b, "%d|%d|%d|%d|%d|%d|%d|%15[^|]", &r[0], &r[1], &r[2], &r[3], &r[4], &r[5], &r[6], level) == 8 ? 0 : -1;
}

/* speaker mode turning itself on: the engine in a room. The song is noise that comes and goes, like a drum kit; the
 * mic gets a voice of its own and, through `path`, what went out 13 ms ago. Seconds until speaker mode is on, or -1. */
static double room(kar_t *k, double secs, float path)
{
    static int16_t ring[2 * 1024], out[2 * 128], mic[2 * 128];
    char b[16];
    memset(ring, 0, sizeof(ring));
    unsigned w = 0, seed = 7;
    double ph = 0.0;
    for (int blk = 0; blk < (int)(secs * 44100 / 128); blk++) {
        for (int i = 0; i < 128; i++) {
            const int16_t *o = &ring[2 * ((w + (unsigned)i - 573u) & 1023u)];
            ph += (196.0 + 6.0 * sin(blk * 0.02)) / 44100.0;
            ph -= floor(ph);
            seed = seed * 1664525u + 1013904223u;
            const float voice = (blk / 300) % 3 ? (float)(ph - 0.5) * 4000.0f : 0.0f;
            mic[2 * i] = mic[2 * i + 1] = (int16_t)(0.5f * path * (float)(o[0] + o[1]) + voice + (float)(seed >> 28));
        }
        rt_render(k, mic, out, 128);
        for (int i = 0; i < 128; i++) { const unsigned j = (w + (unsigned)i) & 1023u; ring[2 * j] = out[2 * i]; ring[2 * j + 1] = out[2 * i + 1]; }
        w += 128;
        for (int i = 0; i < 8; i++) kar_worker_step(k);
        if (rt_get(k, "speaker", b, sizeof(b)) > 0 && b[0] == '1') return blk * 128 / 44100.0;
    }
    return -1.0;
}

static void test_speaker_auto(void)
{
    printf("speaker mode by itself\n");
    mkdir_p("build/bleed"); mkdir_p("build/bleed/songs");
    FILE *f = fopen("build/bleed/songs/kit.txt", "wb");
    if (!f) { CHECK(0, "can't write build/bleed"); return; }
    fprintf(f, "#TITLE:Kit\n#ARTIST:Test\n#MP3:kit.wav\n#BPM:150\n#GAP:1000\n: 0 8 0 la\n: 10 8 2 la\nE\n");
    fclose(f);
    f = fopen("build/bleed/songs/kit.wav", "wb");
    if (!f) { CHECK(0, "can't write build/bleed"); return; }
    const uint32_t rate = 11025, frames = 40 * rate, bytes = frames * 2;
    const uint32_t h[11] = { 0x46464952u, 36 + bytes, 0x45564157u, 0x20746d66u, 16, 0x00010001u, rate, rate * 2, 0x00100002u, 0x61746164u, bytes };
    fwrite(h, 4, 11, f);
    unsigned seed = 3;
    for (uint32_t i = 0; i < frames; i++) {
        seed = seed * 1664525u + 1013904223u;
        const int16_t v = (int16_t)((float)(int)seed / 2147483648.0f * 9000.0f * expf(-(float)(i % (rate / 2)) / (0.15f * (float)rate)));
        fwrite(&v, 2, 1, f);
    }
    fclose(f);

    kar_t *k = kar_create("build/bleed", "build/bleed/songs", 0);
    char b[8192];
    drain(k);
    rt_set(k, "play_song", "0");
    drain(k);
    const int allocs = g_rt_allocs;
    rt_set(k, "jack", "0");
    double t = room(k, 25.0, 0.0f);
    CHECK(t < 0.0, "headphones: it stays off (on after %.1f s)", t);
    rt_set(k, "seek", "0");
    t = room(k, 25.0, 0.003f);
    CHECK(t < 0.0, "headphones that leak (-50 dB): it stays off (on after %.1f s)", t);
    rt_set(k, "seek", "0");
    t = room(k, 25.0, 0.06f);
    CHECK(t > 6.0 && t < 16.0 && rt_get(k, "state", b, sizeof(b)) > 0 && has(b, "\"spkWhy\":\"1\""), "loudspeakers in the socket: on after %.1f s", t);
    printf("  loudspeakers heard after %.1f s (peak %.1f, %.1f ms, %.1f dB)\n", t, (double)kar_debug_bleed(k)->last_z,
           (double)kar_debug_bleed(k)->last_ms, (double)kar_debug_bleed(k)->last_db);
    CHECK(rt_get(k, "pads", b, sizeof(b)) > 0 && pad_field(b, 12) == 1, "and the pads' reading says why: %s", b);

    /* the user has the last word, until the socket changes */
    rt_set(k, "speaker", "0");
    rt_set(k, "seek", "0");
    CHECK(room(k, 16.0, 0.06f) < 0.0, "turned off by hand: it stays off");
    rt_set(k, "jack", "0");
    CHECK(rt_get(k, "speaker", b, sizeof(b)) > 0 && b[0] == '0', "the same socket again changes nothing");
    rt_set(k, "jack", "1");
    CHECK(rt_get(k, "speaker", b, sizeof(b)) > 0 && b[0] == '0', "unplugged: the reading alone turns nothing on");
    rt_set(k, "seek", "0");
    t = room(k, 16.0, 0.06f);
    CHECK(t > 0.0 && rt_get(k, "state", b, sizeof(b)) > 0 && has(b, "\"spkWhy\":\"1\""), "but it may listen again: on after %.1f s", t);

    /* what turned itself on isn't restored: it may be headphones next time */
    {
        kar_t *r = kar_create("build/bleed", "build/bleed/songs", 0);
        drain(r);
        rt_set(r, "state", b);
        CHECK(rt_get(r, "speaker", b, sizeof(b)) > 0 && b[0] == '0', "not restored");
        rt_set(r, "speaker", "1");
        rt_get(r, "state", b, sizeof(b));
        rt_set(r, "speaker", "0");
        rt_set(r, "state", b);
        CHECK(rt_get(r, "speaker", b, sizeof(b)) > 0 && b[0] == '1', "the user's own is");
        rt_set(r, "jack", "1");
        rt_set(r, "jack", "0");
        CHECK(rt_get(r, "speaker", b, sizeof(b)) > 0 && b[0] == '1', "and plugging in leaves it on");
        kar_destroy(r);
    }
    rt_set(k, "jack", "0");
    CHECK(rt_get(k, "speaker", b, sizeof(b)) > 0 && b[0] == '0', "plugged in: off again, until the mic says otherwise");

    rt_set(k, "spkauto", "0");
    rt_set(k, "seek", "0");
    CHECK(room(k, 16.0, 0.06f) < 0.0, "not allowed to: it stays off");
    rt_set(k, "spkauto", "1");
    rt_set(k, "seek", "0");
    CHECK(room(k, 16.0, 0.06f) > 0.0, "allowed again: on");
    CHECK(g_rt_allocs == allocs, "no allocation on the audio thread (%d)", g_rt_allocs - allocs);
    kar_destroy(k);
}

/* the loudness profile for the TV's background: which band is loud when, and the base64 */
static void test_viz(void)
{
    printf("viz\n");
    const int sr = 44100, secs = 12, n = sr * secs;
    int16_t *pcm = malloc((size_t)n * 4);
    CHECK(pcm != NULL, "memory");
    if (!pcm) return;
    for (int i = 0; i < n; i++) {                              /* 80 Hz, then 800 Hz, then 6 kHz, 4 s each; the last loud, the first two soft */
        const int part = i / (4 * sr);
        const double f = part == 0 ? 80.0 : part == 1 ? 800.0 : 6000.0, a = part == 2 ? 12000.0 : 6000.0;
        const int16_t v = (int16_t)(a * sin(6.283185307 * f * i / sr));
        pcm[2 * i] = pcm[2 * i + 1] = v;
    }
    viz_t *v = viz_new(sr);
    for (int at = 0; at < n; at += 10000) viz_push(v, pcm + 2 * (size_t)at, n - at < 10000 ? n - at : 10000);   /* in pieces: no seam */
    int cnt = 0;
    uint8_t *d = viz_finish(v, &cnt);
    CHECK(d && cnt == secs * VIZ_HZ, "25 readings a second: %d", cnt);
    if (d && cnt == secs * VIZ_HZ) {
        const uint8_t *a = d + 2 * VIZ_HZ * VIZ_BANDS, *b = d + 6 * VIZ_HZ * VIZ_BANDS, *c = d + 10 * VIZ_HZ * VIZ_BANDS;    /* mid-way through each part */
        CHECK(a[0] > 200 && a[1] < 60 && a[2] < 60, "80 Hz is bass: %d %d %d", a[0], a[1], a[2]);
        CHECK(b[1] > 200 && b[0] < 80 && b[2] < 80, "800 Hz is middle: %d %d %d", b[0], b[1], b[2]);
        CHECK(c[2] > 200 && c[0] < 60 && c[1] < 100, "6 kHz is top: %d %d %d", c[0], c[1], c[2]);
        char *j = viz_json(d, cnt);
        CHECK(j && strncmp(j, "\"hz\":25,\"d\":\"", 13) == 0 && strlen(j) == 13 + (size_t)cnt * VIZ_BANDS / 3 * 4 + 1, "base64 json: %.30s", j ? j : "(none)");
        free(j);
    }
    free(d);
    /* too short, silent, or nothing */
    v = viz_new(sr);
    viz_push(v, pcm, sr / 2);
    d = viz_finish(v, &cnt);
    CHECK(d == NULL && cnt == 0, "half a second is not a profile");
    memset(pcm, 0, (size_t)n * 4);
    v = viz_new(sr);
    viz_push(v, pcm, n);
    d = viz_finish(v, &cnt);
    int dark = d != NULL;
    for (int i = 0; d && i < cnt * VIZ_BANDS; i++) dark &= d[i] == 0;
    CHECK(dark, "silence stays dark (noise isn't blown up)");
    free(d);
    char *e = viz_json((const uint8_t *)"\1\2\3\4", 1);       /* 3 bytes: one group; no padding needed */
    CHECK(e && strstr(e, "\"AQID\"") != NULL, "base64 of 1,2,3: %s", e ? e : "(none)");
    free(e);
    free(pcm);
}

static void test_duel(void)
{
    printf("duel\n");
    char a[DUEL_NAME], b[DUEL_NAME];
    CHECK(duel_names("Ann vs Zoe", a, b) && !strcmp(a, "Ann") && !strcmp(b, "Zoe"), "two names: '%s' '%s'", a, b);
    CHECK(!duel_names("Ann", a, b) && !duel_names("", a, b) && !duel_names(" vs Zoe", a, b) && !duel_names("Ann vs ", a, b) && !duel_names("Elvs", a, b), "one singer");
    CHECK(duel_names("1234567890123456789012345678901234 vs 1234567890123456789012345678901234", a, b) && strlen(a) == 31 && strlen(b) == 31, "long ones are cut");
    /* four verses of four 4 s lines, 0.5 s apart, 5 s between the verses: the mic passes in those */
    uint32_t la[DUEL_LINES], lb[DUEL_LINES], t[DUEL_TURNS], next;
    int n = 0;
    uint32_t at = 10000;
    for (int v = 0; v < 4; v++, at += 4500) for (int i = 0; i < 4; i++, at += 4500) { la[n] = at; lb[n++] = at + 4000; }
    int m = duel_turns(la, lb, n, t);
    CHECK(m == 3 && t[0] == lb[3] + 1000 && t[1] == lb[7] + 1000 && t[2] == lb[11] + 1000, "a verse each: %d swaps, the first at %u", m, m ? t[0] : 0);
    CHECK(duel_side(t, m, 0, &next) == 0 && next == t[0] && duel_side(t, m, t[0] - 1, NULL) == 0 && duel_side(t, m, t[0], &next) == 1 && next == t[1] &&
          duel_side(t, m, t[1], NULL) == 0 && duel_side(t, m, 999999, &next) == 1 && next == 0, "whose turn");
    CHECK(duel_turns(la, lb, 1, t) == 0 && duel_turns(la, lb, 0, t) == 0 && duel_side(t, 0, 5, &next) == 0 && next == 0, "a line or none: nothing to share");
    CHECK(duel_turns(la, lb, 2, t) == 1 && t[0] == lb[0] + 250, "two lines: one each, swapped halfway between them (%u)", t[0]);
    for (n = 0; n < DUEL_LINES; n++) { la[n] = (uint32_t)n * 3000u; lb[n] = la[n] + 3000u; }        /* 25 minutes without a breath */
    m = duel_turns(la, lb, n, t);
    int ok = m > 8 && m <= DUEL_TURNS;
    for (int i = 1; i < m; i++) ok &= t[i] > t[i - 1];
    CHECK(ok, "no pauses at all: still %d swaps, in order", m);
}

/* a line judge fed as the engine does: 3 ms blocks, `good` seconds of each second of singing on the note */
static int walk(kl_walk *w, const uint32_t (*ln)[2], int n, uint32_t from, uint32_t to, float good, const uint32_t *turn, kl_acc *acc, kl_sum *sum, int *q)
{
    int m = 0;
    for (uint32_t t = from; t < to; t += 3) {
        int in = 0;
        const int side = turn && t >= *turn;
        for (int i = 0; i < n; i++) in |= t >= ln[i][0] + 60 && t < ln[i][1] + 60;
        if (in) { sum[side].all += 0.003f; sum[side].got += 0.003f * good; sum[side].voiced += 0.003f; sum[side].tune += 0.003f * good; sum[side].words += 0.003f; sum[side].sung += 0.003f; }
        const int r = kl_feed(w, ln, n, t, side, sum, 1, 0.41f, acc);
        if (r >= 0) q[m++] = r;
    }
    return m;
}

static void test_lines(void)
{
    printf("lines, bonus, stars\n");
    static const uint32_t ln[5][2] = { { 1000, 3000 }, { 3000, 5000 }, { 9000, 11000 }, { 11200, 13000 }, { 13100, 15000 } };
    kl_walk w = { 0 };
    kl_acc a[2] = { { 0 } };
    kl_sum s[2] = { { 0 } };
    int q[8] = { 0 }, n = walk(&w, ln, 5, 0, 16000, 1.0f, NULL, a, s, q);
    CHECK(n == 5 && q[0] == 100 && q[1] == 100 && q[4] == 100 && a[0].lines == 5 && a[0].run == 5 && fabsf(a[0].earned - 4.0f) < 1e-4f,
          "five whole lines: %d judged, %d in a row, earned %.2f (want 1/3 + 2/3 + 3)", n, a[0].run, a[0].earned);
    CHECK(fabsf(kl_length(ln, 5) - 9700.0f) < 0.5f && kl_progress(&w, ln, 5, 9700.0f) == 1.0f, "the song is sung");
    n = walk(&w, ln, 5, 16000, 16100, 1.0f, NULL, a, s, q);
    CHECK(n == 0, "nothing after the last");
    memset(&w, 0, sizeof(w)); memset(a, 0, sizeof(a));
    n = walk(&w, ln, 5, 0, 5500, 0.6f, NULL, a, s, q);
    CHECK(n == 2 && abs(q[0] - 60) <= 1 && a[0].run == 0 && a[0].earned == 0.0f, "60%% of it: %d lines at %d, nothing earned", n, q[0]);
    const float half = kl_progress(&w, ln, 5, 9700.0f);
    CHECK(fabsf(half - 4000.0f / 9700.0f) < 0.01f, "two lines of five: %.2f through", half);
    n = walk(&w, ln, 5, 9900, 16000, 0.9f, NULL, a, s, q);                  /* a jump into the third line */
    CHECK(n == 2 && a[0].lines == 4 && a[0].run == 2, "a line joined partway isn't judged: %d were", n);
    n = walk(&w, ln, 5, 0, 3500, 1.0f, NULL, a, s, q);                      /* back to the top */
    CHECK(n == 1 && q[0] >= 99 && a[0].run == 3, "back to the top: judged afresh (%d)", n);
    memset(&w, 0, sizeof(w)); memset(a, 0, sizeof(a));
    const uint32_t turn = 6000;
    n = walk(&w, ln, 5, 0, 16000, 1.0f, &turn, a, s, q);
    CHECK(n == 5 && a[0].lines == 2 && a[1].lines == 3 && w.judged == 1, "a duel: each their own lines (%d, %d)", a[0].lines, a[1].lines);
    /* without notes: by the key, and nobody singing is a line missed; no words coloured in, no line */
    memset(&w, 0, sizeof(w)); memset(a, 0, sizeof(a)); memset(s, 0, sizeof(s));
    static const uint32_t one[1][2] = { { 0, 4000 } };
#define LINE(v, tn, wo, su) (memset(&w, 0, sizeof(w)), memset(s, 0, sizeof(s)), kl_feed(&w, one, 1, 150, 0, s, 0, 0.41f, a), \
        s[0] = (kl_sum){ 0, 0, v, tn, wo, su }, w.last = 4390, kl_feed(&w, one, 1, 4400, 0, s, 0, 0.41f, a))
    CHECK(LINE(4.0f, 3.9f, 4.0f, 4.0f) == 100 && LINE(4.0f, 1.64f, 4.0f, 4.0f) == 0 && LINE(0.0f, 0.0f, 4.0f, 0.0f) == 0 && LINE(0.0f, 0.0f, 0.0f, 0.0f) == -1,
          "by the key: in tune, any old note, silence, no words");
    CHECK(LINE(1.4f, 1.4f, 4.0f, 1.4f) == 50, "half the words that count: half a line (%d)", LINE(1.4f, 1.4f, 4.0f, 1.4f));
#undef LINE
    const kl_acc all = { 10, 10, 9.0f }, none = { 10, 0, 0.0f }, no = { 0, 0, 0.0f };
    CHECK(kl_bonus(&all, 60) == 9 && kl_bonus(&all, 100) == 0 && kl_bonus(&none, 80) == 0 && kl_bonus(&no, 80) == 0 && kl_bonus(&all, -1) == 0, "the bonus: %d on 60", kl_bonus(&all, 60));
    for (int p = 0; p <= 100; p++) if (p + kl_bonus(&all, p) > 100 || kl_bonus(&all, p) < 0) CHECK(0, "bonus past 100 at %d", p);
    CHECK(kl_stars10(0) == 0 && kl_stars10(19.9f) == 9 && kl_stars10(20) == 10 && kl_stars10(59) == 29 && kl_stars10(60) == 30 && kl_stars10(75) == 40 && kl_stars10(89.9f) == 49 &&
          kl_stars10(90) == 50 && kl_stars10(100) == 50, "stars at 20, 40, 60, 75 and 90");
    /* a disc's scraps: short pieces close together are one line, a pause parts them */
    static const uint32_t sa[7] = { 1000, 2000, 3000, 8000, 9000, 20000, 24100 }, sb[7] = { 1800, 2700, 5000, 8500, 12000, 24000, 28000 };
    uint32_t out[7][2];
    n = kl_merge(sa, sb, 7, out);
    CHECK(n == 4 && out[0][0] == 1000 && out[0][1] == 5000 && out[1][0] == 8000 && out[1][1] == 12000 && out[2][1] == 24000, "seven scraps make four lines (%d: %u-%u, %u-%u)", n, out[0][0], out[0][1], out[1][0], out[1][1]);
}

static int lrc_says(const char *text, const char *stem, char *out, size_t cap)           /* "t0-t1 words/..." a line; its "whole" */
{
    char err[80] = "";
    ustar_song *u = lrc_parse((const uint8_t *)text, strlen(text), stem, err, sizeof(err));
    out[0] = '\0';
    if (!u) { snprintf(out, cap, "! %s", err); return -1; }
    size_t n = (size_t)snprintf(out, cap, "%s|%s", u->hdr.artist, u->hdr.title);
    for (int l = 0; l < u->n_lines; l++) {
        const uint32_t a = u->line_first[l], b = u->line_first[l + 1];
        n += (size_t)snprintf(out + n, cap - n, "|%u-%u ", u->notes[a].t0, u->notes[b - 1].t1);
        for (uint32_t i = a; i < b && n < cap; i++) n += (size_t)snprintf(out + n, cap - n, "%s%s", i > a ? "/" : "", ustar_text(u, &u->notes[i]));
        for (uint32_t i = a + 1; i < b; i++) CHECK(u->notes[i].t0 >= u->notes[i - 1].t0 && u->notes[i].t1 > u->notes[i].t0, "words in order");
    }
    const int whole = u->whole;
    ustar_free(u);
    return whole;
}

static void test_lrc(void)
{
    printf("lrc\n");
    char o[2048];
    int w = lrc_says("\xEF\xBB\xBF[ar: The Band ]\r\n[ti:A Song]\r\n[al:x]\r\n\r\n[00:10.00]one two\r\n[00:12.00]three\r\n[00:14.00]\r\n[01:00.5]last one here\r\n", "file", o, sizeof(o));
    CHECK(w == 1 && !strcmp(o, "The Band|A Song|10000-11840 one /two|12000-13840 three|60500-62105 last /one /here"), "lines, an empty one ending the one before: %s", o);
    lrc_says("[00:05]b\n[00:01:50][00:09.250]a\n[00:05.00]translated\n[00:20.00]\xE2\x99\xAA\n[99:00.00] - \n", "Ann - Her Song", o, sizeof(o));
    CHECK(!strcmp(o, "Ann|Her Song|1500-3060 a|5000-6560 b|9250-10810 a"), "repeats in order, no translations or note signs, named by the file: %s", o);
    lrc_says("[offset:+500]\n[00:10.00]sooner\n[00:00.20]at once\n", "x", o, sizeof(o));
    CHECK(has(o, "|0-1560 at /once|9500-"), "the offset brings words forward: %s", o);
    w = lrc_says("[offset:-100]\n[00:30.00]<00:30.00>Word <00:30.40>by <00:31.00>word\n[00:33.00]", "x", o, sizeof(o));
    CHECK(w == 0 && !strcmp(o, "|x|30100-31660 Word /by /word"), "words with their own times: %s", o);
    lrc_says("[00:01.00]this is one very long line of words that could never fit across a little screen at all\n[00:09.00]x", "x", o, sizeof(o));
    CHECK(has(o, "|1000-") && strchr(strchr(strchr(o, '|') + 1, '|') + 1, '|') && has(o, "-8360 "), "a long line is cut in two: %s", o);
    CHECK(lrc_says("just words\n[ar:x]\n[12]\n[1:2:3:4]no\n", "x", o, sizeof(o)) == -1 && has(o, "no timed lines"), "no times: %s", o);
    CHECK(lrc_says("[00:01.00]caf\xE9", "x", o, sizeof(o)) == 1 && has(o, "caf\xC3\xA9"), "Windows-1252: %s", o);
    static char big[70000];                                                  /* junk of every kind: refused or read, never a crash */
    unsigned r = 5;
    for (int k = 0; k < 300; k++) {
        size_t n = 0;
        while (n + 16 < sizeof(big) / (k < 290 ? 100 : 1)) {
            static const char *const bit[] = { "[00:01.00]", "[", "]", "<00:02.00>", "<", ">", "a ", "\n", ":", "9", "[offset:-99999999999]", "\xE2\x99", " ", "[00:00.00]", "word", "[99:59.999]" };
            r = r * 1103515245u + 12345u;
            const char *b = bit[r >> 16 & 15];
            if (n + strlen(b) + 1 >= sizeof(big)) break;
            memcpy(big + n, b, strlen(b));
            n += strlen(b);
        }
        big[n] = '\0';
        char err[80];
        ustar_song *u = lrc_parse((const uint8_t *)big, n, "x", err, sizeof(err));
        CHECK(!u || (u->n_notes > 0 && u->n_lines > 0 && u->line_first[u->n_lines] == (uint32_t)u->n_notes), "junk %d", k);
        if (u && k % 50 == 0) { size_t l; free(ustar_make_cdg(u, &l)); }
        ustar_free(u);
    }

    /* the library and the engine: an Ogg, a FLAC and a WAV with a .lrc or .cdg, loose and zipped */
    const char *dirs[] = { "tests/fixtures/lrc" };
    kar_library *lib = kar_library_scan(dirs, 1);
    static const char *const want[] = { "Fixture - Both", "Fixture - Flac Disc", "Fixture - Ogg Words", "Fixture - Zipped Wav" };
    CHECK(lib && lib->count == 4 && lib->skipped_mp3 == 1, "four songs (%d), one .lrc without times (%d)", lib ? lib->count : -1, lib ? lib->skipped_mp3 : -1);
    for (int i = 0; lib && i < lib->count && i < 4; i++) {
        uint8_t *a, *g;
        size_t al, gl;
        char err[80] = "";
        kar_extra x;
        CHECK(!strcmp(lib->e[i].name, want[i]), "song %d is '%s' (want '%s')", i, lib->e[i].name, want[i]);
        const int rc = kar_song_files_words(&lib->e[i], &a, &al, &g, &gl, &x, err, sizeof(err));
        CHECK(rc == 0 && al > 1000 && gl >= 300 * 24, "'%s' loads: %s", want[i], err);
        if (rc) continue;
        const int text = i >= 2;
        CHECK(text ? x.n_lines == 2 && x.words && !strcmp(x.words, "[[500,1420,[[500,1420,\"one two\"]]],[1500,2880,[[1500,2880,\"three four\"]]]]") : !x.words, "'%s': its words: %s", want[i], x.words ? x.words : "pictures");
        CHECK(!x.notes, "and no tune");
        kar_extra_free(&x);
        free(a);
        free(g);
    }
    kar_library_free(lib);
    mkdir_p("build/lrc");
    kar_t *k = kar_create("build/lrc", "tests/fixtures/lrc", 0);
    drain(k);
    rt_set(k, "cue", "2");
    drain(k);
    CHECK(fabsf(status_f(k, 3) - 3.0f) < 0.1f, "the Ogg plays: %.2f s", status_f(k, 3));
    kar_destroy(k);
}

/* a song's name, tidied: labels and a year in brackets go, nothing else */
static void test_tidy(void)
{
    static const char *const t[][2] = {
        { "Artist: Gerry Rafferty - Title: Baker Street", "Gerry Rafferty - Baker Street" },
        { "Adele - Hello(2015)", "Adele - Hello" },
        { "Adele - Hello (2015)", "Adele - Hello" },
        { "Adele - Hello [1999]", "Adele - Hello" },
        { "VSPH01-102 - Abba - Dancing Queen", "VSPH01-102 - Abba - Dancing Queen" },
        { "artist:Abba - title:  Waterloo (1974)", "Abba - Waterloo" },
        { "Prince - 1999", "Prince - 1999" },
        { "Hello (2015)", "Hello" },
        { "(2015)", "(2015)" },
        { "Abba - (1974)", "Abba - (1974)" },
        { "Song (1873)", "Song (1873)" },
        { "Song (21st Century)", "Song (21st Century)" },
        { "Title:", "Title:" },
        { "Artist: Sting - Fields of Gold (Live 1994)", "Sting - Fields of Gold (Live 1994)" },
        { "Caf\xC3\xA9 - Na\xC3\xAFve (2007)", "Caf\xC3\xA9 - Na\xC3\xAFve" },
        /* names as real files have them */
        { "Chic - Le Freak(1978) Am", "Chic - Le Freak" },
        { "Coldplay - Higher Power(2021) F", "Coldplay - Higher Power" },
        { "The Weeknd - Save Your Tears(2020)C", "The Weeknd - Save Your Tears" },
        { "Elton John & Dua Lipa - Cold Heart(PNAU Remix)2021 Bm", "Elton John & Dua Lipa - Cold Heart(PNAU Remix)" },
        { "Roxette - Listen To Your Heart(Acoustic)1988", "Roxette - Listen To Your Heart(Acoustic)" },
        { "Crowded House - Don't Dream It's Over (Monsters Movie) 2024", "Crowded House - Don't Dream It's Over (Monsters Movie)" },
        { "The Pogues - Fairytale of New York(1987) C", "The Pogues - Fairytale of New York" },
        { "UB40_Many_Rivers_To_Cross_1983_Db_1_", "UB40 Many Rivers To Cross" },
        { "Roy_Orbison_Candy_Man_1961_K2_", "Roy Orbison Candy Man" },
        { "Tones & I ft Major Lazer- Dance Monkey", "Tones & I ft Major Lazer - Dance Monkey" },
        { "Vitamin C", "Vitamin C" },
        { "Plan B - Stay Too Long", "Plan B - Stay Too Long" },
        { "Pink - Try (Live) F", "Pink - Try (Live) F" },
        { "Hip-Hop Hooray", "Hip-Hop Hooray" },
        { "Wham - Last Christmas  1984", "Wham - Last Christmas" },
        { "Van Halen - 1984", "Van Halen - 1984" },
    };
    printf("tidy names\n");
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        char b[128];
        snprintf(b, sizeof(b), "%s", t[i][0]);
        kar_tidy_name(b);
        CHECK(strcmp(b, t[i][1]) == 0, "\"%s\" -> \"%s\" (want \"%s\")", t[i][0], b, t[i][1]);
    }
}

static void test_notes(void)
{
    printf("notes\n");
    CHECK(fabsf(kn_off(69.0f, 9)) < 1e-4f && fabsf(kn_off(57.2f, 9) - 0.2f) < 1e-4f && fabsf(kn_off(80.0f, 9) + 1.0f) < 1e-4f, "any octave will do");
    const kar_note a[] = { { 1000, 2000, 0, USN_NORMAL }, { 2000, 3000, 4, USN_GOLDEN }, { 3500, 4500, 7, USN_FREE }, { 5000, 6000, 12, USN_RAP }, { 6000, 7000, -5, USN_NORMAL } };
    kn_acc s;
#define SUNG(off, f, t, lv) (memset(&s, 0, sizeof(s)), kn_sing(a, 5, off, f, t, kn_level_st[lv], &s))
    CHECK(SUNG(0.0f, 0, 8000, KN_HARD) == 100 && fabsf(s.all - 5.0f) < 0.01f, "all of it: %d of %.2f s (golden twice, freestyle not)", kn_score(&s, 0.0f), (double)s.all);
    CHECK(SUNG(-12.0f, 0, 8000, KN_HARD) == 100, "an octave down: %d", kn_score(&s, 0.0f));
    CHECK(SUNG(2.0f, 0, 8000, KN_EASY) == 100 && SUNG(1.0f, 0, 8000, KN_MEDIUM) == 100, "within the margin");
    CHECK(SUNG(2.0f, 0, 8000, KN_MEDIUM) == 20 && SUNG(1.0f, 0, 8000, KN_HARD) == 20, "outside it only the rap counts: %d", kn_score(&s, 0.0f));
    CHECK(SUNG(0.0f, 2500, 8000, KN_HARD) == 100 && fabsf(s.all - 2.0f) < 0.01f, "joined in the middle of a note: it isn't counted (%.2f s)", (double)s.all);
    memset(&s, 0, sizeof(s));
    kn_sing(a, 5, 0.0f, 0, 1500, 0.5f, &s);
    CHECK(kn_sing(a, 5, 0.0f, 5500, 8000, 0.5f, &s) == 100 && fabsf(s.all - 1.0f) < 0.01f, "nor what a seek jumps over (%.2f s)", (double)s.all);
    memset(&s, 0, sizeof(s));
    for (uint32_t t = 0; t < 8000; t += 3) kn_feed(&s, a, 5, t, 0.003f, 0, 0, 0.0f, 0.5f);
    CHECK(kn_score(&s, 0.0f) == 0 && kn_score(&s, 6.0f) == -1, "silent: %d", kn_score(&s, 0.0f));
#undef SUNG
    char *js = kn_json(a, 2);
    CHECK(js && !strcmp(js, "[[1000,2000,0,0],[2000,3000,4,1]]"), "as JSON: %s", js ? js : "-");
    free(js);

    /* the tune in a MIDI file: the flute's line, not the chords or the bass */
    static const int twinkle[14] = { 0, 0, 7, 7, 9, 9, 7, 5, 5, 4, 4, 2, 2, 0 };
    uint8_t *b;
    size_t len;
    char err[80] = "";
    if (kar_read_file("tests/fixtures/midi/Twinkle Test.kar", &b, &len, 1u << 22) == 0) {
        mk_song *m = mk_parse(b, len, err, sizeof(err));
        int n = 0, same = 0;
        kar_note *t = m ? kn_from_midi(m, &n, NULL) : NULL;
        for (int i = 0; i < 14 && i < n; i++) same += ((t[i].pitch - twinkle[i]) % 12 + 12) % 12 == 0;
        CHECK(n == 42 || n == 43, "Twinkle's tune has its notes (%d)", n);
        CHECK(same == 14, "and they're the tune (%d of 14)", same);
        free(t);
        if (m) {   /* a channel that plays the tune again is found with it; one a fifth above, or one that plays only now and then, is not */
            uint16_t base = 0, got = 0;
            free(kn_from_midi(m, &n, &base));
            CHECK(base && !(base & (base - 1)), "one channel carries the tune (mask %x)", base);
            int lead = 0;
            while (!(base & (1u << lead))) lead++;
            mk_ev *ev = malloc((size_t)m->n_ev * 3 * sizeof(*ev));
            int cnt = 0, few = 0;
            for (int i = 0; i < m->n_ev; i++) {
                ev[cnt++] = m->ev[i];
                if (m->ev[i].ch != lead || (m->ev[i].kind != MK_NOTE_ON && m->ev[i].kind != MK_NOTE_OFF)) continue;
                ev[cnt] = m->ev[i]; ev[cnt++].ch = 13;                                        /* the same notes */
                ev[cnt] = m->ev[i]; ev[cnt].ch = 14; ev[cnt++].a = (uint8_t)(m->ev[i].a + 7); /* a fifth above */
                if (m->ev[i].kind == MK_NOTE_ON && few++ < 6) { ev[cnt] = m->ev[i]; ev[cnt++].ch = 12; }   /* six of them only */
            }
            mk_song dup = *m;
            dup.ev = ev;
            dup.n_ev = cnt;
            free(kn_from_midi(&dup, &n, &got));
            CHECK(got == (uint16_t)(base | (1u << 13)), "the same notes on another channel go with it, a fifth above and a few don't (%x, want %x)", got, base | (1u << 13));
            free(ev);
        }
        if (m) {                                             /* the tune's channel gone: no other one passes for it */
            int lead = -1, hi = -1;
            for (int i = 0; i < m->n_ev; i++) if (m->ev[i].kind == MK_NOTE_ON && m->ev[i].ch != 9 && m->ev[i].a > hi) { hi = m->ev[i].a; lead = m->ev[i].ch; }
            for (int i = 0; i < m->n_ev; i++) if (m->ev[i].ch == lead) m->ev[i].ch = 9;
            t = kn_from_midi(m, &n, NULL);
            CHECK(!t && n == 0, "without it: none (%d)", n);
            free(t);
        }
        mk_free(m);
        free(b);
    }

    /* the engine, on a chart of its own: 12 s of it, 12 notes */
    mkdir_p("build/notes"); mkdir_p("build/notes/songs");
    remove("build/notes/scores.txt"); remove("build/notes/keys.txt");
    static const int tune[12] = { 0, 2, 4, 5, 7, 5, 4, 2, 0, 4, 7, 0 };
    kar_note c[12];
    FILE *f = fopen("build/notes/songs/tune.txt", "wb");
    if (!f) { CHECK(0, "can't write build/notes"); return; }
    fprintf(f, "#TITLE:Tune\n#ARTIST:Test\n#MP3:tune.wav\n#BPM:150\n#GAP:1000\n");       /* 10 beats a second */
    for (int i = 0; i < 12; i++) {
        fprintf(f, ": %d 8 %d la\n%s", i * 10, tune[i], i == 5 ? "- 59\n" : "");
        c[i] = (kar_note){ 1000u + 1000u * (uint32_t)i, 1800u + 1000u * (uint32_t)i, (int16_t)tune[i], USN_NORMAL };
    }
    fprintf(f, "E\n");
    fclose(f);
    f = fopen("build/notes/songs/tune.wav", "wb");
    if (!f) { CHECK(0, "can't write build/notes"); return; }
    {
        const uint32_t rate = 8000, frames = 14 * rate, bytes = frames * 2;
        const uint32_t h[11] = { 0x46464952u, 36 + bytes, 0x45564157u, 0x20746d66u, 16, 0x00010001u, rate, rate * 2, 0x00100002u, 0x61746164u, bytes };
        fwrite(h, 4, 11, f);
        for (uint32_t i = 0; i < frames; i++) { const int16_t v = (int16_t)(300.0 * sin(2.0 * M_PI * 110.0 * i / rate)); fwrite(&v, 2, 1, f); }
        fclose(f);
    }
    kar_t *k = kar_create("build/notes", "build/notes/songs", 0);
    drain(k);
    char o[8192], lv[16];
    int r[7];
    rt_set(k, "cue", "0");
    drain(k);
    const int allocs = g_rt_allocs;
    CHECK(rt_get(k, "level", o, sizeof(o)) > 0 && !strcmp(o, "Medium"), "starts at Medium");
    CHECK(rt_get(k, "state", o, sizeof(o)) > 0 && has(o, "\"hasNotes\":\"1\"") && has(o, "\"level\":\"Medium\""), "state: it has notes");
    rt_set(k, "transport", "play");
    sing_tune(k, c, 12, 0.0, 0.0);
    CHECK(notes_of(k, r, lv) == 0 && r[0] == 1 && r[6] >= 95 && r[1] >= r[6] && r[1] <= 100 && r[4] == -1 && r[5] == 1 && !strcmp(lv, "Medium"),
          "sung right: notes %d, score %d, at %s", r[6], r[1], lv);
    printf("  sung right: notes %d\n", r[6]);
    {
        int bonus = -1, stars = -1;
        CHECK(rt_get(k, "score", o, sizeof(o)) > 0 && sscanf(o, "%*d|%*d|%*d|%*d|%*d|%*d|%*d|%*[^|]|%*d|%*d||%d|%d", &bonus, &stars) == 2 && bonus == r[1] - r[6] && stars == 5, "five stars: %s", o);
    }
    const int medium = r[1];
    drain(k);
    rt_set(k, "transport", "play");
    sing_tune(k, c, 12, -12.0, 7000.0);
    CHECK(notes_of(k, r, lv) == 0 && r[0] == 2 && r[6] >= 45 && r[6] <= 52 && r[4] == medium && r[5] == 0, "half of it, an octave down: notes %d (best %d)", r[6], r[4]);
    printf("  half of it, an octave down: notes %d\n", r[6]);
    rt_set(k, "transport", "play");
    sing_tune(k, c, 12, 2.0, 0.0);
    CHECK(notes_of(k, r, lv) == 0 && r[0] == 3 && r[6] <= 10, "a tone off, at Medium: notes %d", r[6]);
    rt_set(k, "level", "easy");
    CHECK(rt_set(k, "level", "Expert") != 0, "there's no such level");
    rt_set(k, "transport", "play");
    sing_tune(k, c, 12, 2.0, 0.0);
    CHECK(notes_of(k, r, lv) == 0 && r[0] == 4 && r[6] >= 95 && r[4] == -1 && r[5] == 1 && !strcmp(lv, "Easy"), "a tone off, at Easy: notes %d, its own best (%d)", r[6], r[4]);
    drain(k);
    rt_set(k, "level", "Hard");
    rt_set(k, "key", "3");                                   /* the song three up: so is the tune */
    rt_set(k, "transport", "play");
    sing_tune(k, c, 12, 3.0, 0.0);
    CHECK(notes_of(k, r, lv) == 0 && r[0] == 5 && r[6] >= 90 && !strcmp(lv, "Hard"), "the key moved, sung with it, at Hard: notes %d", r[6]);
    printf("  key +3, at Hard: notes %d\n", r[6]);
    const int hard = r[1];
    drain(k);
    /* a duel: the second line is the other singer's, who is three semitones off */
    rt_set(k, "key", "0");
    rt_set(k, "level", "Medium");
    CHECK(rt_get(k, "duel", o, sizeof(o)) > 0 && !strcmp(o, "0"), "no duel: %s", o);
    CHECK(rt_set(k, "duel", "toggle") == 0 && rt_get(k, "singers", o, sizeof(o)) > 0 && !strcmp(o, "Player 1 vs Player 2"), "a duel: %s", o);
    rt_set(k, "transport", "restart");
    blocks(k, NULL, 1);
    CHECK(rt_get(k, "duel", o, sizeof(o)) > 0 && !strncmp(o, "1|0|6", 5) && has(o, "|-1|-1|Player 1|Player 2"), "the first singer's, until 6.9 s: %s", o);
    kar_note d[12];
    memcpy(d, c, sizeof(d));
    for (int i = 6; i < 12; i++) d[i].pitch = (int16_t)(d[i].pitch + 3);
    sing_tune(k, d, 12, 0.0, 0.0);
    int ra = -2, rb = -2;
    CHECK(rt_get(k, "score", o, sizeof(o)) > 0 && sscanf(o, "%*d|%*d|%*d|%*d|%*d|%*d|%*d|%*[^|]|%d|%d", &ra, &rb) == 2 && ra >= 90 && rb >= 0 && rb <= 10 &&
          has(o, "|Player 1 vs Player 2"), "each their own score: %s", o);
    CHECK(notes_of(k, r, lv) == 0 && r[0] == 6 && r[1] == ra && r[4] == -1 && r[5] == 0, "the better one's, and nobody's best");
    printf("  duel: %d against %d\n", ra, rb);
    CHECK(rt_get(k, "duel", o, sizeof(o)) > 0 && !strncmp(o, "1|1|-1|", 7), "the last turn was the second singer's: %s", o);
    CHECK(rt_set(k, "duel", "0") == 0 && rt_get(k, "singers", o, sizeof(o)) == 0, "off again: nobody named");
    rt_set(k, "transport", "play");
    sing_tune(k, d, 12, 0.0, 0.0);
    CHECK(notes_of(k, r, lv) == 0 && r[0] == 7 && r[6] >= 45 && r[6] <= 55 && r[4] == medium, "alone, the same singing is half right (%d), and the best is untouched (%d)", r[6], r[4]);
    drain(k);
    CHECK(g_rt_allocs == allocs, "no allocation on the audio thread (%d)", g_rt_allocs - allocs);
    kar_destroy(k);
    k = kar_create("build/notes", "build/notes/songs", 0);   /* the bests are remembered, each in its place */
    drain(k);
    rt_set(k, "state", "{\"level\":\"Hard\"}");
    rt_set(k, "cue", "0");
    drain(k);
    rt_set(k, "seek", "6.5");
    rt_set(k, "transport", "play");
    sing_tune(k, c, 12, 0.0, 0.0);
    CHECK(notes_of(k, r, lv) == 0 && r[0] == 1 && r[4] == hard && !strcmp(lv, "Hard"), "Hard's best is kept: %d (want %d), the level with the settings", r[4], hard);
    CHECK(r[6] >= 90, "joined late: only what came after counts (%d)", r[6]);
    kar_destroy(k);
}

static void test_midi(void)
{
    printf("midi karaoke\n");
    /* the reader: Text-event lyrics with @T lines (.kar), and Lyric events (.mid) */
    static const char *const f[] = { "tests/fixtures/midi/Twinkle Test.kar", "tests/fixtures/midi/Twinkle Lyric.mid" };
    for (int i = 0; i < 2; i++) {
        uint8_t *b;
        size_t len;
        CHECK(kar_read_file(f[i], &b, &len, 1u << 22) == 0 && mk_is_midi(b, len), "reads %s", f[i]);
        char err[80] = "";
        mk_song *m = mk_parse(b, len, err, sizeof(err));
        CHECK(m != NULL, "%s parses: %s", f[i], err);
        if (m) {
            CHECK(m->n_ev == 262 && fabs((double)m->dur_ms - 33688.0) < 100.0, "%s: %d events, %u ms", f[i], m->n_ev, m->dur_ms);
            const ustar_song *u = m->lyrics;
            CHECK(u && u->n_notes == 43 && u->n_lines == 6, "%s: 43 syllables in 6 lines (%d, %d)", f[i], u ? u->n_notes : -1, u ? u->n_lines : -1);
            if (u && u->n_lines == 6) {
                CHECK(u->notes[u->line_first[1]].t0 == 4800 && u->notes[0].t0 == 0, "line 2 starts at 4.8 s (%u)", u->notes[u->line_first[1]].t0);
                CHECK(strcmp(ustar_text(u, &u->notes[0]), "Twin") == 0 && fabs(u->bpm - 100.0) < 1e-6, "first syllable '%s', %.1f BPM", ustar_text(u, &u->notes[0]), u->bpm);
                CHECK(i ? u->hdr.title[0] == '\0' : strcmp(u->hdr.title, "Twinkle Test") == 0 && strcmp(u->hdr.artist, "Traditional") == 0,
                      "@T title and artist: '%s' / '%s'", u->hdr.title, u->hdr.artist);
                size_t n;
                uint8_t *cdg = ustar_make_cdg(u, &n);
                CHECK(cdg && n > 3 * 300 * 24, "CD+G from the lyrics: %zu bytes", n);
                if (cdg) {   /* no sung line is left on the screen once the song has ended (slots with no later line are cleared) */
                    static cdg_t c;
                    cdg_reset(&c);
                    const uint32_t end_pkt = (u->notes[u->n_notes - 1].t1 + 3000) / 1000 * 300;
                    cdg_run(&c, cdg, (uint32_t)n, end_pkt, end_pkt);
                    int ink = 0;
                    for (int y = 12; y < CDG_H - 12; y++)
                        for (int x = 6; x < CDG_W - 6; x++) ink += c.px[y][x] != c.px[12][6];
                    CHECK(ink == 0, "lyrics screen is empty 3 s after the last syllable (%d px)", ink);
                }
                free(cdg);
            }
            {   /* key, chords and tempo from the notes: C major (the audio's chroma said G: the flute's 3rd harmonic), 100 BPM */
                keyfind_t *kf = kf_new(44100);
                key_map km;
                CHECK(kf && kf_push_notes(kf, m->ev, m->n_ev, m->dur_ms, m->lyrics ? (float)m->lyrics->bpm : 0.0f) == 0, "%s: notes fed to the key finder", f[i]);
                if (kf) {
                    kf_finish(kf, &km, NULL);
                    const chord_seg *ch;
                    const int nc = kf_chords(kf, &ch);
                    CHECK(km.main == 0 && km.n == 1, "%s: key from the notes is C major (%s)", f[i], kf_name(km.main));
                    CHECK(fabsf(km.bpm - 100.0f) < 0.01f, "%s: tempo from the file (%.1f)", f[i], (double)km.bpm);
                    int seen[24] = {0};
                    for (int j = 0; j < nc; j++) if (ch[j].chord >= 0) seen[ch[j].chord] = 1;
                    CHECK(nc > 4 && seen[0] && seen[5] && seen[7], "%s: chords C, F and G found (%d changes)", f[i], nc);
                }
                kf_free(kf);
            }
        }
        mk_free(m);
        free(b);
    }
    {   /* not MIDI, and MIDI without notes */
        char err[80] = "";
        const uint8_t junk[20] = { 'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, 0, 0, 96, 'x', 'x', 'x', 'x', 0, 0 };
        CHECK(mk_parse(junk, sizeof(junk), err, sizeof(err)) == NULL && err[0], "a MIDI header with nothing in it is refused: %s", err);
        CHECK(mk_parse((const uint8_t *)"RIFFxxxxxxxxxxxxxxxx", 20, err, sizeof(err)) == NULL, "a non-MIDI file is refused");
    }
    {   /* names: placeholders and credits are none, the file's own name finds the title among the track names */
        static const struct { const char *t, *a, *track, *stem, *wt, *wa; } n[] = {
            { "song title", "artist", "It's Raining Men", "its_raining_men_gr_kar-1", "It's Raining Men", "" },
            { "Song Title ", "Artist", "Paul Jabara and", "its_raining_men_gr_kar-1", "", "" },
            { "", "", "Hello Goodbye", "hello_goodbye_gr_kar", "Hello Goodbye", "" },
            { "Adele - Hello(2015)", "Kar by Geoffrey Carter 25th October 2015", "", "hello-adele", "Hello(2015)", "Adele" },
            { "Hungry Like the Wolf", "DURAN DURAN", "Hungry", "hungry_like_the_wolf", "Hungry Like the Wolf", "DURAN DURAN" },
            { "", "", "Words", "words_of_love", "", "" }, { "Title Music", "Artist Unknown Band", "", "x", "Title Music", "Artist Unknown Band" } };
        uint8_t *b;
        size_t len;
        if (kar_read_file("tests/fixtures/midi/Twinkle Test.kar", &b, &len, 1u << 22) == 0) {
            for (size_t i = 0; i < sizeof(n) / sizeof(n[0]); i++) {
                mk_song *m = mk_parse(b, len, NULL, 0);
                if (!m || !m->lyrics) { CHECK(0, "the fixture parses"); mk_free(m); continue; }
                memset(m->names, 0, sizeof(m->names));
                snprintf(m->names[3], sizeof(m->names[3]), "%s", n[i].track);
                snprintf(m->lyrics->hdr.title, sizeof(m->lyrics->hdr.title), "%s", n[i].t);
                snprintf(m->lyrics->hdr.artist, sizeof(m->lyrics->hdr.artist), "%s", n[i].a);
                mk_name(m, n[i].stem);
                CHECK(!strcmp(m->lyrics->hdr.title, n[i].wt) && !strcmp(m->lyrics->hdr.artist, n[i].wa), "%s: '%s' by '%s'", n[i].stem, m->lyrics->hdr.title, m->lyrics->hdr.artist);
                size_t gl;
                uint8_t *g = ustar_make_cdg(m->lyrics, &gl);
                CHECK(g && gl > 24 * 300, "%s: a title card without an artist is fine", n[i].stem);
                free(g);
                mk_free(m);
            }
            free(b);
        }
    }
    {   /* a template's words left at the start of the lyrics aren't sung */
        static const uint8_t f[] = "MThd\0\0\0\6\0\0\0\1\0\x60MTrk\0\0\0\x43\0\xff\5\13song title \0\xff\5\1\r\0\xff\5\7artist \0\xff\5\1\r\x60\x90\x3c\x40\0\xff\5\4You \x60\x80\x3c\0\0\xff\5\7artist \0\xff\x2f\0";
        char err[80] = "";
        mk_song *m = mk_parse(f, sizeof(f) - 1, err, sizeof(err));
        CHECK(m && m->lyrics && m->lyrics->n_notes == 2 && !strcmp(ustar_text(m->lyrics, &m->lyrics->notes[0]), "You ") && m->lyrics->notes[0].t0 == 500,
              "starts with what is sung: %d, '%s' (%s)", m && m->lyrics ? m->lyrics->n_notes : -1, m && m->lyrics ? ustar_text(m->lyrics, &m->lyrics->notes[0]) : "", err);
        mk_free(m);
    }
    /* the library */
    const char *dirs[] = { "tests/fixtures/midi" };
    kar_library *lib = kar_library_scan(dirs, 1);
    CHECK(lib && lib->count == 3, "3 MIDI songs (%d)", lib ? lib->count : -1);
    if (lib && lib->count == 3) {
        const char *want[] = { "Traditional - Twinkle Test", "Twinkle Lyric", "Zipped Kar" };
        for (int i = 0; i < 3; i++) {
            CHECK(strcmp(lib->e[i].name, want[i]) == 0, "song %d is '%s' (want '%s')", i, lib->e[i].name, want[i]);
            uint8_t *a, *g;
            size_t al, gl;
            char err[80] = "";
            CHECK(kar_song_files(&lib->e[i], &a, &al, &g, &gl, err, sizeof(err)) == 0 && mk_is_midi(a, al) && gl > 3 * 300 * 24,
                  "'%s' loads: the MIDI bytes and its lyrics (%s)", want[i], err);
            free(a);
            free(g);
        }
        CHECK(lib->e[0].kind == KAR_KIND_MIDI && lib->e[2].kind == KAR_KIND_ZIP, "kinds: loose, zip");
    }
    kar_library_free(lib);
    /* playing needs a soundfont: the engine's message without one */
    mkdir_p("build/midi"); mkdir_p("build/midi/songs");
    copy_file("tests/fixtures/midi/Twinkle Test.kar", "build/midi/songs/Twinkle Test.kar");
    remove("build/midi/soundfont.sf2");
    remove("build/midi/" MS_BUNDLED);
    {
        kar_t *k = kar_create("build/midi", NULL, 0);
        drain(k);
        rt_set(k, "play_song", "0");
        drain(k);
        char b[256];
        rt_get(k, "status", b, sizeof(b));
        CHECK(strstr(b, "No soundfont") != NULL, "no soundfont: it says so (%s)", b);
        kar_destroy(k);
    }
    /* the bundled one (here a tiny one): what a song plays is unpacked by its notes, once; and full scale isn't passed */
    copy_file("tests/fixtures/midi/tiny.sf3", "build/midi/" MS_BUNDLED);
    {
        const char *const paths[] = { "build/midi/soundfont.sf2", "build/midi/" MS_BUNDLED };
        ms_set_paths(paths, 2);
        uint8_t *b;
        size_t len;
        CHECK(kar_read_file("tests/fixtures/midi/Twinkle Test.kar", &b, &len, 1u << 20) == 0, "reads the .kar");
        static int16_t first[2 * 44100 * 4], again[2 * 44100 * 4];
        for (int pass = 0; pass < 3; pass++) {
            if (pass == 2) { FILE *f = fopen("build/midi/soundfont.sf2", "wb"); fputs("not a soundfont", f); fclose(f); }
            kar_dec d;
            CHECK(kar_dec_open(&d, b, len), "opens with the bundled soundfont (pass %d)", pass);
            CHECK(ms_unpacked() == (pass ? 2 : 0), "pass %d starts with %d samples unpacked", pass, ms_unpacked());
            int16_t *out = pass ? again : first;
            const uint64_t got = kar_dec_read(&d, 44100 * 4, out);
            long peak = 0;
            double late = 0;                                          /* the last half second: the looped note still sounds */
            for (uint64_t i = 0; i < 2 * got; i++) { const long a = labs(out[i]); peak = a > peak ? a : peak; if (i > 2 * got - 44100) late += a; }
            CHECK(got == 44100 * 4 && peak > 2000 && peak < 32000 && late / 44100 > 200, "it plays: %d frames, peak %ld, end %.0f", (int)got, peak, late / 44100);
            kar_dec_close(&d);
            CHECK(ms_unpacked() == 2, "the tune's and the drum's samples unpacked, kept after the song, the unused one left (%d)", ms_unpacked());
            if (pass) CHECK(memcmp(first, again, sizeof(first)) == 0, "the same again (pass %d: %s)", pass, pass == 2 ? "past a broken soundfont.sf2" : "a second time");
        }
        remove("build/midi/soundfont.sf2");
        /* sixteen loud notes at once: the limiter holds them under full scale instead of the clamp */
        char err[80];
        mk_song *m = mk_parse(b, len, err, sizeof(err));
        static mk_ev ev[16];
        for (int i = 0; i < 16; i++) ev[i] = (mk_ev){ 0, MK_NOTE_ON, 0, (uint8_t)(50 + i), 127 };
        mk_song loud = *m;
        loud.ev = ev;
        loud.n_ev = 16;
        ms_synth *s = ms_open(44100);
        ms_start(s, &loud);
        const int n = ms_render(s, first, 44100);
        int full = 0, hot = 0;
        for (int i = 2 * 4410; i < 2 * n; i++) { full += abs(first[i]) >= 32700; hot += abs(first[i]) > 20000; }
        CHECK(n == 44100 && !full && hot > 500, "a loud chord is limited, not cut off (%d at full scale, %d loud)", full, hot);
        ms_free(s);
        {   /* the tune's channel apart (the vocal cut on a MIDI song): the song as before, and less it, the song without it */
            static int16_t mel[2 * 44100 * 4], muted[2 * 44100 * 4];
            int nn = 0;
            uint16_t ch = 0;
            free(kn_from_midi(m, &nn, &ch));
            CHECK(ch && !(ch & (1u << 9)), "the tune's channel (mask %x)", ch);
            kar_dec d;
            CHECK(kar_dec_open(&d, b, len) && kar_dec_read(&d, 44100 * 4, first) == 44100 * 4, "the whole song");
            kar_dec_close(&d);
            CHECK(kar_dec_open(&d, b, len) && kar_dec_melody(&d, ch) && kar_dec_read_mel(&d, 44100 * 4, again, mel) == 44100 * 4, "the song, its tune apart");
            kar_dec_close(&d);
            ms_synth *w = ms_open(44100);
            for (int c = 0; c < 16; c++) if (ch & (1u << c)) ms_mute(w, c, 1);
            ms_start(w, m);
            CHECK(ms_render(w, muted, 44100 * 4) == 44100 * 4, "the song, its tune muted");
            ms_free(w);
            int most = 0;
            double em = 0, all = 0, left = 0;
            for (int i = 0; i < 2 * 44100 * 4; i++) {
                most = abs(first[i] - again[i]) > most ? abs(first[i] - again[i]) : most;
                em += (double)mel[i] * mel[i];
                all += (double)first[i] * first[i];
                const double r = (double)(again[i] - mel[i]) - muted[i];
                left += r * r;
            }
            CHECK(most <= 2, "the song sounds as it did (%d at most)", most);
            CHECK(em > 0.1 * all, "the tune is a good part of it (%.0f%%)", 100.0 * em / all);
            printf("  the tune: %.0f%% of the power; left %.1f dB under it\n", 100.0 * em / all, 10.0 * log10(left / em + 1e-30));
            CHECK(left < 1e-4 * em, "less the tune: the song without it (what's left %.1f dB under the tune)", 10.0 * log10(left / em + 1e-30));
        }
        ms_unload();
        CHECK(ms_unpacked() == 0, "unloaded");
        mk_free(m);
        free(b);
    }
    kar_t *k = kar_create("build/midi", NULL, 0);
    drain(k);
    rt_set(k, "cue", "0");
    drain(k);
    const float dur = status_f(k, 3);
    CHECK(fabsf(dur - 33.7f) < 0.2f, "the .kar plays for %.2f s (want 33.7)", dur);
    static int16_t out[512];
    rt_set(k, "seek", "1");
    rt_set(k, "transport", "play");
    long peak = 0;
    for (int j = 0; j < 400; j++) {
        rt_render(k, NULL, out, 128);
        kar_worker_step(k);
        for (int q = 0; q < 256; q++) peak = labs(out[q]) > peak ? labs(out[q]) : peak;
    }
    CHECK(peak > 2000, "it makes sound through the bundled soundfont (peak %ld)", peak);
    static char lyr[LYR_TEST_MAX];
    CHECK(rt_get(k, "lyrics", lyr, sizeof(lyr)) > 0 && strstr(lyr, "|1|"), "the lyrics are drawn (%.20s)", lyr);
    {   /* the vocal cut takes the tune off a MIDI song, in its key or shifted */
        static char st[16384];
        CHECK(rt_get(k, "state", st, sizeof(st)) > 0 && strstr(st, "\"vocutMel\":\"1\""), "the vocal cut is the tune's here");
        double e[4];
        const char *cut[4] = { "0", "100", "0", "100" }, *key[4] = { "0", "0", "2", "2" };
        for (int c = 0; c < 4; c++) {
            rt_set(k, "vocut", cut[c]);
            rt_set(k, "key", key[c]);
            rt_set(k, "seek", "4");
            e[c] = 0;
            for (int j = 0; j < 1400; j++) {
                rt_render(k, NULL, out, 128);
                kar_worker_step(k);
                if (j >= 400) for (int q = 0; q < 256; q++) e[c] += (double)out[q] * out[q];
            }
        }
        CHECK(e[1] < 0.7 * e[0] && e[1] > 0.3 * e[0], "the tune off: %.0f%% of the song's power left", 100.0 * e[1] / e[0]);
        CHECK(fabs(e[3] / e[2] - e[1] / e[0]) < 0.05, "shifted too: %.0f%% left", 100.0 * e[3] / e[2]);
        rt_set(k, "vocut", "0");
        rt_set(k, "key", "0");
    }
    rt_set(k, "transport", "stop");
    kar_destroy(k);
}

/* ================================================================ UltraStar + audio formats */
static void test_ustar(void)
{
    printf("ultrastar, audio formats\n");
    /* the parser */
    {
        const char *txt = "\xEF\xBB\xBF#TITLE:Caf\xC3\xA9\r\n#ARTIST:A\r\n#MP3:x.mp3\r\n#BPM:120,5\r\n#GAP:1000\r\n"
                          ": 0 4 0 Hel\r\n* 4 4 2 lo\r\nF 8 2 0 la\r\n- 12\r\n: 12 4 -3 bye\r\nE\r\n";
        char err[80];
        ustar_song *u = ustar_parse((const uint8_t *)txt, strlen(txt), err, sizeof(err));
        CHECK(u != NULL, "parses (BOM, CRLF, comma BPM): %s", err);
        if (u) {
            CHECK(u->n_notes == 4 && u->n_lines == 2, "4 notes in 2 lines (%d, %d)", u->n_notes, u->n_lines);
            CHECK(u->notes[0].t0 == 1000, "the first note at GAP: %u ms", u->notes[0].t0);
            CHECK(u->notes[1].kind == USN_GOLDEN && u->notes[2].kind == USN_FREE && u->notes[3].pitch == -3, "golden, freestyle, negative pitch");
            CHECK(fabs(u->bpm - 120.5) < 1e-6, "comma decimal BPM: %f", u->bpm);
            CHECK(ustar_note_at(u, 1100) == 0 && ustar_note_at(u, 500) == -1, "the note being sung");
            size_t n;
            uint8_t *cdg = ustar_make_cdg(u, &n);
            CHECK(cdg && n > 3 * 300 * 24 && n % 24 == 0, "CD+G made: %zu bytes", n);
            free(cdg);
            ustar_free(u);
        }
        const char *rel = "#TITLE:T\n#ARTIST:A\n#MP3:x.mp3\n#BPM:120\n#RELATIVE:YES\n: 0 4 0 a\nE\n";
        CHECK(ustar_parse((const uint8_t *)rel, strlen(rel), err, sizeof(err)) == NULL && strstr(err, "RELATIVE"), "RELATIVE is refused: %s", err);
        char out[32];
        ustar_fold_ascii("Caf\xC3\xA9 \xE2\x80\x99n", out, sizeof(out));
        CHECK(strcmp(out, "Cafe 'n") == 0, "accents and curly quotes fold: '%s'", out);
    }
    /* the decoders */
    {
        static const char *const f[] = { "tests/fixtures/ustar/Ogg Song/audio.ogg", "tests/fixtures/ustar/Wav Song/audio.wav",
                                         "tests/fixtures/ustar/Flac Song/audio.flac" };
        static const int kind[] = { KAR_DEC_OGG, KAR_DEC_WAV, KAR_DEC_FLAC }, ch[] = { 2, 1, 1 }, rate[] = { 44100, 11025, 22050 };
        for (int i = 0; i < 3; i++) {
            uint8_t *b;
            size_t len;
            CHECK(kar_read_file(f[i], &b, &len, 1u << 24) == 0, "reads %s", f[i]);
            kar_dec d;
            CHECK(kar_dec_open(&d, b, len), "opens %s", f[i]);
            CHECK(d.kind == kind[i] && d.channels == ch[i] && d.rate == rate[i], "%s: kind %d, %d ch, %d Hz", f[i], d.kind, d.channels, d.rate);
            static int16_t pcm[4096 * 2];
            uint64_t tot = 0, got;
            long peak = 0;
            while ((got = kar_dec_read(&d, 4096, pcm)) > 0) {
                tot += got;
                for (uint64_t j = 0; j < got * (uint64_t)d.channels; j++) peak = labs(pcm[j]) > peak ? labs(pcm[j]) : peak;
            }
            CHECK(tot == (uint64_t)rate[i] * 3 && d.frames == tot, "%s: %llu frames (want %d), says %llu", f[i], (unsigned long long)tot, rate[i] * 3, (unsigned long long)d.frames);
            CHECK(peak > 5000, "%s: it has sound (peak %ld)", f[i], peak);
            kar_dec_close(&d);
            free(b);
        }
        kar_dec d;
        const uint8_t junk[64] = { 'O', 'g', 'g', 'S', 1, 2, 3 };
        CHECK(!kar_dec_open(&d, junk, sizeof(junk)), "a broken Ogg is refused, not crashed on");
    }
    /* the library */
    const char *dirs[] = { "tests/fixtures/ustar" };
    kar_library *lib = kar_library_scan(dirs, 1);
    CHECK(lib && lib->count == 6, "6 UltraStar songs (%d): the chart without #BPM and README.txt aren't", lib ? lib->count : -1);
    if (!lib || lib->count != 6) { kar_library_free(lib); return; }
    const char *want[] = { "Fixture - Flac Song", "Fixture - Named Mp3", "Fixture - Ogg Song", "Fixture - Wav Song", "Zipped Named", "Zipped Song" };
    for (int i = 0; i < 6; i++) {
        CHECK(strcmp(lib->e[i].name, want[i]) == 0, "song %d is '%s' (want '%s')", i, lib->e[i].name, want[i]);
        uint8_t *a, *g;
        size_t al, gl;
        char err[80] = "";
        CHECK(kar_song_files(&lib->e[i], &a, &al, &g, &gl, err, sizeof(err)) == 0 && al > 1000 && gl > 3 * 300 * 24, "'%s' loads: %s", want[i], err);
        free(a);
        free(g);
    }
    CHECK(lib->e[4].kind == KAR_KIND_ZIP && lib->e[5].kind == KAR_KIND_ZIP && lib->e[0].kind == KAR_KIND_USTAR && lib->e[1].kind == KAR_KIND_USTAR, "kinds: loose chart, zip");
    CHECK(lib->skipped_mp3 == 0, "no .mp3 counted as missing its .cdg (%d)", lib->skipped_mp3);
    kar_library_free(lib);
    /* the engine plays each, with its lyrics */
    kar_t *k = kar_create("build/ustar", "tests/fixtures/ustar", 0);
    drain(k);
    for (int i = 0; i < 6; i++) {
        char key[16], name[128];
        snprintf(key, sizeof(key), "%d", i);
        rt_set(k, "cue", key);
        drain(k);
        snprintf(key, sizeof(key), "song:%d", i);
        rt_get(k, key, name, sizeof(name));
        const float dur = status_f(k, 3);
        CHECK(fabsf(dur - 3.0f) < 0.1f, "%s decodes to %.2f s (want 3)", name, dur);
        static int16_t out[512];
        rt_set(k, "seek", "1.5");
        rt_set(k, "transport", "play");
        long peak = 0;
        for (int j = 0; j < 40; j++) {
            rt_render(k, NULL, out, 128);
            kar_worker_step(k);
            for (int q = 0; q < 256; q++) peak = labs(out[q]) > peak ? labs(out[q]) : peak;
        }
        CHECK(peak > 1000, "%s plays (peak %ld)", name, peak);
        static char lyr[LYR_TEST_MAX];
        CHECK(rt_get(k, "lyrics", lyr, sizeof(lyr)) > 0 && strstr(lyr, "|1|"), "%s: the lyrics are drawn (%.20s)", name, lyr);
        rt_set(k, "transport", "stop");
    }
    kar_destroy(k);
}

static void test_real_songs(const char *data_dir, const char *songs_dir, const char *what, int ustar)
{
    kar_t *k = kar_create(data_dir, songs_dir, 0);
    drain(k);
    char b[256];
    int n = rt_get(k, "song_count", b, sizeof(b)) > 0 ? atoi(b) : 0;
    if (n == 0) { printf("%s: none (skipped)\n", what); kar_destroy(k); return; }
    printf("%s: %d\n", what, n);
    for (int i = 0; i < n; i++) {
        char key[16];
        snprintf(key, sizeof(key), "%d", i);
        rt_set(k, "cue", key);
        drain(k);
        int16_t out[256];
        rt_render(k, NULL, out, 128);
        char name[128];
        snprintf(key, sizeof(key), "song:%d", i);
        rt_get(k, key, name, sizeof(name));
        float dur = status_f(k, 3);
        char sk[16];
        snprintf(key, sizeof(key), "songkey:%d", i);
        rt_get(k, key, sk, sizeof(sk));
        printf("  %-40s %.1f s, key %s\n", name, dur, sk[0] ? sk : "none");
        CHECK(strcmp(sk, "?") != 0, "%s: its key was looked for", name);
        CHECK(dur > 30.0f, "%s decoded to %.1f s", name, dur);
        {   /* the count-in to the first line (10-15 s in): all 8 pads, then 1; nothing over the title card */
            int seen8 = 0, seen1 = 0, at0 = -1;
            for (int h = 0; h < (ustar ? 60 : 40); h++) {
                char sk[16], pb[96];
                snprintf(sk, sizeof(sk), "%.1f", h ? 4.0 + h * 0.3 : 0.0);
                rt_set(k, "seek", sk);
                rt_render(k, NULL, out, 128);
                drain(k);
                rt_get(k, "pads", pb, sizeof(pb));
                const char *f = pb;
                for (int j = 0; j < 6 && f; j++) { f = strchr(f, '|'); if (f) f++; }
                const int cue = f ? atoi(f) : -1;
                if (!h) at0 = cue;
                seen8 |= cue == 8;
                seen1 |= cue == 1;
            }
            /* a disc sings its first line 10-15 s in; an UltraStar song may start within seconds (no room to
             * count in): then only a count-in that starts has to finish */
            CHECK(at0 == 0 && (ustar ? seen8 == seen1 : seen8 && seen1), "%s: count-in (at 0 s %d, saw 8 %d, saw 1 %d)", name, at0, seen8, seen1);
            char pb[96];
            rt_set(k, "seek", ustar ? "0.5" : "3");        /* the title card coloured in at ~1.3 s: not a sung line */
            rt_render(k, NULL, out, 128);
            drain(k);
            rt_get(k, "pads", pb, sizeof(pb));
            const char *f = pb;
            for (int j = 0; j < 7 && f; j++) { f = strchr(f, '|'); if (f) f++; }
            CHECK(f && atoi(f) == -1, "%s: no line progress over the title card (%s)", name, pb);
        }
        {   /* auto blend on a real song: sing a steady note at -15 dBFS for 6 s */
            static int16_t mic[256];
            char pb[96];
            double ph = 0.0;
            rt_set(k, "seek", "30");
            rt_set(k, "transport", "play");
            for (int j = 0; j < 2067; j++) {
                for (int i = 0; i < 128; i++, ph += 196.0 / 44100.0) mic[2 * i] = mic[2 * i + 1] = (int16_t)(8192.0 * sin(2.0 * 3.14159265 * ph));
                rt_render(k, mic, out, 128);
                if (j % 64 == 0) kar_worker_step(k);
            }
            rt_get(k, "pads", pb, sizeof(pb));
            float g = 0.0f, d = 0.0f;
            const char *f = pb;
            for (int j = 0; j < 8 && f; j++) { f = strchr(f, '|'); if (f) f++; }
            if (f) sscanf(f, "%f|%f", &g, &d);
            printf("  auto blend singing over it: voice %+.1f dB, word band %.1f dB (%s)\n", g, d, pb);
            CHECK(d < -3.0f && g != 0.0f, "%s: auto blend works over a real song (%s)", name, pb);
            rt_set(k, "transport", "stop");
        }
        /* 21 s in, a line is being sung in every test song */
        rt_set(k, "seek", "21");
        rt_set(k, "transport", "play");
        for (int j = 0; j < 40; j++) { rt_render(k, NULL, out, 128); kar_worker_step(k); }
        static char lyr[LYR_TEST_MAX];
        CHECK(rt_get(k, "lyrics", lyr, sizeof(lyr)) > 0 && strstr(lyr, "|1|"), "%s: lyrics at 21 s (%.20s)", name, lyr);
        rt_set(k, "transport", "stop");
        {   /* the score: sing A3 for 30 s up to 62% of the way through, then stop (it counts) */
            int r[6], id0;
            double ph = 0.0;
            score_of(k, r);
            id0 = r[0];
            snprintf(key, sizeof(key), "%.1f", dur * SCORE_END + 1.0f - 30.0f);
            rt_set(k, "seek", key);
            rt_set(k, "transport", "play");
            sing(k, 220.0, 30L * 44100, &ph);
            rt_set(k, "transport", "stop");
            score_of(k, r);
            printf("  score singing A3 for 30 s: %d (in tune %d, words %d)\n", r[1], r[2], r[3]);
            CHECK(r[0] == id0 + 1 && r[1] >= 0 && r[3] >= 0, "%s: a score, with words (%d, words %d)", name, r[1], r[3]);
        }
    }
    kar_destroy(k);
}

/* ---------------------------------------------------------------- the phone queue's link */
static char g_link_out[1 << 18];
static double g_link_ms;
/* what the link says now, all of it */
static const char *link_says(kar_t *k)
{
    size_t n;
    const char *p = lk_collect(kar_debug_link(k), g_link_ms, &n);
    if (n >= sizeof(g_link_out)) n = sizeof(g_link_out) - 1;
    if (n) memcpy(g_link_out, p, n);
    g_link_out[n] = '\0';
    lk_sent(kar_debug_link(k), n);
    return g_link_out;
}
/* a line to the link, run by the audio thread (and the worker): what comes back */
static const char *link_do(kar_t *k, const char *line)
{
    lk_feed(kar_debug_link(k), line);
    blocks(k, NULL, 2);
    drain(k);
    blocks(k, NULL, 4);
    return link_says(k);
}
/* the id of the library's song named name, from a "library" line */
static void link_song(const char *lib, const char *name, char id[17])
{
    char pat[160];
    snprintf(pat, sizeof(pat), "\",\"%s\",\"", name);
    const char *p = strstr(lib, pat);
    id[0] = '\0';
    if (p && p - lib >= 16) { memcpy(id, p - 16, 16); id[16] = '\0'; }
}

#define LONG66 "123456789012345678901234567890123456789012345678901234567890123456"
static void test_link(void)
{
    printf("phone queue link\n");
    mkdir_p("build/link"); mkdir_p("build/link/songs");
    const char *src = "tests/fixtures/songs/Loose Test - Pair";
    const char *const files[3] = { "aa", "bb", "cc" };
    for (int i = 0; i < 3; i++) {
        char from[256], to[256];
        snprintf(from, sizeof(from), "%s.mp3", src); snprintf(to, sizeof(to), "build/link/songs/%s.mp3", files[i]); copy_file(from, to);
        snprintf(from, sizeof(from), "%s.CDG", src); snprintf(to, sizeof(to), "build/link/songs/%s.cdg", files[i]); copy_file(from, to);
    }
    copy_file("tests/fixtures/midi/Twinkle Test.kar", "build/link/songs/Twinkle Test.kar");
    kar_t *k = kar_create("build/link", "tests/fixtures/ustar/Ogg Song", 0);
    CHECK(k && kar_debug_link(k), "create, with a link");
    if (!k) return;
    const int allocs = g_rt_allocs;
    drain(k);
    blocks(k, NULL, 2);
    char ia[17], ib[17], ic[17], line[512], v[4096];
    const char *o = link_says(k);
    CHECK(strncmp(o, "{\"ev\":\"hello\",\"v\":1,\"session\":\"", 30) == 0 && has(o, "\"presets\":[\"Clean Studio\"") && has(o, "\"harmonies\":[\"Off\""), "hello first: %.120s", o);
    CHECK(has(o, "{\"ev\":\"library\",\"songs\":[[\"") && has(o, "\"aa\",\"build/link/songs/aa.mp3\",\"build/link/songs/aa.cdg\"]"), "then the library, with its files");
    link_song(o, "aa", ia); link_song(o, "bb", ib); link_song(o, "cc", ic);
    CHECK(strlen(ia) == 16 && strlen(ib) == 16 && strcmp(ia, ib) != 0, "songs have ids: %s %s", ia, ib);
    CHECK(has(o, "{\"ev\":\"state\"") && has(o, "\"queue\":[]") && has(o, "\"params\":{\"preset\":\"Clean Studio\",\"harmony\":\"Off\",\"key\":0"), "and the state");
    blocks(k, NULL, 10);
    CHECK(link_says(k)[0] == '\0', "nothing new, nothing said: %.80s", g_link_out);

    /* the TV page's meter: only while asked for, at most ten a second, and nothing when nothing moves */
    {
        const lk_livev v = { 1, -23, 1, 87, 91, -1, 78, 64, 100, 57.25f, 1, 61234, 12, 83, 4, 37 }, off = { 0, 55, 0, -1, -1, -1, -1, -1, -1, 0.0f, 0, 61300, 12, 83, 4, 37 };
        lk_link *l = kar_debug_link(k);
        lk_live(l, &v);
        CHECK(!lk_live_on(l) && link_says(k)[0] == '\0', "no meter unasked: %s", g_link_out);
        lk_feed(l, "{\"cmd\":\"live\",\"on\":1}");
        CHECK(lk_live_on(l) && strcmp(link_says(k), "{\"ev\":\"live\",\"on\":1,\"cents\":-23,\"keyed\":1,\"score\":87,\"tune\":91,\"words\":-1,\"notes\":78,\"a\":64,\"b\":100,\"sung\":57.25,\"hit\":1,\"since\":61234,\"line\":12,\"q\":83,\"run\":4,\"stars\":37}\n") == 0, "the meter: %s", g_link_out);
        g_link_ms += 100.0;
        CHECK(link_says(k)[0] == '\0', "the same again: %s", g_link_out);
        lk_live(l, &v);
        lk_live(l, &off);
        g_link_ms -= 50.0;
        CHECK(link_says(k)[0] == '\0', "too soon: %s", g_link_out);
        g_link_ms += 50.0;
        CHECK(has(link_says(k), "\"on\":0,\"cents\":0,\"keyed\":0,\"score\":-1,"), "quiet: %s", g_link_out);
        blocks(k, NULL, 2);
        g_link_ms += 100.0;
        link_says(k);
        lk_feed(l, "{\"cmd\":\"live\",\"on\":0}");
        lk_live(l, &v);
        g_link_ms += 100.0;
        CHECK(!lk_live_on(l) && link_says(k)[0] == '\0', "and off: %s", g_link_out);
    }

    /* casting from the Move's screen: what it asks goes out once, what it is told is there to read */
    {
        CHECK(rt_get(k, "cast", v, sizeof(v)) > 0 && strcmp(v, "0|") == 0, "not casting: %s", v);
        rt_set(k, "cast", "find");
        CHECK(strcmp(link_says(k), "{\"ev\":\"cast\",\"do\":\"find\",\"n\":0}\n") == 0, "find: %s", g_link_out);
        CHECK(link_says(k)[0] == '\0', "once: %s", g_link_out);
        link_do(k, "{\"cmd\":\"cast\",\"n\":1,\"val\":\"\"}");
        link_do(k, "{\"cmd\":\"tv\",\"n\":0,\"val\":\"Living | Room\"}");
        link_do(k, "{\"cmd\":\"tv\",\"n\":1,\"val\":\"Bedroom\"}");
        link_do(k, "{\"cmd\":\"tv\",\"n\":8,\"val\":\"one too many\"}");
        link_do(k, "{\"cmd\":\"cast\",\"n\":2,\"val\":\"\"}");
        CHECK(rt_get(k, "cast", v, sizeof(v)) > 0 && strcmp(v, "2|\nLiving / Room\nBedroom") == 0, "the list: %s", v);
        rt_set(k, "cast", "start:9");
        rt_set(k, "cast", "start:12");
        CHECK(link_says(k)[0] == '\0', "no such TV: %s", g_link_out);
        rt_set(k, "cast", "start:1");
        CHECK(has(link_says(k), "\"do\":\"start\",\"n\":1}"), "start: %s", g_link_out);
        link_do(k, "{\"cmd\":\"cast\",\"n\":4,\"val\":\"Bedroom\"}");
        CHECK(rt_get(k, "cast", v, sizeof(v)) > 0 && strncmp(v, "4|Bedroom\n", 10) == 0, "on: %s", v);
        rt_set(k, "cast", "code:12");
        rt_set(k, "cast", "code:12345");
        rt_set(k, "cast", "code:1x34");
        CHECK(strcmp(link_says(k), "") == 0, "no such code: %s", g_link_out);
        rt_set(k, "cast", "code:0042");
        CHECK(strcmp(link_says(k), "{\"ev\":\"cast\",\"do\":\"code\",\"n\":42}\n") == 0, "the code: %s", g_link_out);
        rt_set(k, "cast", "code:9999");
        CHECK(strcmp(link_says(k), "{\"ev\":\"cast\",\"do\":\"code\",\"n\":9999}\n") == 0, "the code: %s", g_link_out);
        rt_set(k, "cast", "stop");
        CHECK(has(link_says(k), "\"do\":\"stop\""), "stop: %s", g_link_out);
        link_do(k, "{\"cmd\":\"join\",\"url\":\"\"}");
        CHECK(rt_get(k, "cast", v, sizeof(v)) > 0 && v[0] == '0', "the service went away: %s", v);
    }

    /* the Remote UI's look-ups: asked once, and what the service says is in the state */
    {
        static char st[16384];
        rt_set(k, "cast", "lyrics");
        CHECK(strcmp(link_says(k), "{\"ev\":\"cast\",\"do\":\"lyrics\",\"n\":0}\n") == 0, "lyrics: %s", g_link_out);
        rt_set(k, "cast", "art");
        CHECK(strcmp(link_says(k), "{\"ev\":\"cast\",\"do\":\"art\",\"n\":0}\n") == 0, "art: %s", g_link_out);
        CHECK(rt_get(k, "state", st, sizeof(st)) > 0 && strstr(st, "\"findLyrics\":\"\",\"findArt\":\"\""), "nothing said yet");
        link_do(k, "{\"cmd\":\"find\",\"n\":0,\"val\":\"Looking up lyrics: 2 of 9\"}");
        link_do(k, "{\"cmd\":\"find\",\"n\":1,\"val\":\"4 songs have no picture.\"}");
        link_do(k, "{\"cmd\":\"find\",\"n\":2,\"val\":\"no such look-up\"}");
        CHECK(rt_get(k, "state", st, sizeof(st)) > 0 && strstr(st, "\"findLyrics\":\"Looking up lyrics: 2 of 9\"") &&
              strstr(st, "\"findArt\":\"4 songs have no picture.\""), "what the service said is in the state");
        const int ok = rt_set(k, "cast", "nonsense");
        (void)ok;
        CHECK(link_says(k)[0] == '\0', "nothing else goes out: %s", g_link_out);
    }

    /* adding, with who sings; names are cleaned and cut to fit */
    snprintf(line, sizeof(line), "{\"seq\":1,\"cmd\":\"queue_add\",\"song\":\"%s\",\"who\":\"  Sam \\\"The\\nVoice\\\" | \\u00e9\\u00e9 \"}", ib);
    o = link_do(k, line);
    CHECK(has(o, "\"who\":\"Sam 'The Voice' / \xc3\xa9\xc3\xa9\"") && has(o, "{\"ev\":\"ack\",\"seq\":1,\"ok\":true,\"id\":1}") &&
          strstr(o, "\"ev\":\"ack\"") > strstr(o, "\"ev\":\"state\""), "added: %s", o);
    snprintf(line, sizeof(line), "{\"seq\":2, \"cmd\" : \"queue_add\", \"song\":\"%s\", \"who\":\"%s\\u00e9\\u00e9\"}", ic, LONG66);
    o = link_do(k, line);
    CHECK(has(o, "\"who\":\"" LONG66 "\"") && has(o, "\"id\":2}"), "a long name is cut on a whole letter: %s", o);
    snprintf(line, sizeof(line), "{\"seq\":3,\"cmd\":\"queue_add\",\"song\":\"%s\"}", ia);
    link_do(k, line);
    CHECK(rt_get(k, "singers", v, sizeof(v)) > 0 && strcmp(v, "\nSam 'The Voice' / \xc3\xa9\xc3\xa9\n" LONG66 "\n") == 0, "singers: %s", v);

    /* refused, with an answer */
    static const char *const bad[] = {
        "{\"seq\":9,\"cmd\":\"queue_add\",\"song\":\"0123456789abcdef\",\"who\":\"x\"}", "{\"seq\":9,\"cmd\":\"queue_remove\",\"id\":77}",
        "{\"seq\":9,\"cmd\":\"queue_move\",\"id\":77,\"to\":0}", "{\"seq\":9,\"cmd\":\"param\",\"key\":\"delete_song\",\"val\":\"0|aa\"}",
        "{\"seq\":9,\"cmd\":\"param\",\"key\":\"state\",\"val\":\"{}\"}", "{\"seq\":9,\"cmd\":\"param\",\"key\":\"echo\",\"val\":\"loud\"}",
        "{\"seq\":9,\"cmd\":\"param\",\"key\":\"echo\"}", "{\"seq\":9,\"cmd\":\"unload\"}", "{\"seq\":9}" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        CHECK(has(link_do(k, bad[i]), "{\"ev\":\"ack\",\"seq\":9,\"ok\":false"), "refused: %s -> %s", bad[i], g_link_out);
    static const char *const junk[] = { "", "x", "{", "{\"cmd\"", "{\"cmd\":", "{\"cmd\":\"play", "{\"cmd\":{\"a\":1}}", "[]", "{\"seq\":9,\"cmd\":\"pl\\uZZZZ\"}", "{\"a\":\"\\" };
    for (size_t i = 0; i < sizeof(junk) / sizeof(junk[0]); i++) CHECK(!has(link_do(k, junk[i]), "\"ok\":true"), "junk: %s", junk[i]);

    /* order: entries are named by id, wherever they are now */
    CHECK(has(link_do(k, "{\"seq\":4,\"cmd\":\"queue_move\",\"id\":3,\"to\":0}"), "\"queue\":[{\"id\":3,") && has(g_link_out, "\"ok\":true"), "moved to the front: %s", g_link_out);
    link_do(k, "{\"cmd\":\"queue_move\",\"id\":3,\"to\":99}");
    CHECK(strstr(g_link_out, "{\"id\":3,") > strstr(g_link_out, "{\"id\":2,") && !has(g_link_out, "ack"), "and to the end (no seq, no answer): %s", g_link_out);
    CHECK(has(link_do(k, "{\"seq\":5,\"cmd\":\"queue_remove\",\"id\":2}"), "\"ok\":true") && !has(g_link_out, "{\"id\":2,"), "removed");
    CHECK(rt_get(k, "state", g_link_out, sizeof(g_link_out)) > 0 && has(g_link_out, "\"queue\":\"1,0\"") &&
          has(g_link_out, "\"singers\":\"\\nSam 'The Voice' / \xc3\xa9\xc3\xa9\\n\""), "the remote sees them too");

    /* play starts the first, and who sings goes with it */
    o = link_do(k, "{\"seq\":6,\"cmd\":\"play\"}");
    CHECK(has(o, "\"playing\":1") && has(o, "\"name\":\"bb\",\"who\":\"Sam 'The Voice'") && has(o, "\"lines\":null") && has(o, "{\"ev\":\"pos\",\"gen\":1,"), "Sam is on: %s", o);

    /* the playhead: once a second, and at once on a pause or a seek */
    int n = 0;
    link_do(k, "{\"cmd\":\"restart\"}");
    for (int i = 0; i < 345; i++) { blocks(k, NULL, 1); g_link_ms += 128 * 1000.0 / 44100.0; n += has(link_says(k), "\"ev\":\"pos\""); }   /* 1 s */
    CHECK(n == 1 || n == 2, "%d positions in a second", n);
    CHECK(has(link_do(k, "{\"cmd\":\"pause\"}"), "\"playing\":0}"), "a pause: %s", g_link_out);
    g_link_ms += 5000;
    blocks(k, NULL, 4);
    CHECK(link_says(k)[0] == '\0', "quiet while paused: %s", g_link_out);
    CHECK(has(link_do(k, "{\"seq\":7,\"cmd\":\"seek\",\"ms\":200}"), "\"pos_ms\":200,"), "a seek: %s", g_link_out);

    /* settings, from here and from the Move */
    CHECK(has(link_do(k, "{\"seq\":8,\"cmd\":\"param\",\"key\":\"echo\",\"val\":\"64\"}"), "\"echo\":64"), "echo set: %s", g_link_out);
    link_do(k, "{\"cmd\":\"param\",\"key\":\"preset\",\"val\":\"Arena Ballad\"}");
    CHECK(has(g_link_out, "\"preset\":\"Arena Ballad\""), "preset: %s", g_link_out);
    rt_set(k, "reverb", "11");
    blocks(k, NULL, 1);
    CHECK(has(link_says(k), "\"reverb\":11"), "a knob on the Move: %s", g_link_out);

    /* the join address for the Move's screen; it goes when the sidecar does */
    link_do(k, "{\"cmd\":\"join\",\"url\":\"http://192.168.100.100:8088\",\"pin\":\"123456\"}");
    CHECK(rt_get(k, "join", v, sizeof(v)) > 0 && strcmp(v, "http://192.168.100.100:8088|123456") == 0, "join: %s", v);
    link_do(k, "{\"cmd\":\"join\"}");
    CHECK(rt_get(k, "join", v, sizeof(v)) > 0 && strcmp(v, "|") == 0, "gone: %s", v);

    /* the end: said once, then the next singer after the gap */
    link_do(k, "{\"cmd\":\"restart\"}");
    to_end(k);
    CHECK(has(link_says(k), "{\"ev\":\"track_ended\",\"gen\":1,") && has(g_link_out, "\"next_in\":10"), "track_ended: %s", g_link_out);
    blocks(k, NULL, 400);
    CHECK(has(link_says(k), "\"next_in\":9") && !has(g_link_out, "track_ended"), "only once, and the count goes on: %s", g_link_out);
    o = link_do(k, "{\"seq\":10,\"cmd\":\"skip\"}");
    CHECK(has(o, "\"name\":\"aa\",\"who\":\"\"") && has(o, "\"queue\":[]"), "skip: the next now: %s", o);
    CHECK(has(link_do(k, "{\"seq\":11,\"cmd\":\"skip\"}"), "\"playing\":0"), "skip with nobody waiting stops: %s", g_link_out);

    /* a snapshot with long songs' numbers: the breaks and turns past 100 s are whole (a cut one lost the whole state, for every phone) */
    {
        static lk_snap sn;
        memset(&sn, 0, sizeof(sn));
        lk_link *l2 = lk_new("build/link/spare.sock", "");
        sn.breaks_n = 3;
        sn.breaks[0][0] = 100000; sn.breaks[0][1] = 200000;
        sn.breaks[1][0] = 300000; sn.breaks[1][1] = 400000;
        sn.breaks[2][0] = 4000000000u; sn.breaks[2][1] = 4000000001u;
        sn.turns_n = 2; sn.turns[0] = 123456; sn.turns[1] = 4000000000u;
        lk_connected(l2);
        lk_publish(l2, &sn);
        size_t n2 = 0;
        const char *o2 = lk_collect(l2, 0, &n2);
        CHECK(o2 && has(o2, "\"turns\":[123456,4000000000],\"breaks\":[[100000,200000],[300000,400000],[4000000000,4000000001]],\"queue\""), "long times in the state are whole: %.300s", o2 ? strstr(o2, "\"turns\"") ? strstr(o2, "\"turns\"") : "(no turns)" : "(none)");
        lk_free(l2);
    }

    /* a song with its words as text */
    size_t at = 0;
    lk_connected(kar_debug_link(k));
    o = link_says(k);
    CHECK(strncmp(o, "{\"ev\":\"hello\"", 13) == 0 && has(o, "\"ev\":\"library\"") && has(o, "\"ev\":\"words\"") && has(o, "\"ev\":\"state\"") && has(o, "\"ev\":\"pos\""), "connecting again says it all again");
    const char *p = strstr(o, "\"songs\":[");
    char iu[17] = "";
    for (; p && (p = strstr(p, "[\"")); p += 2) {          /* the UltraStar song: the one that isn't ours */
        at = strcspn(p + 2, "\"");
        if (at == 16 && strncmp(p + 18, "\",\"aa\"", 6) && strncmp(p + 18, "\",\"bb\"", 6) && strncmp(p + 18, "\",\"cc\"", 6) && strncmp(p + 18, "\",\"Twinkle", 10)) {
            memcpy(iu, p + 2, 16); iu[16] = '\0';
            break;
        }
    }
    snprintf(line, sizeof(line), "{\"cmd\":\"load\",\"song\":\"%s\",\"who\":\"Ann\"}", iu);
    o = link_do(k, line);
    CHECK(has(o, "\"ev\":\"words\",\"gen\":3,\"lines\":[[") && has(o, "\"who\":\"Ann\""), "an UltraStar song's words: %.200s", o);
    CHECK(has(o, ",\"notes\":[[200,") && has(o, "\"level\":\"Medium\""), "its notes, and the level");
    CHECK(has(o, "\"ev\":\"viz\",\"gen\":3,\"hz\":25,\"d\":\"") && !has(o, "\"ev\":\"viz\",\"gen\":2"), "its loudness profile, once decoded: %.60s", strstr(o, "\"ev\":\"viz\"") ? strstr(o, "\"ev\":\"viz\"") : "(none)");
    CHECK(has(o, "\"turns\":[]") && has(o, "\"a\":-1,\"b\":-1"), "nobody to share with");
    snprintf(line, sizeof(line), "{\"cmd\":\"load\",\"song\":\"%s\",\"who\":\"Ann vs Zoe\"}", iu);
    o = link_do(k, line);
    CHECK(has(o, "\"who\":\"Ann vs Zoe\"") && has(o, "\"turns\":[]"), "a duel over one line: the first singer has it");

    /* the list changes between the link's look and the audio thread's: refused, not another song */
    snprintf(line, sizeof(line), "{\"seq\":12,\"cmd\":\"queue_add\",\"song\":\"%s\",\"who\":\"x\"}", ib);
    remove("build/link/songs/aa.mp3"); remove("build/link/songs/aa.cdg");
    lk_feed(kar_debug_link(k), "{\"cmd\":\"rescan\"}");
    blocks(k, NULL, 1);
    drain(k);                                              /* the new list is out; the audio thread hasn't run yet */
    o = link_do(k, line);
    CHECK(has(o, "\"ev\":\"library\"") && !has(o, "\"aa\","), "a rescan sends the new list");
    CHECK(has(o, "\"seq\":12,\"ok\":true") && rt_get(k, "queue", v, sizeof(v)) > 0 && has(v, "|bb"), "and the id still finds the song: %s", v);

    /* full */
    int added = 1;
    for (int i = 0; i < KAR_QUEUE_MAX + 3; i++) added += has(link_do(k, line), "\"ok\":true");
    CHECK(added == KAR_QUEUE_MAX, "holds %d, took %d", KAR_QUEUE_MAX, added);
    CHECK(has(link_do(k, "{\"cmd\":\"queue_clear\"}"), "\"queue\":[]"), "cleared");
    CHECK(g_rt_allocs == allocs, "no allocation on the audio thread (%d)", g_rt_allocs - allocs);
    kar_destroy(k);

    /* a duel: when the mic passes goes to the pages */
    static const char two[] = "build/link_duel/songs/two.txt";
    mkdir_p("build/link_duel"); mkdir_p("build/link_duel/songs");
    FILE *f = fopen(two, "wb");
    if (!f) { CHECK(0, "can't write %s", two); return; }
    fprintf(f, "#TITLE:Two\n#ARTIST:Test\n#MP3:two.wav\n#BPM:150\n#GAP:1000\n: 0 20 0 la\n- 25\n: 60 20 4 la\n- 85\n: 200 20 4 la\nE\n");   /* 1-3 s, 7-9 s, 21-23 s */
    fclose(f);
    f = fopen("build/link_duel/songs/two.wav", "wb");
    if (!f) { CHECK(0, "can't write two.wav"); return; }
    static const uint8_t hd[44] = "RIFF\x24\xe2\x04\0WAVEfmt \x10\0\0\0\x01\0\x01\0\x40\x1f\0\0\x80\x3e\0\0\x02\0\x10\0" "data\0\xe2\x04";   /* 8 kHz mono: 20 s of nothing */
    fwrite(hd, 1, sizeof(hd), f);
    for (int i = 0; i < 160000; i++) { fputc(0, f); fputc(0, f); }
    fclose(f);
    k = kar_create("build/link_duel", "", 0);
    drain(k);
    lk_connected(kar_debug_link(k));
    rt_set(k, "cue", "0");
    drain(k); blocks(k, NULL, 2); drain(k);
    CHECK(has(link_do(k, "{\"cmd\":\"pause\"}"), "\"turns\":[]"), "one singer: no turns");
    o = link_do(k, "{\"cmd\":\"play\"}");
    CHECK(has(o, "\"breaks\":[["), "the long gap goes to the TV: %.300s", strstr(o, "\"breaks"));
    {   /* and to the Move's screen ("pads" 14-15): the last line starts at 21 s, past the 20 s of audio; the one before ends at 9 s */
        int left = -2, span = -2;
        const double at[] = { 8.0, 12.0, 19.0 };
        for (int i = 0; i < 3; i++) {
            snprintf(v, sizeof(v), "%.1f", at[i]);
            rt_set(k, "seek", v);
            blocks(k, NULL, 2);
            rt_get(k, "pads", line, sizeof(line));
            const char *p = line;
            for (int f = 0; f < 13 && p; f++) { p = strchr(p, '|'); if (p) p++; }
            CHECK(p && sscanf(p, "%d|%d", &left, &span) == 2, "pads has the gap: %s", line);
            if (i == 0) CHECK(left == -1 && span == -1, "singing at %.0f s: %d", at[i], left);
            else CHECK(abs(left - (21000 - (int)(at[i] * 1000))) < 400 && abs(span - 12000) < 600, "in the gap at %.0f s: %d of %d", at[i], left, span);
        }
        rt_set(k, "seek", "0");
        blocks(k, NULL, 2);
    }
    /* the voice's way through, written down when the music stops */
    remove("build/link_duel/health.log");
    static int16_t hum[256];
    for (int i = 0; i < 6 * 345; i++) {                      /* 6 s of a 220 Hz voice */
        for (int j = 0; j < 128; j++) hum[2 * j] = hum[2 * j + 1] = (int16_t)(8000.0 * sin(2.0 * M_PI * 220.0 * (i * 128 + j) / 44100.0));
        blocks(k, hum, 1);
        if (!(i & 7)) kar_worker_step(k);
    }
    uint8_t *log;
    size_t ln;
    CHECK(kar_read_file("build/link_duel/health.log", &log, &ln, 1u << 20) != 0, "nothing while it plays");
    rt_set(k, "transport", "pause");
    for (int i = 0; i < 5 * 345; i++) { blocks(k, hum, 1); if (!(i & 63)) kar_worker_step(k); }
    CHECK(kar_read_file("build/link_duel/health.log", &log, &ln, 1u << 20) == 0, "a log once it stopped");
    if (ln) {
        char *txt = calloc(ln + 1, 1);
        memcpy(txt, log, ln);
        free(log);
        CHECK(has(txt, "the music stopped") && has(txt, " | -15 -15 | 100 | ") && has(txt, " stopped | "), "the mic's level, its pitch, and after the stop: %.600s", txt);
        free(txt);
    }
    rt_set(k, "duel", "1");
    o = link_do(k, "{\"cmd\":\"pause\"}");
    CHECK(has(o, "\"who\":\"Player 1 vs Player 2\"") && has(o, "\"turns\":[3") && has(o, "],\"queue\""), "two: the mic passes about a second after the first line: %s", strstr(o, "\"turns"));
    kar_destroy(k);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);     /* a crash still shows how far it got */
    /* one group, so scripts/test.sh can run them side by side (each group writes to folders of its own); none: all */
    const char *g = argc > 1 ? argv[1] : "";
#define GROUP(name) if (!g[0] || !strcmp(g, name))
    GROUP("dsp") {
        test_resampler();
        test_limiter();
        test_vocal();
        test_vocoder();
        test_speaker();
        test_blend();
        test_vocut();
        test_shift();
        test_keyfind();
        test_viz();
    }
    GROUP("engine") {
        test_library();
        test_engine();
        test_threaded();
        test_shift_engine();
        test_cdg();
        test_cdg_words();
        test_lyrics_engine();
        test_score_breaks();
        test_lyrics_settle();
    }
    GROUP("play") {
        test_pads();
        test_keys_engine();
        test_score();
        test_queue();
        test_ustar();
        test_midi();
        test_lrc();
    }
    GROUP("notes") {
        test_tidy();
        test_duel();
        test_lines();
        test_notes();
        test_speaker_auto();
    }
    GROUP("link") {
        test_link();
    }
    GROUP("songs") test_real_songs("testdata", NULL, "testdata/songs", 0);       /* tools/ustar2mp3g.py makes these */
    GROUP("ustar") test_real_songs("build/real_ustar", "testdata/ustar", "testdata/ustar", 1);   /* UltraStar folders from the free packs */
#undef GROUP
    printf("%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
