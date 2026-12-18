/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "keyfind.h"
#include "kar_util.h"

#include <stdlib.h>
#include <string.h>

#define KF_RATE     11025.0f          /* analysis rate (about) */
#define KF_N        4096              /* spectrum size: 0.37 s, 2.7 Hz bins */
#define KF_HOP      (KF_N / 2)
#define KF_FINE     120               /* pitch classes in 10-cent steps */
#define KF_WINF     11                /* spectra per window: ~2 s */
#define KF_LO_HZ    80.0f
#define KF_HI_HZ    2000.0f
#define KF_SILENT   1e-5f             /* a frame's mean square below this (-50 dBFS) is no evidence */
#define KF_PEAK     0.02f             /* spectral peaks within 34 dB of the frame's loudest */
/* sections */
#define KF_SMOOTH   2                 /* windows each side, for the section search (10 s seen at once) */
#define KF_SWITCH   3.0f              /* the cost of a key change, in window scores */
#define KF_MIN_W    8                 /* a section is at least 16 s */
#define KF_APART    0.10f             /* two sections' keys must each fit their own this much better */
/* a key is clear */
#define KF_R_MIN    0.55f
#define KF_M_MIN    0.04f
/* chords */
#define KC_BASS_LO  40.0f             /* the bass chroma's band */
#define KC_BASS_HI  220.0f
#define KC_BASS_W   0.25f             /* the bass on a chord's root, added to its fit */
#define KC_KEY_W    0.10f             /* a chord in the section's key, added to its fit (half for bVII and III) */
#define KC_NONE     0.30f             /* no chord's fit: a triad must beat it */
#define KC_SWITCH   0.60f             /* the cost of a chord change, in frame fits */
#define KC_STATES   25                /* 24 triads and no chord */
#define KC_SCALE    65535.0f          /* stored chroma: shares of a frame, as uint16 */
/* tempo */
#define KT_N        256               /* onset spectrum: 23 ms */
#define KT_HOP      128               /* ~86 a second */
#define KT_LO_BPM   60.0f
#define KT_HI_BPM   200.0f
#define KT_MID_BPM  120.0f            /* the weighting's centre */
#define KT_OCT      1.0f              /* and its width, in octaves */
#define KT_BEATS    4                 /* the lag refined over this many beats */
#define KT_MIN_S    10.0f             /* less music than this: no tempo */
#define KT_BEAT_MIN 0.10f             /* a clear beat */

/* Krumhansl-Kessler key profiles, from the tonic up */
static const float k_major[12] = { 6.35f, 2.23f, 3.48f, 2.33f, 4.38f, 4.09f, 2.52f, 5.19f, 2.39f, 3.66f, 2.29f, 2.88f };
static const float k_minor[12] = { 6.33f, 2.68f, 3.52f, 5.38f, 2.60f, 3.53f, 2.54f, 4.75f, 3.98f, 2.69f, 3.34f, 3.17f };

struct keyfind {
    int   dec, phase, fill, frame, nwin, cap;
    float rate;
    kar_biquad lp[2];
    int   kmin, kmax;
    float buf[KF_N], re[KF_N], im[KF_N], win[KF_N], twc[KF_N / 2], tws[KF_N / 2], mag[KF_N / 2 + 1];
    int   bitrev[KF_N];
    float *fine;                      /* cap x KF_FINE */
    int   *nf;                        /* frames of evidence per window */
    int   kbmin, kbmax;               /* the bass band's bins */
    uint16_t *fr;                     /* per frame: KF_FINE treble then KF_FINE bass chroma (zero: no evidence) */
    int   nfr, frcap;
    chord_seg *ch;                    /* the chord timeline, after kf_finish */
    int   ch_n;
    /* tempo */
    float ob[KT_N], owin[KT_N], olast[KT_N / 2 + 1];
    int   obr[KT_N], ofill;
    float *on;                        /* onset curve, one value a hop */
    int   on_n, on_cap;
    float bpm, beat;
    int   from_notes;                 /* filled from a MIDI file's notes (kf_push_notes): the tempo is given, not heard */
};

/* ---------------------------------------------------------------- scoring */
float kf_score(const float c[12], int key)
{
    const float *p = key < 12 ? k_major : k_minor;
    const int root = key % 12;
    float mc = 0.0f, mp = 0.0f;
    for (int i = 0; i < 12; i++) { mc += c[i]; mp += p[i]; }
    mc /= 12.0f;
    mp /= 12.0f;
    float num = 0.0f, dc = 0.0f, dp = 0.0f;
    for (int i = 0; i < 12; i++) {
        const float x = c[(root + i) % 12] - mc, y = p[i] - mp;
        num += x * y;
        dc += x * x;
        dp += y * y;
    }
    return dc > 1e-12f ? num / sqrtf(dc * dp) : 0.0f;
}

