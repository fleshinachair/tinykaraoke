/* The single-file libraries' implementations, compiled once and without our
 * warning flags (they are not ours to fix). Built with -w by the scripts.
 * stb_vorbis goes last: it #defines one-letter macros (C, L, R) that break system headers. */
#include "miniz.c"
#define DR_MP3_IMPLEMENTATION
#include "kar_mp3.h"
#define DR_WAV_IMPLEMENTATION
#define DR_FLAC_IMPLEMENTATION
#define DR_WAV_NO_STDIO
#define DR_FLAC_NO_STDIO
#include "dr_wav.h"
#include "dr_flac.h"
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include "stb_vorbis.c"
