/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * The live vocal chain (audio thread, fixed-size state, no allocation):
 *
 *   mic (mono) -> gain -> POLISH: high-pass, compressor, de-esser, presence + air
 *              -> PITCH: TinyVoice's tracker (cher) + two TD-PSOLA voices (psola):
 *                        lead = corrected / shifted / formant-moved voice,
 *                        harmony = a second voice an interval away (-1 oct, 3rd, 5th)
 *                 or VOCODER (vocoder preset): TinyVoice's 16-band vocoder (daft), its synth
 *                        playing the sung note snapped to the key, the harmony note and the
 *                        chord's root, levelled to the dry voice
 *              -> ECHO (stereo slapback, send) + REVERB (TinyVoice's plate, send)
 *              -> stereo vocal bus
 *
 * Everything the 8 encoders and the presets touch lives in vocal_params; the
 * engine copies a fresh set in once per block (vocal_set).
 */
#ifndef TINYKARAOKE_VOCAL_H
#define TINYKARAOKE_VOCAL_H

#include "cher.h"
#include "daft.h"
#include "psola.h"
#include "verb.h"
#include "kar_util.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KAR_HARM_OFF = 0, KAR_HARM_OCT_DOWN, KAR_HARM_THIRD, KAR_HARM_FIFTH, KAR_HARM_COUNT
} kar_harmony;

typedef struct {
    float mic_gain_db;     /* input trim, -12..+24 dB */
    float polish;          /* 0..1 */
    float tune;            /* 0..1: 0 off, ~0.35 full-strength natural, 1 instant hard snap */
    int   harmony;         /* kar_harmony */
    float formant;         /* -1..1, the Formant knob: the voice's formants down / up to VOCAL_FORMANT_ST (VOC_FORMANT_ST on the
                            * vocoder); with follow_st the pitch goes the same way (Monster -1 .. Chipmunk +1) */
    float echo;            /* 0..1 */
    float reverb;          /* 0..1 */
    int   root, scale;     /* the key tuning and the harmony intervals follow (vt_scale) */
    int   chord;           /* the chord playing (keyfind.h numbering), -1 none: +3rd / +5th sing its notes */
    /* preset character (not on an encoder) */
    float shift_st;        /* lead pitch shift, semitones */
    float formant_st;      /* lead formant shift, semitones */
    float follow_st;       /* >0: the Formant knob also shifts pitch, this far at either end (Monster / Chipmunk) */
    float tight;           /* 0..1 PSOLA hard-tune character */
    float echo_ms_l, echo_ms_r, echo_fb;
    int   vocoder;         /* 1: the vocoder replaces the PSOLA voices (Pitch Tune = how hard its notes snap) */
    int   speaker;         /* speaker mode (speaker.h): higher low cut, less make-up, shorter tails */
} vocal_params;

#define VOCAL_FORMANT_ST 5.0f  /* the Formant knob's reach on the voice, semitones */

#define VOC_ECHO_N 65536   /* power of two: ~1.48 s at 44.1 kHz */

typedef struct {
    float sr;
    vocal_params p;

    /* polish */
    kar_biquad hpf1, hpf2, pres, air, ds_lp1, ds_lp2;
    float comp_env, comp_gr;          /* detector (power) and smoothed gain */
    float comp_thr_db, comp_ratio, comp_makeup;
    float ds_env_hi, ds_env_all, ds_gain;
    float in_gain;

    /* pitch */
    cher_t cher;
    psola_voice lead, harm;
    float psola_mix, psola_goal;      /* 0 = dry voice, 1 = through PSOLA */
    float harm_mix;                   /* smoothed harmony level */
    float harm_interval;              /* semitones, smoothed only by note changes */

    /* vocoder */
    daft_t voc;
    int   voc_live;                   /* running (it is re-initialised when it starts again) */
    float voc_mix;                    /* 0 = the PSOLA path, 1 = the vocoder */
    int   voc_note;                   /* the carrier's lead note, held through consonants and breaths, -1 none yet */
    float voc_in_ms, voc_out_ms, voc_gain;   /* level match: the dry voice's power, the vocoder's, the gain */
    float voc_in_pk, voc_pk_gain;     /* peak guard: the dry voice's peak, and the cut that keeps the vocoder under it */

    /* echo */
    float echo_buf[2][VOC_ECHO_N];
    int   echo_w;
    float echo_lp[2], echo_hp[2], echo_len[2];

    /* reverb */
    verb_t verb;

    /* meters (read by the engine for the pads / UI) */
    float meter_in_rms;               /* smoothed power of the polished input */
    float meter_out_peak;
    float meter_cents;                /* signed cents from the nearest in-key note, voiced only */
    int   meter_voiced;
    float meter_midi;                 /* sung pitch (fractional MIDI), 0 when unvoiced */
} vocal_t;

void vocal_init(vocal_t *v, float sample_rate);
void vocal_set(vocal_t *v, const vocal_params *p);
/* in: n mono samples; out_l/out_r receive the vocal bus (overwritten). */
void vocal_process(vocal_t *v, const float *in, float *out_l, float *out_r, int n);
/* Harmony interval in semitones for a lead note, given the key and the chord (-1 none) (exposed
 * for tests). With a chord, a lead on one of its notes gets the next chord note up (+3rd) or the
 * one after (+5th), so lead and harmony make the chord; a lead off the chord, or no chord, gets
 * the scale's third or fifth. */
int  vocal_harmony_interval(int harmony, int note, int root, int scale, int chord);
/* The vocoder's carrier for a lead note (exposed for tests): up to 3 MIDI notes, -1 unused:
 * the lead, the harmony (as vocal_harmony_interval) and the chord's root at least a fourth
 * under the lead. */
void vocal_vocoder_notes(int lead, int harmony, int root, int scale, int chord, int notes[3]);

#ifdef __cplusplus
}
#endif
#endif
