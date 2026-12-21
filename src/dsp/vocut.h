/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Vocal cut: turns down the song's own singer. AUDIO THREAD (fixed state, no
 * allocation), on the music before the auto blend.
 *
 * A lead vocal is nearly always mixed dead centre: the same in both channels.
 * Most instruments are panned or recorded in stereo, so they differ. Each
 * frame (VC_N points, a hop of VC_HOP) looks at every bin's left and right:
 * 2 Re(L R*) / (|L|^2 + |R|^2) is 1 when they are the same (level and phase),
 * less as they part. Bins that are the same get turned down, by up to
 * VC_DEPTH x the amount, between VC_LO_HZ and VC_HI_HZ (below, the bass and
 * the kick stay; above, it eases off). Anything else in the centre goes too
 * (often the snare): this is the cheap way, not a separation.
 *
 * One complex FFT carries both channels (L + iR), and the gain, real and the
 * same for a bin and its mirror, keeps them apart on the way back.
 *
 * A mono song is all centre: cutting would take everything. The side's power
 * against the middle's is followed (quick to say stereo, slow to say mono, and
 * mono at the start of a song), and a mono song isn't touched (vocut_t.mono).
 *
 * Latency: VC_N frames (23 ms) while on. At 0 the music goes straight through;
 * turning it on or off crossfades over VC_XF frames between the two.
 */
#ifndef TINYKARAOKE_VOCUT_H
#define TINYKARAOKE_VOCUT_H

#include <stdint.h>

#define VC_N      1024
#define VC_HOP    256
#define VC_XF     512                 /* frames: dry <-> cut */
#define VC_LO_HZ  150.0f              /* full cut from here (half at 110 Hz) */
#define VC_HI_HZ  8000.0f             /* full cut up to here, a third by 16 kHz */
#define VC_DEPTH  0.94f               /* -24 dB at most */
#define VC_SAME   0.60f               /* the likeness where the cut begins */
#define VC_FULL   0.92f               /* and where it is whole */
#define VC_MONO   0.001f              /* side / middle power under this (-30 dB) = mono */
#define VC_STEREO 0.003f              /* and over this (-25 dB) = stereo again */
#define VC_RAMP_S 0.25f               /* the amount glides this long from 0 to 1 */
#define VC_HEARD  260                 /* hops of sound (~1.5 s) before "mono" is told */

typedef struct {
    float    sr;
    float    amount;                  /* what is asked, 0..1 */
    float    amt;                     /* what is done, gliding (0 while mono) */
    int      mono;                    /* the song sounds mono: nothing to cut */
    float    side;                    /* side / middle power, followed */
    int      heard;                   /* hops of sound looked at this song */
    int      on;                      /* the cut path is heard (or fading in / out) */
    int      xf;                      /* 0..VC_XF: dry .. cut */
    int      fill;                    /* frames into the current hop */
    float    inl[VC_N], inr[VC_N];    /* the last VC_N frames in; the newest hop is filling */
    float    accl[VC_N], accr[VC_N];  /* overlap-add */
    float    outl[VC_HOP], outr[VC_HOP];  /* the finished hop being played */
    float    win[VC_N];
    float    band[VC_N / 2 + 1];
    float    like[VC_N / 2 + 1];      /* each bin's likeness, smoothed over frames */
    float    tw_c[VC_N / 2], tw_s[VC_N / 2];
    uint16_t rev[VC_N];
    float    re[VC_N], im[VC_N];
} vocut_t;

void vc_init(vocut_t *v, float sr);
/* a new song: mono until it shows it isn't */
void vc_new_song(vocut_t *v);
void vc_set(vocut_t *v, float amount);
/* in place, n frames of stereo float */
void vc_process(vocut_t *v, float *l, float *r, int n);
/* mono, and heard long enough to say so (for the UI: "a mono song: nothing to cut") */
int vc_mono_heard(const vocut_t *v);

#endif
