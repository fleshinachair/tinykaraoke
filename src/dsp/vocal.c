/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "vocal.h"
#include "dsp.h"            /* vt_scale (src/tv stand-in) */
#include "keyfind.h"         /* kf_chord_has */

#include <string.h>

#define GATE_DB        (-55.0f)
#define HARM_LEVEL     0.55f
#define HARM_PAN       0.35f     /* harmony sits a little to the right, lead centre */
#define ECHO_LP_HZ     3500.0f
#define ECHO_HP_HZ     180.0f

void vocal_init(vocal_t *v, float sr)
{
    memset(v, 0, sizeof(*v));
    v->sr = sr;
    cher_init(&v->cher, sr);
    cher_set_auto(&v->cher, 1);
    psola_init(&v->lead);
    psola_init(&v->harm);
    verb_init(&v->verb, sr);
    v->comp_gr = 1.0f;
    v->ds_gain = 1.0f;
    v->in_gain = 1.0f;
    vocal_params p = {0};
    p.echo_ms_l = 110.0f;
    p.echo_ms_r = 165.0f;
    p.echo_fb = 0.25f;
    p.scale = VT_SCALE_CHROMATIC;
    p.chord = -1;
    v->p.polish = -1.0f;            /* force the first vocal_set to build the filters */
    vocal_set(v, &p);
    v->echo_len[0] = p.echo_ms_l * 0.001f * sr;
    v->echo_len[1] = p.echo_ms_r * 0.001f * sr;
}

int vocal_harmony_interval(int harmony, int note, int root, int scale, int chord)
{
    if ((harmony == KAR_HARM_THIRD || harmony == KAR_HARM_FIFTH) && note >= 0 && kf_chord_has(chord, note % 12)) {
        int h = note;
        for (int steps = harmony == KAR_HARM_THIRD ? 1 : 2; steps > 0; steps--)
            do h++; while (!kf_chord_has(chord, h % 12));
        return h - note;
    }
    switch (harmony) {
    case KAR_HARM_OCT_DOWN: return -12;
    case KAR_HARM_THIRD:
        if (scale == VT_SCALE_CHROMATIC || note < 0) return 4;
        return cher_scale_step(note, 2, root, scale) - note;
    case KAR_HARM_FIFTH:
        if (scale == VT_SCALE_CHROMATIC || note < 0) return 7;
        return cher_scale_step(note, 4, root, scale) - note;
    default: return 0;
    }
}

void vocal_set(vocal_t *v, const vocal_params *np)
{
    vocal_params p = *np;
    p.polish = kar_clampf(p.polish, 0.0f, 1.0f);
    p.tune = kar_clampf(p.tune, 0.0f, 1.0f);
    p.echo = kar_clampf(p.echo, 0.0f, 1.0f);
    p.reverb = kar_clampf(p.reverb, 0.0f, 1.0f);
    p.mic_gain_db = kar_clampf(p.mic_gain_db, -12.0f, 24.0f);
    if (p.harmony < 0 || p.harmony >= KAR_HARM_COUNT) p.harmony = KAR_HARM_OFF;
    if (p.chord < -1 || p.chord > 23) p.chord = -1;
    if (p.echo_ms_l < 20.0f) p.echo_ms_l = 20.0f;
    if (p.echo_ms_r < 20.0f) p.echo_ms_r = 20.0f;
    if (p.echo_ms_l > 1400.0f) p.echo_ms_l = 1400.0f;
    if (p.echo_ms_r > 1400.0f) p.echo_ms_r = 1400.0f;
    p.echo_fb = kar_clampf(p.echo_fb, 0.0f, 0.7f);
    p.tight = kar_clampf(p.tight, 0.0f, 1.0f);
    p.speaker = p.speaker ? 1 : 0;
    if (p.speaker && p.echo_fb > 0.2f) p.echo_fb = 0.2f;      /* repeats feed the room too */

    const float sr = v->sr;
    if (p.polish != v->p.polish || p.speaker != v->p.speaker) {
        float a = p.polish;
        float hpf = 75.0f + 45.0f * a;                         /* rumble and handling noise */
        if (p.speaker && hpf < 150.0f) hpf = 150.0f;           /* a handheld mic's boom feeds back first */
        kar_bq_highpass(&v->hpf1, hpf, 0.5412f, sr);           /* 4th-order Butterworth pair */
        kar_bq_highpass(&v->hpf2, hpf, 1.3066f, sr);
        kar_bq_peak(&v->pres, 3500.0f, 0.9f, 4.5f * a, sr);    /* presence */
        kar_bq_highshelf(&v->air, 10000.0f, 3.0f * a, sr);     /* air */
        kar_bq_lowpass(&v->ds_lp1, 5500.0f, 0.5412f, sr);      /* de-ess split */
        kar_bq_lowpass(&v->ds_lp2, 5500.0f, 1.3066f, sr);
        v->comp_thr_db = -14.0f - 14.0f * a;                   /* -14 .. -28 dBFS */
        v->comp_ratio = 1.0f + 4.0f * a;                       /* 1:1 .. 5:1 */
        /* make-up lifts quiet sound, room included: half as much in speaker mode */
        v->comp_makeup = kar_db_to_lin(-v->comp_thr_db * (1.0f - 1.0f / v->comp_ratio) * (p.speaker ? 0.225f : 0.45f));
    }
    v->in_gain = kar_db_to_lin(p.mic_gain_db);

    /* tuning: strength reaches 100% at a third of the knob, then the retune gets faster */
    float t = p.tune;
    float retune = t >= 0.95f ? -1.0f : 220.0f * (1.0f - t) * (1.0f - t);
    cher_set_params(&v->cher, p.root, p.scale, retune, GATE_DB, -1, 0.0f);
    psola_set_tight(&v->lead, p.tight);
    psola_set_tight(&v->harm, p.tight);
    verb_set(&v->verb, p.speaker ? p.reverb * 0.7f : p.reverb);
    v->p = p;
}

