/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Key shifter: the track moved by whole semitones, same tempo. Worker thread
 * only (it allocates in ksh_new and nowhere else; the engine renders ahead of
 * the playhead into a ring the audio thread reads).
 *
 * A phase vocoder stretches the song by a = 2^(st/12) (4096-point frames,
 * 1024 synthesis hop, identity phase locking on the mid channel; both
 * channels turned alike so the stereo image stays), then a windowed-sinc
 * interpolator reads the stretched signal a times faster: same length,
 * pitch times a. Bins above the new Nyquist are dropped before the read, so
 * shifting up doesn't alias.
 *
 * Output frame j lines up with song frame j. Starting anywhere (ksh_start)
 * reaches back far enough that the first frame out is already complete: no
 * fade in.
 */
#ifndef TINYKARAOKE_SHIFT_H
#define TINYKARAOKE_SHIFT_H

#include <stdint.h>

#define KSH_ST_MAX 6

typedef struct ksh ksh_t;

ksh_t   *ksh_new(void);
void     ksh_free(ksh_t *s);
/* begin again at song frame `at`, shifted by st semitones (-KSH_ST_MAX..KSH_ST_MAX) */
void     ksh_start(ksh_t *s, int st, uint32_t at);
/* after ksh_start: shift src - g x sub instead (sub laid out as src and decoded as far; g 0 = none) */
void     ksh_set_sub(ksh_t *s, const int16_t *sub, float g);
int      ksh_shift(const ksh_t *s);
/* the next song frame ksh_render writes */
uint32_t ksh_pos(const ksh_t *s);
/* src: the song (int16 stereo), avail frames of it decoded, total its length
 * (UINT32_MAX while still unknown). Writes up to max frames, never past
 * total; returns the count, fewer when it needs more of the song first. */
int      ksh_render(ksh_t *s, const int16_t *src, uint32_t avail, uint32_t total, int16_t *out, int max);

#endif
