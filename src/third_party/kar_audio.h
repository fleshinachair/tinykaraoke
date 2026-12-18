/* The audio decoders with TinyKaraoke's configuration: songs are decoded from memory, so no stdio. */
#ifndef TINYKARAOKE_AUDIO_H
#define TINYKARAOKE_AUDIO_H
#define DR_WAV_NO_STDIO
#define DR_FLAC_NO_STDIO
#include "dr_wav.h"
#include "dr_flac.h"
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
#undef STB_VORBIS_HEADER_ONLY
#endif