static float polish_sample(vocal_t *v, float x)
{
    const float a = v->p.polish;
    x = kar_bq_run(&v->hpf2, kar_bq_run(&v->hpf1, x));
    if (a <= 0.0f) return x;
    /* compressor: feed-forward, power detector, soft knee */
    const float att = kar_onepole_coef(4.0f, v->sr), rel = kar_onepole_coef(140.0f, v->sr);
    float pw = x * x;
    v->comp_env += (pw > v->comp_env ? att : rel) * (pw - v->comp_env);
    v->comp_env = kar_flush(v->comp_env);
    float lvl = 10.0f * log10f(v->comp_env + 1e-12f);
    float over = lvl - v->comp_thr_db, knee = 6.0f, gr_db = 0.0f;
    if (over > knee * 0.5f) gr_db = over * (1.0f - 1.0f / v->comp_ratio);
    else if (over > -knee * 0.5f) { float k = over + knee * 0.5f; gr_db = (1.0f - 1.0f / v->comp_ratio) * k * k / (2.0f * knee); }
    float g = kar_db_to_lin(-gr_db) * v->comp_makeup;
    v->comp_gr += kar_onepole_coef(2.0f, v->sr) * (g - v->comp_gr);
    x *= v->comp_gr;
    /* de-esser: split at 5.5 kHz, duck the top when it dominates the band */
    float lo = kar_bq_run(&v->ds_lp2, kar_bq_run(&v->ds_lp1, x));
    float hi = x - lo;
    const float de = kar_onepole_coef(2.0f, v->sr), dr = kar_onepole_coef(60.0f, v->sr);
    float ah = hi * hi, aa = x * x;
    v->ds_env_hi += (ah > v->ds_env_hi ? de : dr) * (ah - v->ds_env_hi);
    v->ds_env_all += (aa > v->ds_env_all ? de : dr) * (aa - v->ds_env_all);
    v->ds_env_hi = kar_flush(v->ds_env_hi);
    v->ds_env_all = kar_flush(v->ds_env_all);
    float target = 1.0f;
    if (v->ds_env_hi > 1e-6f && v->ds_env_hi > 0.35f * v->ds_env_all) {
        float ratio = v->ds_env_hi / (0.35f * v->ds_env_all + 1e-12f);   /* >1 when sibilant */
        float red = 1.0f / sqrtf(ratio);                               /* up to -10 dB at full polish */
        float floor_g = kar_db_to_lin(-10.0f * a);
        target = red < floor_g ? floor_g : red;
    }
    v->ds_gain += (target < v->ds_gain ? de : dr) * (target - v->ds_gain);
    x = lo + hi * v->ds_gain;
    /* presence + air */
    return kar_bq_run(&v->air, kar_bq_run(&v->pres, x));
}

static float echo_read(const float *buf, int w, float delay)
{
    float rp = (float)w - delay;
    while (rp < 0.0f) rp += (float)VOC_ECHO_N;
    int i0 = (int)rp;
    float fr = rp - (float)i0;
    float a = buf[i0 & (VOC_ECHO_N - 1)], b = buf[(i0 + 1) & (VOC_ECHO_N - 1)];
    return a + fr * (b - a);
}

