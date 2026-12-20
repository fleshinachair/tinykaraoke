/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "speaker.h"

#include <string.h>

#define GATE_OPEN      0.005f      /* -46 dBFS (mic after gain, peak) */
#define GATE_CLOSE     0.0025f     /* -52 dBFS: hysteresis */
#define GATE_RANGE     0.126f      /* -18 dB when closed */
#define GATE_HOLD_S    0.2f

#define HOWL_MIN_AMP   0.01f       /* -40 dBFS sine on the vocal bus before we call it feedback */
#define HOWL_TONAL     100.0f      /* the tone stands 20 dB above everything else */
#define HOWL_FRAMES    8           /* ... for 8 hops (~93 ms) */
#define HOWL_LO_HZ     200.0f      /* below it is a low voice, and speaker mode's low cut */
#define HOWL_HI_HZ     8000.0f
#define VOICE_HI_HZ    800.0f      /* a lone tone up to here at 2 or 3 x the sung pitch is the voice, not a howl */
#define WATCH_FRAMES   30          /* ~0.35 s of one steady lone tone ... */
#define WATCH_RISE_DB  9.0f        /* ... that grew by this much since it began, */
#define WATCH_HOT_DB   (-15.0f)    /* ... or that is already this loud (a loop that ran away before we saw it) */
#define WATCH_GAP_S    20.0f       /* at most one warning in this time */
#define NOTCH_FIRST_DB (-12.0f)
#define NOTCH_STEP_DB  (-6.0f)
#define NOTCH_MAX_DB   (-30.0f)
#define NOTCH_BW_HZ    60.0f
#define NOTCH_HOLD_S   120.0f

/* Olli Niemitalo's IIR Hilbert pair: two chains of 2nd-order allpasses (in z^-2)
 * whose outputs stay ~90 degrees apart from ~20 Hz to ~20 kHz at 44.1 kHz. */
static const float HIL[2][4] = {
    { 0.6923878f, 0.9360654322959f, 0.9882295226860f, 0.9987488452737f },
    { 0.4021921162426f, 0.8561710882420f, 0.9722909545651f, 0.9952884791278f },
};

void spk_init(spk_t *s, float sr)
{
    memset(s, 0, sizeof(*s));
    s->sr = sr;
    s->gate_g = 1.0f;
    s->hop_left = SPK_HOP;
    for (int i = 0; i < SPK_FFT; i++) {
        s->win[i] = 0.5f - 0.5f * cosf(2.0f * KAR_PI * (float)i / (float)SPK_FFT);
        int r = 0;
        for (int b = 1, v = i; b < SPK_FFT; b <<= 1, v >>= 1) r = (r << 1) | (v & 1);
        s->rev[i] = (uint16_t)r;
    }
    for (int i = 0; i < SPK_FFT / 2; i++) {
        s->tw_c[i] = cosf(2.0f * KAR_PI * (float)i / (float)SPK_FFT);
        s->tw_s[i] = -sinf(2.0f * KAR_PI * (float)i / (float)SPK_FFT);
    }
    s->osc_c = 1.0f;
    s->rot_c = cosf(2.0f * KAR_PI * SPK_SHIFT_HZ / sr);
    s->rot_s = sinf(2.0f * KAR_PI * SPK_SHIFT_HZ / sr);
}

void spk_set(spk_t *s, int on)
{
    on = on ? 1 : 0;
    if (on == s->on) return;
    s->on = on;
    s->w_n = 0;
    if (!on) return;
    /* start clean: everything but the tables */
    memset(s->notch, 0, sizeof(s->notch));
    memset(s->ring, 0, sizeof(s->ring));
    memset(s->ap, 0, sizeof(s->ap));
    s->q_delay[0] = s->q_delay[1] = 0.0f;
    s->gate_env = 0.0f;
    s->gate_g = 1.0f;
    s->gate_hold = 0;
    s->cand_n = 0;
    s->catches = 0;
    s->hop_left = SPK_HOP;
    s->osc_c = 1.0f;
    s->osc_s = 0.0f;
}

