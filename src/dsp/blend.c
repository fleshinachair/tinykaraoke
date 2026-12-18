/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "blend.h"

#include <string.h>

#define LT_S          1.5f            /* loudness memory */
#define QUIET_S       2.0f            /* music gone this long: forget it */
#define SING_HOLD_S   0.25f
#define DUCK_IN_MS    60.0f
#define DUCK_OUT_MS   400.0f
#define DUCK_Q        0.7f

void blend_init(blend_t *b, float sr)
{
    memset(b, 0, sizeof(*b));
    b->sr = sr;
    b->boost_max = BLEND_RANGE_DB;
    kar_bq_highpass(&b->hp, 120.0f, 0.707f, sr);
    /* band-pass, 0 dB at the centre (RBJ) */
    const float w = 2.0f * KAR_PI * BLEND_DUCK_HZ / sr, c = cosf(w), al = sinf(w) / (2.0f * DUCK_Q);
    for (int ch = 0; ch < 2; ch++) kar_bq_set(&b->bp[ch], al, 0.0f, -al, 1.0f + al, -2.0f * c, 1.0f - al);
}

static void remember(float *lt, int *seen, float db, float a)
{
    if (!*seen) { *lt = db; *seen = 1; }
    else *lt += a * (db - *lt);
}

float blend_process(blend_t *b, int on, float voice_ms, int voiced, float *tl, float *tr, int n)
{
    if (n <= 0) return kar_db_to_lin(b->gain_db);
    const float dt = (float)n / b->sr;
    const float a = 1.0f - expf(-dt / LT_S);

    /* the music's loudness */
    float ms = 0.0f;
    for (int i = 0; i < n; i++) {
        const float m = kar_bq_run(&b->hp, 0.5f * (tl[i] + tr[i]));
        ms += m * m;
    }
    const float mdb = 10.0f * log10f(ms / (float)n + 1e-12f);
    if (mdb > BLEND_MUSIC_DB) { remember(&b->music_lt, &b->music_seen, mdb, a); b->music_quiet = 0.0f; }
    else if ((b->music_quiet += dt) > QUIET_S) b->music_seen = 0;

    /* the voice's, only while singing */
    const float vdb = 10.0f * log10f(voice_ms + 1e-12f);
    if (vdb > BLEND_SING_DB && voiced) b->sing_hold = SING_HOLD_S;
    else if (b->sing_hold > 0.0f) b->sing_hold -= dt;
    b->singing = vdb > BLEND_SING_DB && b->sing_hold > 0.0f;
    if (b->singing) remember(&b->voice_lt, &b->voice_seen, vdb, a);

    /* the voice gain: toward the music, held between phrases, home with no music */
    float target = b->gain_db, cut = b->music_db;
    if (!on || !b->music_seen) { target = 0.0f; cut = 0.0f; }
    else if (b->singing && b->voice_seen) {
        const int spk = b->cut_max > 0.0f;
        const float need = b->music_lt + (spk ? BLEND_SPEAKER_OFFSET_DB : BLEND_OFFSET_DB) - b->voice_lt;
        target = kar_clampf(need, -BLEND_RANGE_DB, b->boost_max);
        /* a voice that can't be raised more (speaker mode: more voice = more feedback) gets the rest
         * from the music instead, which isn't in the mic's loop. In speaker mode the track also
         * bleeds into the mic, so the voice measures louder than it is: the music is never left alone */
        if (spk) cut = -kar_clampf(need - b->boost_max > BLEND_SPEAKER_FLOOR_DB ? need - b->boost_max : BLEND_SPEAKER_FLOOR_DB,
                                   0.0f, b->cut_max);
        else cut = 0.0f;
    }
    if (target > b->boost_max) target = b->boost_max;                 /* speaker mode came on while boosted */
    if (b->cut_max <= 0.0f) cut = 0.0f;
    const float step = BLEND_SLEW_DB_S * dt;
    b->gain_db += kar_clampf(target - b->gain_db, -step, step);
    const float m0 = kar_db_to_lin(b->music_db);
    b->music_db += kar_clampf(cut - b->music_db, -step, step);
    const float m1 = kar_db_to_lin(b->music_db);

    /* room for the words: the band cut, eased across the block */
    const float full = 1.0f - kar_db_to_lin(BLEND_DUCK_DB);
    const float goal = on && b->singing && b->music_seen ? full : 0.0f;
    const float k0 = b->duck_k;
    b->duck_k += (1.0f - expf(-dt * 1000.0f / (goal > k0 ? DUCK_IN_MS : DUCK_OUT_MS))) * (goal - k0);
    b->duck_k = kar_flush(b->duck_k);
    const float dk = (b->duck_k - k0) / (float)n;
    for (int i = 0; i < n; i++) {
        const float k = k0 + dk * (float)(i + 1);
        const float bl = kar_bq_run(&b->bp[0], tl[i]), br = kar_bq_run(&b->bp[1], tr[i]);   /* always run: no step when it starts */
        const float mg = m0 + (m1 - m0) * (float)(i + 1) / (float)n;
        tl[i] = (tl[i] - k * bl) * mg;
        tr[i] = (tr[i] - k * br) * mg;
    }
    return kar_db_to_lin(b->gain_db);
}

float blend_duck_db(const blend_t *b) { return kar_lin_to_db(1.0f - b->duck_k); }