void vocal_process(vocal_t *v, const float *in, float *out_l, float *out_r, int n)
{
    const vocal_params *p = &v->p;
    const float sr = v->sr;
    cher_t *c = &v->cher;

    /* lead character: preset shift + formant, plus the Formant options */
    float shift = p->shift_st, formant = p->formant_st;
    if (p->harmony == KAR_HARM_FORMANT_DOWN) { formant -= 5.0f; shift -= p->follow_st; }
    if (p->harmony == KAR_HARM_FORMANT_UP)   { formant += 5.0f; shift += p->follow_st; }
    if (p->follow_st > 0.0f && p->harmony != KAR_HARM_FORMANT_DOWN && p->harmony != KAR_HARM_FORMANT_UP) {
        /* Monster / Chipmunk presets default to Monster */
        shift -= p->follow_st;
        formant -= 5.0f;
    }
    int harm_on = (p->harmony == KAR_HARM_OCT_DOWN || p->harmony == KAR_HARM_THIRD || p->harmony == KAR_HARM_FIFTH);
    v->psola_goal = (p->tune > 0.0f || shift != 0.0f || formant != 0.0f || harm_on) ? 1.0f : 0.0f;
    const float strength = kar_clampf(p->tune / 0.35f, 0.0f, 1.0f);
    const float formant_ratio = powf(2.0f, formant / 12.0f);
    const float xf = kar_onepole_coef(25.0f, sr);
    const float met = kar_onepole_coef(30.0f, sr);
    const float echo_ret = p->echo * 0.55f;
    const float echo_fb = p->echo_fb * (0.4f + 0.6f * p->echo);
    const float lp_a = 1.0f - expf(-2.0f * KAR_PI * ECHO_LP_HZ / sr);
    const float hp_a = 1.0f - expf(-2.0f * KAR_PI * ECHO_HP_HZ / sr);
    const float len_goal[2] = { p->echo_ms_l * 0.001f * sr, p->echo_ms_r * 0.001f * sr };
    const float len_glide = kar_onepole_coef(80.0f, sr);

    int interval = 0;
    for (int i = 0; i < n; i++) {
        float x = polish_sample(v, in[i] * v->in_gain);
        v->meter_in_rms += met * (x * x - v->meter_in_rms);
        v->meter_in_rms = kar_flush(v->meter_in_rms);

        cher_push(c, x);
        float lr_full = cher_lead_lr(c);
        float t0 = (c->voiced && c->f0 > 0.0f) ? sr / c->f0 : 0.0f;
        float lead_lr = lr_full * strength + shift / 12.0f;

        v->psola_mix += xf * (v->psola_goal - v->psola_mix);
        float lead = x;
        if (v->psola_mix > 0.0005f) {
            float wet = psola_process(&v->lead, c, t0, powf(2.0f, lead_lr), formant_ratio, 0.0f);
            lead = x + v->psola_mix * (wet - x);
        }

        float harm = 0.0f;
        float hgoal = (harm_on && c->voiced) ? 1.0f : 0.0f;
        v->harm_mix += xf * (hgoal - v->harm_mix);
        if (harm_on || v->harm_mix > 0.0005f) {
            int note = c->note;
            interval = vocal_harmony_interval(p->harmony, note, p->root, p->scale, p->chord);
            float hr = powf(2.0f, lead_lr + (float)interval / 12.0f);
            harm = psola_process(&v->harm, c, t0, hr, formant_ratio, 0.0f) * v->harm_mix * HARM_LEVEL;
        }

        float l = lead + harm * (1.0f - HARM_PAN);
        float r = lead + harm * (1.0f + HARM_PAN);
        float mono = lead + harm;

        /* echo: stereo slapback with a darkened, thinned feedback path */
        float e_out[2];
        for (int ch = 0; ch < 2; ch++) {
            v->echo_len[ch] += len_glide * (len_goal[ch] - v->echo_len[ch]);
            float d = echo_read(v->echo_buf[ch], v->echo_w, v->echo_len[ch]);
            v->echo_lp[ch] += lp_a * (d - v->echo_lp[ch]);
            v->echo_hp[ch] += hp_a * (v->echo_lp[ch] - v->echo_hp[ch]);
            float fbk = v->echo_lp[ch] - v->echo_hp[ch];
            v->echo_lp[ch] = kar_flush(v->echo_lp[ch]);
            v->echo_hp[ch] = kar_flush(v->echo_hp[ch]);
            v->echo_buf[ch][v->echo_w] = kar_flush(mono * (p->echo > 0.0f ? 1.0f : 0.0f) + fbk * echo_fb);
            e_out[ch] = fbk;
        }
        v->echo_w = (v->echo_w + 1) & (VOC_ECHO_N - 1);
        l += e_out[0] * echo_ret;
        r += e_out[1] * echo_ret;

        /* reverb: mono send, stereo return added in place */
        verb_process(&v->verb, mono, &l, &r);

        out_l[i] = l;
        out_r[i] = r;
        float pk = fabsf(l) > fabsf(r) ? fabsf(l) : fabsf(r);
        if (pk > v->meter_out_peak) v->meter_out_peak = pk;
    }

    v->meter_voiced = c->voiced;
    if (c->voiced && c->f0 > 0.0f) {
        int q = cher_quantize(c->f0_midi, p->root, p->scale, -1);
        v->meter_cents = (c->f0_midi - (float)q) * 100.0f;
        v->meter_midi = c->f0_midi;
    } else {
        v->meter_cents = 0.0f;
        v->meter_midi = 0.0f;
    }
    (void)interval;
}