static int key_set(int key) { return key < 12 ? key : (key - 12 + 3) % 12; }   /* the major key with the same notes */

static int best_key(const float c[12], float *r)
{
    int best = 0;
    float br = -2.0f;
    for (int k = 0; k < 24; k++) {
        const float s = kf_score(c, k);
        if (s > br) { br = s; best = k; }
    }
    if (r) *r = br;
    return best;
}

/* the best fit among keys with other notes than `key` */
static float other_set(const float c[12], int key)
{
    float br = -2.0f;
    for (int k = 0; k < 24; k++)
        if (key_set(k) != key_set(key)) { const float s = kf_score(c, k); if (s > br) br = s; }
    return br;
}

const char *kf_name(int key)
{
    static const char *const names[24] = {
        "C", "Db", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B",
        "Cm", "C#m", "Dm", "Ebm", "Em", "Fm", "F#m", "Gm", "G#m", "Am", "Bbm", "Bm" };
    return key >= 0 && key < 24 ? names[key] : "";
}

int kf_key_at(const key_map *m, uint32_t ms)
{
    int k = m->n > 0 ? m->seg[0].key : -1;
    for (int i = 1; i < m->n && m->seg[i].ms <= ms; i++) k = m->seg[i].key;
    return k;
}

int kf_chord_at(const chord_seg *c, int n, uint32_t ms, int *hint)
{
    if (!c || n <= 0) return -1;
    int i = hint ? *hint : 0;
    if (i < 0 || i >= n) i = 0;
    if (c[i].ms > ms) {                               /* went back: from the start */
        if (i > 0 && c[i - 1].ms <= ms) i--;
        else i = 0;
    }
    while (i + 1 < n && c[i + 1].ms <= ms) i++;
    if (hint) *hint = i;
    return c[i].ms <= ms ? c[i].chord : -1;
}

int kf_chord_has(int chord, int pc)
{
    if (chord < 0 || chord > 23) return 0;
    const int d = ((pc - chord % 12) % 12 + 12) % 12;
    return d == 0 || d == 7 || d == (chord < 12 ? 4 : 3);
}

/* ---------------------------------------------------------------- analysis */
keyfind_t *kf_new(int sr)
{
    if (sr < 8000) return NULL;
    keyfind_t *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    f->dec = (int)lrintf((float)sr / KF_RATE);
    if (f->dec < 1) f->dec = 1;
    f->rate = (float)sr / (float)f->dec;
    for (int i = 0; i < 2; i++) kar_bq_lowpass(&f->lp[i], 2600.0f, 0.707f, (float)sr);   /* nothing above 2 kHz is read */
    for (int i = 0; i < KF_N; i++) {
        f->win[i] = 0.5f - 0.5f * cosf(2.0f * KAR_PI * (float)i / (float)KF_N);
        int r = 0;
        for (int b = 1, v = i; b < KF_N; b <<= 1, v >>= 1) r = (r << 1) | (v & 1);
        f->bitrev[i] = r;
    }
    for (int i = 0; i < KF_N / 2; i++) {
        f->twc[i] = cosf(2.0f * KAR_PI * (float)i / (float)KF_N);
        f->tws[i] = -sinf(2.0f * KAR_PI * (float)i / (float)KF_N);
    }
    for (int i = 0; i < KT_N; i++) {
        f->owin[i] = 0.5f - 0.5f * cosf(2.0f * KAR_PI * (float)i / (float)KT_N);
        int r = 0;
        for (int b = 1, v = i; b < KT_N; b <<= 1, v >>= 1) r = (r << 1) | (v & 1);
        f->obr[i] = r;
    }
    f->kbmin = (int)(KC_BASS_LO * KF_N / f->rate);
    f->kbmax = (int)(KC_BASS_HI * KF_N / f->rate) + 1;
    if (f->kbmin < 2) f->kbmin = 2;
    f->kmin = (int)(KF_LO_HZ * KF_N / f->rate);
    f->kmax = (int)(KF_HI_HZ * KF_N / f->rate) + 1;
    if (f->kmin < 2) f->kmin = 2;
    if (f->kmax > KF_N / 2 - 2) f->kmax = KF_N / 2 - 2;
    return f;
}

void kf_free(keyfind_t *f)
{
    if (!f) return;
    free(f->fine);
    free(f->nf);
    free(f->fr);
    free(f->ch);
    free(f->on);
    free(f);
}