int spk_notches(const spk_t *s)
{
    int c = 0;
    for (int i = 0; i < SPK_NOTCHES; i++) c += s->notch[i].freq > 0.0f && s->notch[i].depth_db < 0.0f;
    return c;
}

/* ---------------------------------------------------------------- gate */
void spk_gate(spk_t *s, float *mic, int n, float gain)
{
    const float att = kar_onepole_coef(1.0f, s->sr), rel = kar_onepole_coef(60.0f, s->sr);
    const float g_up = kar_onepole_coef(2.0f, s->sr), g_down = kar_onepole_coef(150.0f, s->sr);
    const int hold = (int)(GATE_HOLD_S * s->sr);
    for (int i = 0; i < n; i++) {
        const float a = fabsf(mic[i] * gain);
        s->gate_env += (a > s->gate_env ? att : rel) * (a - s->gate_env);
        s->gate_env = kar_flush(s->gate_env);
        if (s->gate_env > GATE_OPEN) s->gate_hold = hold;               /* open, and stays open a while */
        else if (s->gate_env < GATE_CLOSE && s->gate_hold > 0) s->gate_hold--;
        const float target = s->gate_hold > 0 ? 1.0f : GATE_RANGE;
        s->gate_g += (target > s->gate_g ? g_up : g_down) * (target - s->gate_g);
        mic[i] *= s->gate_g;
    }
}

/* ---------------------------------------------------------------- analysis */
static void fft(spk_t *s)
{
    float *re = s->re, *im = s->im;
    for (int i = 0; i < SPK_FFT; i++) {
        const int j = s->rev[i];
        if (j > i) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= SPK_FFT; len <<= 1) {
        const int half = len >> 1, step = SPK_FFT / len;
        for (int i = 0; i < SPK_FFT; i += len) {
            for (int j = 0; j < half; j++) {
                const float wr = s->tw_c[j * step], wi = s->tw_s[j * step];
                const int a = i + j, b = a + half;
                const float xr = re[b] * wr - im[b] * wi, xi = re[b] * wi + im[b] * wr;
                re[b] = re[a] - xr; im[b] = im[a] - xi;
                re[a] += xr;        im[a] += xi;
            }
        }
    }
}

static int near_bin(int k, int c, int w) { return k >= c - w && k <= c + w; }

int spk_analyse(spk_t *s, float *hz, float *level_db)
{
    for (int i = 0; i < SPK_FFT; i++) {
        s->re[i] = s->ring[(s->ring_w + i) & (SPK_FFT - 1)] * s->win[i];
        s->im[i] = 0.0f;
    }
    fft(s);
    float *pw = s->re;                                   /* power, in place */
    for (int k = 0; k <= SPK_FFT / 2; k++) pw[k] = s->re[k] * s->re[k] + s->im[k] * s->im[k];

    const float bin = s->sr / (float)SPK_FFT;
    const int kmin = (int)(HOWL_LO_HZ / bin) + 1, kmax = (int)(HOWL_HI_HZ / bin);
    int kp = kmin;
    for (int k = kmin; k <= kmax; k++) if (pw[k] > pw[kp]) kp = k;
    const float amp = 4.0f * sqrtf(pw[kp]) / (float)SPK_FFT;  /* sine amplitude (Hann: coherent gain 1/2) */
    *level_db = kar_lin_to_db(amp);

    /* parabolic interpolation on log power: the tone's frequency to a few Hz */
    const float a = logf(pw[kp - 1] + 1e-20f), b = logf(pw[kp] + 1e-20f), c = logf(pw[kp + 1] + 1e-20f);
    const float den = a - 2.0f * b + c;
    const float d = den < 0.0f ? kar_clampf(0.5f * (a - c) / den, -0.5f, 0.5f) : 0.0f;
    *hz = ((float)kp + d) * bin;
    if (amp < HOWL_MIN_AMP) return 0;

    /* is it alone? skip its own main lobe and the odd harmonics a clipping speaker adds */
    float other = 0.0f;
    for (int k = kmin; k <= kmax; k++) {
        if (near_bin(k, kp, 3) || near_bin(k, 3 * kp, 4) || near_bin(k, 5 * kp, 5)) continue;
        if (pw[k] > other) other = pw[k];
    }
    return pw[kp] > other * HOWL_TONAL;
}

