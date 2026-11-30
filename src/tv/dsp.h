/* TinyKaraoke stand-in for TinyVoice's dsp.h: the vendored cher.c needs only
 * the scale enum. scripts/sync_tinyvoice.sh checks it still matches. */
#ifndef TINYVOICE_DSP_H
#define TINYVOICE_DSP_H
typedef enum { VT_SCALE_CHROMATIC = 0, VT_SCALE_MAJOR, VT_SCALE_MINOR, VT_SCALE_PENTATONIC, VT_SCALE_DORIAN } vt_scale;
#endif