static int grow(keyfind_t *f, int w)
{
    if (w < f->cap) return 0;
    int nc = f->cap ? f->cap * 2 : 256;
    while (nc <= w) nc *= 2;
    float *nfine = realloc(f->fine, (size_t)nc * KF_FINE * sizeof(float));
    if (!nfine) return -1;
    f->fine = nfine;
    int *nn = realloc(f->nf, (size_t)nc * sizeof(int));
    if (!nn) return -1;
    f->nf = nn;
    memset(f->fine + (size_t)f->cap * KF_FINE, 0, (size_t)(nc - f->cap) * KF_FINE * sizeof(float));
    memset(f->nf + f->cap, 0, (size_t)(nc - f->cap) * sizeof(int));
    f->cap = nc;
    return 0;
}

static int grow_fr(keyfind_t *f, int i)
{
    if (i < f->frcap) return 0;
    int nc = f->frcap ? f->frcap * 2 : 1024;
    while (nc <= i) nc *= 2;
    uint16_t *n = realloc(f->fr, (size_t)nc * 2 * KF_FINE * sizeof(uint16_t));
    if (!n) return -1;
    memset(n + (size_t)f->frcap * 2 * KF_FINE, 0, (size_t)(nc - f->frcap) * 2 * KF_FINE * sizeof(uint16_t));
    f->fr = n;
    f->frcap = nc;
    return 0;
}

/* the spectral peaks of bins lo..hi within KF_PEAK of the loudest, by 10-cent pitch class, weighted sqrt(mag);
 * returns their total weight */
static float peaks(const keyfind_t *f, int lo, int hi, float out[KF_FINE])
{
    float mx = 0.0f, sum = 0.0f;
    for (int k = lo; k <= hi; k++) if (f->mag[k] > mx) mx = f->mag[k];
    const float thr = mx * KF_PEAK;
    for (int k = lo; k <= hi; k++) {
        const float m = f->mag[k];
        if (m <= thr || m <= f->mag[k - 1] || m < f->mag[k + 1]) continue;
        const float a = logf(f->mag[k - 1] + 1e-12f), b = logf(m), c = logf(f->mag[k + 1] + 1e-12f);
        const float den = a - 2.0f * b + c;
        const float d = den < 0.0f ? kar_clampf(0.5f * (a - c) / den, -0.5f, 0.5f) : 0.0f;
        const float hz = ((float)k + d) * f->rate / (float)KF_N;
        const float p = 69.0f + 12.0f * log2f(hz / 440.0f);
        int fb = (int)lrintf(p * 10.0f) % KF_FINE;
        if (fb < 0) fb += KF_FINE;
        const float wt = sqrtf(m);
        out[fb] += wt;
        sum += wt;
    }
    return sum;
}

/* in place, input in bit-reversed order; n a power of two <= KF_N (the twiddles are KF_N's) */
static void fft_n(const keyfind_t *f, float *re, float *im, int n)
{
    for (int len = 2; len <= n; len <<= 1) {
        const int half = len >> 1, step = KF_N / len;
        for (int i = 0; i < n; i += len)
            for (int j = 0; j < half; j++) {
                const float wr = f->twc[j * step], wi = f->tws[j * step];
                const int a = i + j, b = a + half;
                const float tr = re[b] * wr - im[b] * wi, ti = re[b] * wi + im[b] * wr;
                re[b] = re[a] - tr; im[b] = im[a] - ti;
                re[a] += tr;        im[a] += ti;
            }
    }
}

static void fft(keyfind_t *f) { fft_n(f, f->re, f->im, KF_N); }

/* the onset curve: how much the spectrum rose since the last hop (log magnitudes, rises only) */
static void onset_frame(keyfind_t *f)
{
    if (f->on_n == f->on_cap) {
        const int nc = f->on_cap ? f->on_cap * 2 : 8192;
        float *n = realloc(f->on, (size_t)nc * sizeof(float));
        if (!n) return;
        f->on = n;
        f->on_cap = nc;
    }
    float re[KT_N], im[KT_N];
    for (int i = 0; i < KT_N; i++) { re[f->obr[i]] = f->ob[i] * f->owin[i]; im[i] = 0.0f; }
    fft_n(f, re, im, KT_N);
    float flux = 0.0f;
    for (int k = 1; k <= KT_N / 2; k++) {
        const float l = log1pf(10.0f * sqrtf(re[k] * re[k] + im[k] * im[k]));
        if (l > f->olast[k]) flux += l - f->olast[k];
        f->olast[k] = l;
    }
    f->on[f->on_n++] = flux;
}