/* the analysis, less the voice's own strong harmonic */
static int howling(spk_t *s, float *hz, float *db)
{
    if (!spk_analyse(s, hz, db)) return 0;
    if (s->voice_hz <= 0.0f || *hz > VOICE_HI_HZ) return 1;
    const float x = *hz / s->voice_hz;                   /* the bus is tuned by up to a semitone or so: 6 % */
    return fabsf(x - 2.0f) > 0.12f && fabsf(x - 3.0f) > 0.18f;
}

static void place_notch(spk_t *s, float hz)
{
    spk_notch *hit = NULL;
    float best = 1e9f;
    const float tol = hz * 0.04f > 25.0f ? hz * 0.04f : 25.0f;
    for (int i = 0; i < SPK_NOTCHES; i++) {
        spk_notch *t = &s->notch[i];
        const float dd = fabsf(t->freq - hz);
        if (t->freq > 0.0f && dd < tol && dd < best) { best = dd; hit = t; }
    }
    if (hit) {                                           /* still ringing: deeper, and follow it */
        hit->depth_db += NOTCH_STEP_DB;
        if (hit->depth_db < NOTCH_MAX_DB) hit->depth_db = NOTCH_MAX_DB;
        hit->freq = hz;
    } else {                                             /* a free notch, else the one quiet longest */
        hit = &s->notch[0];
        for (int i = 0; i < SPK_NOTCHES; i++) {
            spk_notch *t = &s->notch[i];
            if (t->freq <= 0.0f) { hit = t; break; }
            if (t->last_hit < hit->last_hit) hit = t;
        }
        memset(hit, 0, sizeof(*hit));
        hit->freq = hz;
        hit->depth_db = NOTCH_FIRST_DB;
        hit->set_db = 1.0f;                              /* build coefficients on the next block */
    }
    hit->last_hit = s->frame;
    s->catches++;
}

static void detect(spk_t *s)
{
    s->frame++;
    float hz, db;
    if (howling(s, &hz, &db)) {
        const float bin = s->sr / (float)SPK_FFT;
        const float tol = hz * 0.03f > 1.5f * bin ? hz * 0.03f : 1.5f * bin;
        if (s->cand_n > 0 && fabsf(hz - s->cand_hz) < tol && db > s->cand_db - 3.0f) s->cand_n++;
        else s->cand_n = 1;
        s->cand_hz = hz;
        s->cand_db = db;
        if (s->cand_n >= HOWL_FRAMES) { place_notch(s, hz); s->cand_n = 0; }
    } else {
        s->cand_n = 0;
    }
    /* release notches that have been quiet a long time */
    const uint32_t hold = (uint32_t)(NOTCH_HOLD_S * s->sr / (float)SPK_HOP);
    for (int i = 0; i < SPK_NOTCHES; i++)
        if (s->notch[i].freq > 0.0f && s->frame - s->notch[i].last_hit > hold) s->notch[i].depth_db = 0.0f;
}

/* ---------------------------------------------------------------- watching */
static void watch_detect(spk_t *s)
{
    s->frame++;
    float hz, db;
    if (howling(s, &hz, &db)) {
        const float bin = s->sr / (float)SPK_FFT;
        const float tol = hz * 0.03f > 1.5f * bin ? hz * 0.03f : 1.5f * bin;
        if (s->w_n > 0 && fabsf(hz - s->w_hz) < tol && db > s->w_db - 3.0f) s->w_n++;
        else { s->w_n = 1; s->w_db0 = db; }
        s->w_hz = hz;
        s->w_db = db;
        const uint32_t gap = (uint32_t)(WATCH_GAP_S * s->sr / (float)SPK_HOP);
        if (s->w_n >= WATCH_FRAMES && (db >= s->w_db0 + WATCH_RISE_DB || db >= WATCH_HOT_DB) &&
            (s->warns == 0 || s->frame - s->w_last > gap)) {
            s->warns++;
            s->w_last = s->frame;
            s->w_n = 0;
        }
    } else {
        s->w_n = 0;
    }
}

