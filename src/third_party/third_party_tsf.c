/* TinySoundFont's implementation, in its own unit: stb_vorbis's one-letter macros stay out of it.
 * Compressed (.sf3) soundfonts use stb_vorbis, whose code is in third_party.c. */
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
#undef STB_VORBIS_HEADER_ONLY
#define TSF_IMPLEMENTATION
#include "tsf.h"