static void frame(keyfind_t *f)
{
    const int fi = f->frame++;
    const int w = fi / KF_WINF;
    if (grow(f, w) != 0 || grow_fr(f, fi) != 0) return;
    if (w >= f->nwin) f->nwin = w + 1;
    f->nfr = fi + 1;
    float ms = 0.0f;
    for (int i = 0; i < KF_N; i++) ms += f->buf[i] * f->buf[i];
    if (ms / KF_N < KF_SILENT) return;
    for (int i = 0; i < KF_N; i++) { f->re[f->bitrev[i]] = f->buf[i] * f->win[i]; f->im[i] = 0.0f; }
    fft(f);
    const int lo = f->kbmin < f->kmin ? f->kbmin : f->kmin;
    for (int k = lo - 1; k <= f->kmax + 1; k++) f->mag[k] = sqrtf(f->re[k] * f->re[k] + f->im[k] * f->im[k]);
    float tmp[KF_FINE] = {0}, bass[KF_FINE] = {0};
    const float sum = peaks(f, f->kmin, f->kmax, tmp);
    if (sum <= 0.0f) return;
    const float bsum = peaks(f, f->kbmin, f->kbmax, bass);
    float *d = f->fine + (size_t)w * KF_FINE;
    uint16_t *q = f->fr + (size_t)fi * 2 * KF_FINE;
    for (int i = 0; i < KF_FINE; i++) {
        d[i] += tmp[i] / sum;
        q[i] = (uint16_t)lrintf(tmp[i] / sum * KC_SCALE);
        if (bsum > 0.0f) q[KF_FINE + i] = (uint16_t)lrintf(bass[i] / bsum * KC_SCALE);
    }
    f->nf[w]++;
}

void kf_push(keyfind_t *f, const int16_t *pcm, int frames, int channels)
{
    if (!f) return;
    for (int i = 0; i < frames; i++) {
        float x = channels >= 2 ? ((float)pcm[channels * i] + (float)pcm[channels * i + 1]) * (0.5f / 32768.0f)
                                : (float)pcm[i] * (1.0f / 32768.0f);
        x = kar_bq_run(&f->lp[1], kar_bq_run(&f->lp[0], x));
        if (++f->phase < f->dec) continue;
        f->phase = 0;
        f->ob[f->ofill++] = x;
        if (f->ofill == KT_N) {
            onset_frame(f);
            memmove(f->ob, f->ob + KT_HOP, (KT_N - KT_HOP) * sizeof(float));
            f->ofill = KT_N - KT_HOP;
        }
        f->buf[f->fill++] = x;
        if (f->fill == KF_N) {
            frame(f);
            memmove(f->buf, f->buf + KF_HOP, (KF_N - KF_HOP) * sizeof(float));
            f->fill = KF_N - KF_HOP;
        }
    }
}

/* A MIDI file's notes in place of audio: the same frames and windows the spectra would have made (so the
 * sections, chords and the rest are the one code), but each frame's chroma is the notes sounding in it, by
 * overlap time x velocity, drums (channel 10) left out; the bass chroma is the notes at or below 220 Hz.
 * The pitch classes are exact, so there is no tuning to find. */
