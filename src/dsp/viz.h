/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * A song's loudness profile, for the ambient background of the TV page: how loud the bass, the middle and the
 * top are, 25 times a second. Worker thread only (never the audio thread). The page looks a reading up by the
 * playhead, so the picture stays with the music through a seek or a pause, and the Move does no work while
 * somebody sings.
 *
 * Three bytes a reading, each band scaled to its own song: 255 = as loud as that band gets (the 98th
 * percentile), 0 = 30 dB or more below that. A song is ~18 KB; sent once, as base64.
 */
#ifndef TINYKARAOKE_VIZ_H
#define TINYKARAOKE_VIZ_H

#include <stdint.h>

#define VIZ_HZ    25
#define VIZ_BANDS 3                       /* bass (< 200 Hz), middle (to 2.5 kHz), top */

typedef struct viz viz_t;

viz_t   *viz_new(int rate);
void     viz_free(viz_t *v);
void     viz_push(viz_t *v, const int16_t *st, int frames);          /* stereo, interleaved */
/* The profile: *n readings of VIZ_BANDS bytes, malloc'd; NULL when empty or out of memory. The viz is spent. */
uint8_t *viz_finish(viz_t *v, int *n);
/* "\"hz\":25,\"d\":\"<base64>\"" for the link: the inside of a JSON object, malloc'd; NULL on no memory */
char    *viz_json(const uint8_t *d, int n);

#endif
