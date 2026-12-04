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

static void fft(keyfind_t *f)
{
    for (int len = 2; len <= KF_N; len <<= 1) {
        const int half = len >> 1, step = KF_N / len;
        for (int i = 0; i < KF_N; i += len)
            for (int j = 0; j < half; j++) {
                const float wr = f->twc[j * step], wi = f->tws[j * step];
                const int a = i + j, b = a + half;
                const float tr = f->re[b] * wr - f->im[b] * wi, ti = f->re[b] * wi + f->im[b] * wr;
                f->re[b] = f->re[a] - tr; f->im[b] = f->im[a] - ti;
                f->re[a] += tr;           f->im[a] += ti;
            }
    }
}

static void frame(keyfind_t *f)
{
    const int w = f->frame++ / KF_WINF;
    if (grow(f, w) != 0) return;
    if (w >= f->nwin) f->nwin = w + 1;
    float ms = 0.0f;
    for (int i = 0; i < KF_N; i++) ms += f->buf[i] * f->buf[i];
    if (ms / KF_N < KF_SILENT) return;
    for (int i = 0; i < KF_N; i++) { f->re[f->bitrev[i]] = f->buf[i] * f->win[i]; f->im[i] = 0.0f; }
    fft(f);
    float mx = 0.0f;
    for (int k = f->kmin - 1; k <= f->kmax + 1; k++) {
        f->mag[k] = sqrtf(f->re[k] * f->re[k] + f->im[k] * f->im[k]);
        if (k >= f->kmin && k <= f->kmax && f->mag[k] > mx) mx = f->mag[k];
    }
    const float thr = mx * KF_PEAK;
    float tmp[KF_FINE] = {0}, sum = 0.0f;
    for (int k = f->kmin; k <= f->kmax; k++) {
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
        tmp[fb] += wt;
        sum += wt;
    }
    if (sum <= 0.0f) return;
    float *d = f->fine + (size_t)w * KF_FINE;
    for (int i = 0; i < KF_FINE; i++) d[i] += tmp[i] / sum;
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
        f->buf[f->fill++] = x;
        if (f->fill == KF_N) {
            frame(f);
            memmove(f->buf, f->buf + KF_HOP, (KF_N - KF_HOP) * sizeof(float));
            f->fill = KF_N - KF_HOP;
        }
    }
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

void kf_finish(keyfind_t *f, key_map *m, kf_info *info)
{
    m->n = 1;
    m->main = -1;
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
out:
    free(c);
    free(score);
    free(back);
    free(sec);
}