int kf_push_notes(keyfind_t *f, const mk_ev *ev, int n_ev, uint32_t dur_ms, float bpm)
{
    if (!f || !ev || n_ev <= 0) return -1;
    const float hop_ms = (float)KF_HOP * 1000.0f / f->rate, len_ms = (float)KF_N * 1000.0f / f->rate;
    const int nfr = (int)((float)dur_ms / hop_ms) + 1;
    if (nfr < 2 || nfr > 2000000) return -1;
    float (*tr)[12] = calloc((size_t)nfr, sizeof(*tr));
    float (*bs)[12] = calloc((size_t)nfr, sizeof(*bs));
    struct { uint32_t t; uint8_t vel; } open_[16][128];
    memset(open_, 0, sizeof(open_));
    int ok = tr && bs && grow(f, (nfr - 1) / KF_WINF) == 0 && grow_fr(f, nfr - 1) == 0;
    for (int i = 0; ok && i < n_ev; i++) {
        const mk_ev *e = &ev[i];
        if (e->ch == 9 || e->ch > 15 || e->a > 127) continue;
        if (e->kind == MK_NOTE_ON && e->b) {
            if (!open_[e->ch][e->a].vel) { open_[e->ch][e->a].t = e->t_ms; open_[e->ch][e->a].vel = e->b; }
        } else if (e->kind == MK_NOTE_OFF || e->kind == MK_NOTE_ON) {
            if (!open_[e->ch][e->a].vel) continue;
            const float a = (float)open_[e->ch][e->a].t, b = (float)e->t_ms, vel = (float)open_[e->ch][e->a].vel;
            open_[e->ch][e->a].vel = 0;
            const int pc = e->a % 12;
            const int i0 = (int)((a - len_ms) / hop_ms) < 0 ? 0 : (int)((a - len_ms) / hop_ms), i1 = (int)(b / hop_ms);
            for (int j = i0; j <= i1 && j < nfr; j++) {
                const float x0 = (float)j * hop_ms, x1 = x0 + len_ms;
                const float ov = (b < x1 ? b : x1) - (a > x0 ? a : x0);
                if (ov <= 0.0f) continue;
                if (e->a >= 36) tr[j][pc] += ov * vel;            /* from C2 (65 Hz) up */
                if (e->a <= 57) bs[j][pc] += ov * vel;            /* up to A3 (220 Hz) */
            }
        }
    }
    for (int j = 0; ok && j < nfr; j++) {
        float ts = 0.0f, bsum = 0.0f;
        for (int c = 0; c < 12; c++) { ts += tr[j][c]; bsum += bs[j][c]; }
        if (ts <= 0.0f) continue;                                 /* nothing sounding: no evidence */
        float *d = f->fine + (size_t)(j / KF_WINF) * KF_FINE;
        uint16_t *q = f->fr + (size_t)j * 2 * KF_FINE;
        for (int c = 0; c < 12; c++) {
            d[c * 10] += tr[j][c] / ts;
            q[c * 10] = (uint16_t)lrintf(tr[j][c] / ts * KC_SCALE);
            if (bsum > 0.0f) q[KF_FINE + c * 10] = (uint16_t)lrintf(bs[j][c] / bsum * KC_SCALE);
        }
        f->nf[j / KF_WINF]++;
    }
    free(tr);
    free(bs);
    if (!ok) return -1;
    f->nfr = nfr;
    f->nwin = (nfr - 1) / KF_WINF + 1;
    f->frame = nfr;
    f->from_notes = 1;
    f->bpm = bpm > 0.0f ? bpm : 0.0f;
    f->beat = 1.0f;
    return 0;
}

/* ---------------------------------------------------------------- sections */
typedef struct { int a, b, ev, key; float c[12], r; } sect_t;

static void sect_eval(sect_t *s, const float (*c)[12], const int *nf)
{
    memset(s->c, 0, sizeof(s->c));
    s->ev = 0;
    for (int w = s->a; w < s->b; w++) {
        for (int i = 0; i < 12; i++) s->c[i] += c[w][i];
        s->ev += nf[w];
    }
    s->key = best_key(s->c, &s->r);
}

static void sect_merge(sect_t *s, int *n, int i, const float (*c)[12], const int *nf)   /* i and i + 1 */
{
    s[i].b = s[i + 1].b;
    memmove(&s[i + 1], &s[i + 2], (size_t)(*n - i - 2) * sizeof(*s));
    (*n)--;
    sect_eval(&s[i], c, nf);
}

/* merge section i into whichever neighbour's key fits it better */
static void absorb(sect_t *s, int *n, int i, const float (*c)[12], const int *nf)
{
    if (i == 0) { sect_merge(s, n, 0, c, nf); return; }
    if (i == *n - 1) { sect_merge(s, n, i - 1, c, nf); return; }
    const float lp = kf_score(s[i].c, s[i - 1].key), ln = kf_score(s[i].c, s[i + 1].key);
    sect_merge(s, n, lp >= ln ? i - 1 : i, c, nf);
}

/* ---------------------------------------------------------------- chords */
/* how well a frame's chroma t (sums to 1) fits a triad: Pearson r with its 3-note template */
static float triad_fit(const float t[12], float sd, int chord)
{
    const int r = chord % 12, third = chord < 12 ? 4 : 3;
    const float in = t[r] + t[(r + third) % 12] + t[(r + 7) % 12];
    return (in - 0.25f) / (sd * 1.5f);                 /* sqrt(sum (T - 1/4)^2) = 1.5 */
}

/* a chord's place in the major key k (its note set): 2 = I ii iii IV V vi, 1 = bVII or III, 0 = other */
static int in_key(int chord, int k)
{
    const int d = ((chord % 12 - k) % 12 + 12) % 12;
    if (chord < 12) return d == 0 || d == 5 || d == 7 ? 2 : d == 10 || d == 4 ? 1 : 0;
    return d == 2 || d == 4 || d == 9 ? 2 : 0;
}