void spk_watch(spk_t *s, const float *l, const float *r, int n)
{
    for (int i = 0; i < n; i++) {
        s->ring[s->ring_w] = 0.5f * (l[i] + r[i]);
        s->ring_w = (s->ring_w + 1) & (SPK_FFT - 1);
    }
    s->hop_left -= n;
    while (s->hop_left <= 0) {
        s->hop_left += SPK_HOP;
        watch_detect(s);
    }
}

/* ---------------------------------------------------------------- the bus */
void spk_process(spk_t *s, float *l, float *r, int n)
{
    /* notch filters glide to their depth (~12 ms) */
    const float glide = 1.0f - expf(-(float)n / (0.012f * s->sr));
    spk_notch *act[SPK_NOTCHES];
    int na = 0;
    for (int i = 0; i < SPK_NOTCHES; i++) {
        spk_notch *t = &s->notch[i];
        if (t->freq <= 0.0f) continue;
        t->cur_db += glide * (t->depth_db - t->cur_db);
        if (t->depth_db == 0.0f && t->cur_db > -0.1f) { t->freq = 0.0f; continue; }
        if (fabsf(t->cur_db - t->set_db) > 0.05f || t->freq != t->set_freq) {
            const float q = kar_clampf(t->freq / NOTCH_BW_HZ, 2.0f, 30.0f);
            kar_biquad *a = &t->bq[0], *b = &t->bq[1];
            kar_bq_peak(a, t->freq, q, t->cur_db, s->sr);
            b->b0 = a->b0; b->b1 = a->b1; b->b2 = a->b2; b->a1 = a->a1; b->a2 = a->a2;
            t->set_db = t->cur_db;
            t->set_freq = t->freq;
        }
        act[na++] = t;
    }

    for (int i = 0; i < n; i++) {
        float x[2] = { l[i], r[i] };
        for (int j = 0; j < na; j++) {
            x[0] = kar_bq_run(&act[j]->bq[0], x[0]);
            x[1] = kar_bq_run(&act[j]->bq[1], x[1]);
        }
        /* what leaves (before the shift) is what the analysis watches */
        s->ring[s->ring_w] = 0.5f * (x[0] + x[1]);
        s->ring_w = (s->ring_w + 1) & (SPK_FFT - 1);

        /* single-sideband shift up: I cos + Q sin, Q leading I by 90 deg */
        for (int ch = 0; ch < 2; ch++) {
            float p[2] = { x[ch], x[ch] };
            for (int path = 0; path < 2; path++) {
                for (int k = 0; k < 4; k++) {
                    float *st = s->ap[ch][path][k];
                    const float a2 = HIL[path][k] * HIL[path][k];
                    const float y = a2 * (p[path] + st[3]) - st[1];
                    st[1] = st[0]; st[0] = p[path];
                    st[3] = st[2]; st[2] = kar_flush(y);
                    p[path] = y;
                }
            }
            const float in_ph = s->q_delay[ch];            /* the first path one sample late: then the */
            s->q_delay[ch] = p[0];                         /* second leads it by 90 +- 0.5 deg, 50 Hz-18 kHz */
            x[ch] = in_ph * s->osc_c + p[1] * s->osc_s;
        }
        const float c = s->osc_c * s->rot_c - s->osc_s * s->rot_s;
        s->osc_s = s->osc_c * s->rot_s + s->osc_s * s->rot_c;
        s->osc_c = c;
        l[i] = x[0];
        r[i] = x[1];
    }
    const float m = 1.0f / sqrtf(s->osc_c * s->osc_c + s->osc_s * s->osc_s);
    s->osc_c *= m;
    s->osc_s *= m;

    s->hop_left -= n;
    if (s->hop_left <= 0) {
        s->hop_left += SPK_HOP;
        detect(s);
    }
}