static void find_chords(keyfind_t *f, const int pc_of[KF_FINE], const key_map *m)
{
    const int n = f->nfr;
    if (n <= 0) return;
    const float hop_ms = (float)KF_HOP * 1000.0f / f->rate;
    float (*sc)[KC_STATES] = malloc((size_t)n * sizeof(*sc));
    unsigned char (*bk)[KC_STATES] = malloc((size_t)n * sizeof(*bk));
    signed char *path = malloc((size_t)n);
    if (!sc || !bk || !path) goto out;
    for (int i = 0; i < n; i++) {
        const uint16_t *q = f->fr + (size_t)i * 2 * KF_FINE;
        float t[12] = {0}, b[12] = {0}, ts = 0.0f, bs = 0.0f;
        for (int j = 0; j < KF_FINE; j++) { t[pc_of[j]] += q[j]; b[pc_of[j]] += q[KF_FINE + j]; }
        for (int j = 0; j < 12; j++) { ts += t[j]; bs += b[j]; }
        sc[i][24] = KC_NONE;
        if (ts <= 0.0f) { for (int c = 0; c < 24; c++) sc[i][c] = 0.0f; continue; }
        float var = 0.0f;
        for (int j = 0; j < 12; j++) { t[j] /= ts; var += (t[j] - 1.0f / 12.0f) * (t[j] - 1.0f / 12.0f); }
        const float sd = sqrtf(var > 1e-9f ? var : 1e-9f);
        /* the key at the frame's middle */
        const int key = kf_key_at(m, (uint32_t)(((float)i * KF_HOP + KF_N / 2) * 1000.0f / f->rate));
        const int ks = key < 0 ? -1 : key_set(key);
        for (int c = 0; c < 24; c++) {
            float v = triad_fit(t, sd, c);
            if (bs > 0.0f) v += KC_BASS_W * b[c % 12] / bs;
            if (ks >= 0) v += KC_KEY_W * 0.5f * (float)in_key(c, ks);
            sc[i][c] = v;
        }
    }
    /* the best path, a change costing KC_SWITCH */
    float dp[KC_STATES], nd[KC_STATES];
    for (int c = 0; c < KC_STATES; c++) dp[c] = sc[0][c];
    for (int i = 1; i < n; i++) {
        int bp = 0;
        for (int c = 1; c < KC_STATES; c++) if (dp[c] > dp[bp]) bp = c;
        for (int c = 0; c < KC_STATES; c++) {
            const float stay = dp[c], jump = dp[bp] - KC_SWITCH;
            nd[c] = (stay >= jump ? stay : jump) + sc[i][c];
            bk[i][c] = (unsigned char)(stay >= jump ? c : bp);
        }
        memcpy(dp, nd, sizeof(dp));
    }
    int c = 0;
    for (int j = 1; j < KC_STATES; j++) if (dp[j] > dp[c]) c = j;
    for (int i = n - 1; i >= 0; i--) { path[i] = (signed char)(c == 24 ? -1 : c); c = bk[i][c]; }
    /* the timeline: a change starts halfway between the two frames' middles */
    int cnt = 0;
    for (int i = 0; i < n; i++) if (!i || path[i] != path[i - 1]) cnt++;
    if (cnt > KF_CHORDS_MAX) cnt = KF_CHORDS_MAX;
    f->ch = malloc((size_t)cnt * sizeof(*f->ch));
    if (!f->ch) goto out;
    f->ch_n = 0;
    for (int i = 0; i < n && f->ch_n < cnt; i++) {
        if (i && path[i] == path[i - 1]) continue;
        f->ch[f->ch_n].ms = i ? (uint32_t)(((float)i + 0.5f) * hop_ms) : 0u;
        f->ch[f->ch_n].chord = path[i];
        f->ch_n++;
    }
out:
    free(sc);
    free(bk);
    free(path);
}

/* ---------------------------------------------------------------- tempo */
static float acf_at(const float *a, int na, float lag)            /* linear between whole lags */
{
    const int i = (int)lag;
    if (i < 0 || i + 1 >= na) return 0.0f;
    const float fr = lag - (float)i;
    return a[i] + fr * (a[i + 1] - a[i]);
}

static void find_tempo(keyfind_t *f)
{
    f->bpm = f->beat = 0.0f;
    const float fps = f->rate / (float)KT_HOP;
    const int n = f->on_n;
    if (n < (int)(KT_MIN_S * fps)) return;
    const int lmin = (int)floorf(60.0f * fps / KT_HI_BPM), lmax = (int)ceilf(60.0f * fps / KT_LO_BPM);
    const int na = KT_BEATS * (lmax + 1) + 2;
    float *e = malloc((size_t)n * sizeof(float)), *acf = calloc((size_t)na, sizeof(float));
    double *cs = malloc((size_t)(n + 1) * sizeof(double));
    if (!e || !acf || !cs) goto out;
    /* the curve less its local mean (half a second each side), rises only */
    cs[0] = 0.0;
    for (int i = 0; i < n; i++) cs[i + 1] = cs[i] + f->on[i];
    const int h = (int)(0.5f * fps);
    for (int i = 0; i < n; i++) {
        const int a = i - h < 0 ? 0 : i - h, b = i + h + 1 > n ? n : i + h + 1;
        const float d = f->on[i] - (float)((cs[b] - cs[a]) / (double)(b - a));
        e[i] = d > 0.0f ? d : 0.0f;
    }
    for (int l = 0; l < na && l < n; l++) {
        double s = 0.0;
        for (int i = 0; i + l < n; i++) s += (double)e[i] * e[i + l];
        acf[l] = (float)(s / (double)(n - l));
    }
    if (acf[0] <= 0.0f) goto out;
    /* the beat: the lag whose first KT_BEATS multiples line up best (a backbeat makes two beats line up
     * better than one, but not two, four, six and eight better than one to four), weighed toward KT_MID_BPM.
     * In fractional lags: four beats of 40.4 hops are 161.5, and the peaks are a hop or two wide. */
    float best = -1.0f, lf = 0.0f;
    for (float l = (float)lmin; l <= (float)lmax; l += 0.05f) {
        const float bpm = 60.0f * fps / l, o = log2f(bpm / KT_MID_BPM) / KT_OCT;
        float s = 0.0f;
        for (int k = 1; k <= KT_BEATS; k++) s += acf_at(acf, na, l * (float)k);
        s *= expf(-0.5f * o * o);
        if (s > best) { best = s; lf = l; }
    }
    f->beat = acf_at(acf, na, lf) / acf[0];
    if (f->beat >= KT_BEAT_MIN && lf > 0.0f) f->bpm = 60.0f * fps / lf;
out:
    free(e);
    free(acf);
    free(cs);
}

float kf_tempo(const keyfind_t *f) { return f ? f->bpm : 0.0f; }

int kf_chords(const keyfind_t *f, const chord_seg **out)
{
    if (out) *out = f ? f->ch : NULL;
    return f && f->ch ? f->ch_n : 0;
}

void kf_finish(keyfind_t *f, key_map *m, kf_info *info)
{
    m->n = 1;
    m->main = -1;
    m->bpm = 0.0f;
    m->seg[0].ms = 0;
    m->seg[0].key = -1;
    if (info) memset(info, 0, sizeof(*info));
    if (!f || !f->nwin) return;
    const int nw = f->nwin;

    /* the tuning: the mean place of all the peaks within a semitone */
    double sx = 0.0, sy = 0.0;
    for (int w = 0; w < nw; w++)
        for (int i = 0; i < KF_FINE; i++) {
            const double t = f->fine[(size_t)w * KF_FINE + i], ang = 2.0 * 3.14159265358979 * (i % 10) / 10.0;
            sx += t * cos(ang);
            sy += t * sin(ang);
        }
    const float off = (float)(atan2(sy, sx) * 10.0 / (2.0 * 3.14159265358979));      /* in 10-cent steps */
    int pc_of[KF_FINE];
    for (int i = 0; i < KF_FINE; i++) pc_of[i] = (((int)floorf(((float)i - off) / 10.0f + 0.5f)) % 12 + 12) % 12;

    float (*c)[12] = calloc((size_t)nw, sizeof(*c));
    float (*score)[12] = calloc((size_t)nw, sizeof(*score));
    unsigned char (*back)[12] = calloc((size_t)nw, sizeof(*back));
    sect_t *sec = calloc((size_t)nw, sizeof(*sec));
    if (!c || !score || !back || !sec) goto out;
    int windows = 0;
    for (int w = 0; w < nw; w++) {
        for (int i = 0; i < KF_FINE; i++) c[w][pc_of[i]] += f->fine[(size_t)w * KF_FINE + i];
        windows += f->nf[w] > 0;
    }
    if (!windows) goto out;

    /* each window's fit to the 12 note sets, seen with its neighbours */
    for (int w = 0; w < nw; w++) {
        float sw[12] = {0};
        int ev = 0;
        for (int j = w - KF_SMOOTH; j <= w + KF_SMOOTH; j++) {
            if (j < 0 || j >= nw) continue;
            for (int i = 0; i < 12; i++) sw[i] += c[j][i];
            ev += f->nf[j];
        }
        for (int s = 0; s < 12; s++) {
            const float a = kf_score(sw, s), b = kf_score(sw, 12 + (s + 9) % 12);
            score[w][s] = ev ? (a > b ? a : b) : 0.0f;
        }
    }
    /* the best path through them, a change costing KF_SWITCH */
    float dp[12], nd[12];
    for (int s = 0; s < 12; s++) dp[s] = score[0][s];
    for (int w = 1; w < nw; w++) {
        int bp = 0;
        for (int s = 1; s < 12; s++) if (dp[s] > dp[bp]) bp = s;
        for (int s = 0; s < 12; s++) {
            const float stay = dp[s], jump = dp[bp] - KF_SWITCH;
            nd[s] = (stay >= jump ? stay : jump) + score[w][s];
            back[w][s] = (unsigned char)(stay >= jump ? s : bp);
        }
        memcpy(dp, nd, sizeof(dp));
    }
    int s = 0;
    for (int j = 1; j < 12; j++) if (dp[j] > dp[s]) s = j;
    int n = 0;
    for (int w = nw - 1; w >= 0; w--) {                       /* sections, last first */
        if (!n || sec[n - 1].key != s) { sec[n].b = w + 1; sec[n].key = s; n++; }
        sec[n - 1].a = w;
        s = back[w][s];
    }
    for (int i = 0; i < n / 2; i++) { sect_t t = sec[i]; sec[i] = sec[n - 1 - i]; sec[n - 1 - i] = t; }
    for (int i = 0; i < n; i++) sect_eval(&sec[i], c, f->nf);

    /* tidy: one merge at a time, until none is due */
    for (int again = 1; again && n > 1;) {
        again = 0;
        for (int i = 0; i < n && !again; i++)                  /* nothing heard */
            if (!sec[i].ev) { absorb(sec, &n, i, c, f->nf); again = 1; }
        for (int i = 0; i + 1 < n && !again; i++)              /* the same notes */
            if (key_set(sec[i].key) == key_set(sec[i + 1].key)) { sect_merge(sec, &n, i, c, f->nf); again = 1; }
        if (!again) {                                          /* too short: the shortest first */
            int sh = -1;
            for (int i = 0; i < n; i++)
                if (sec[i].b - sec[i].a < KF_MIN_W && (sh < 0 || sec[i].b - sec[i].a < sec[sh].b - sec[sh].a)) sh = i;
            if (sh >= 0) { absorb(sec, &n, sh, c, f->nf); again = 1; }
        }
        for (int i = 0; i + 1 < n && !again; i++) {            /* not clearly different keys */
            const float da = sec[i].r - kf_score(sec[i].c, sec[i + 1].key);
            const float db = sec[i + 1].r - kf_score(sec[i + 1].c, sec[i].key);
            if (da < KF_APART || db < KF_APART) { sect_merge(sec, &n, i, c, f->nf); again = 1; }
        }
        if (!again && n > KF_SEGS) {
            int sh = 0;
            for (int i = 1; i < n; i++) if (sec[i].b - sec[i].a < sec[sh].b - sec[sh].a) sh = i;
            absorb(sec, &n, sh, c, f->nf);
            again = 1;
        }
    }

    /* the map: a section's key only where it stands out */
    const float sec_ms = (float)KF_WINF * KF_HOP * 1000.0f / f->rate;
    int longest = 0;
    m->n = 0;
    for (int i = 0; i < n; i++) {
        const float mg = sec[i].r - other_set(sec[i].c, sec[i].key);
        const int key = sec[i].r >= KF_R_MIN && mg >= KF_M_MIN ? sec[i].key : -1;
        if (sec[i].ev > sec[longest].ev) longest = i;
        if (m->n && m->seg[m->n - 1].key == key) continue;
        m->seg[m->n].ms = m->n ? (uint32_t)(sec[i].a * sec_ms) : 0u;
        m->seg[m->n].key = (int8_t)key;
        m->n++;
    }
    {
        const float mg = sec[longest].r - other_set(sec[longest].c, sec[longest].key);
        m->main = sec[longest].r >= KF_R_MIN && mg >= KF_M_MIN ? (int8_t)sec[longest].key : -1;
        if (info) {
            info->r = sec[longest].r;
            info->margin = mg;
        }
    }
    if (info) {
        info->tuning_cents = off * 10.0f;
        info->windows = windows;
    }
    free(f->ch);
    f->ch = NULL;
    f->ch_n = 0;
    find_chords(f, pc_of, m);
    if (!f->from_notes) find_tempo(f);
    m->bpm = f->bpm;
    if (info) info->beat = f->beat;
out:
    free(c);
    free(score);
    free(back);
    free(sec);
}
