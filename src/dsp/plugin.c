/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Schwung ABI adapter: the only file that includes host headers.
 *
 * TinyKaraoke is an OVERTAKE module. The shim dlopen()s this library as the
 * overtake DSP and, finding move_plugin_init_v2, runs it as a generator: our
 * render_block output is mixed into the device output (schwung_shim.c,
 * "Overtake DSP generator"). The microphone / line input is read from the
 * host's shared memory (audio_in_offset), 128 stereo int16 frames per block.
 *
 * get_param("module_id") answers our id: that is how Schwung Manager finds the
 * active tool and opens web_ui.html in its Tool tab.
 */
#include "plugin_api_v1.h"
#include "engine.h"

#include <string.h>

#define KAR_EXTRA_DIR "/data/UserData/UserLibrary/Karaoke"

static const host_api_v1_t *g_host;

static void *k_create(const char *module_dir, const char *json_defaults)
{
    (void)json_defaults;
    return kar_create(module_dir, KAR_EXTRA_DIR, 1);
}

static void k_destroy(void *inst) { kar_destroy(inst); }

static void k_on_midi(void *inst, const uint8_t *msg, int len, int source)
{
    (void)inst; (void)msg; (void)len; (void)source;    /* controls arrive through ui.js */
}

static void k_set_param(void *inst, const char *key, const char *val)
{
    if (inst) kar_set_param(inst, key, val);
}

static int k_get_param(void *inst, const char *key, char *buf, int buf_len)
{
    if (!inst) return -1;
    return kar_get_param(inst, key, buf, buf_len);
}

static int k_get_error(void *inst, char *buf, int buf_len)
{
    (void)inst;
    if (buf && buf_len > 0) buf[0] = '\0';
    return 0;
}

static void k_render(void *inst, int16_t *out, int frames)
{
    if (!inst) { memset(out, 0, (size_t)frames * 2 * sizeof(int16_t)); return; }
    const int16_t *mic = NULL;
    if (g_host && g_host->mapped_memory && frames <= MOVE_FRAMES_PER_BLOCK)
        mic = (const int16_t *)(g_host->mapped_memory + g_host->audio_in_offset);
    kar_render(inst, mic, out, frames);
}

static plugin_api_v2_t g_api = {
    .api_version = MOVE_PLUGIN_API_VERSION_2,
    .create_instance = k_create,
    .destroy_instance = k_destroy,
    .on_midi = k_on_midi,
    .set_param = k_set_param,
    .get_param = k_get_param,
    .get_error = k_get_error,
    .render_block = k_render,
};

__attribute__((visibility("default")))
plugin_api_v2_t *move_plugin_init_v2(const host_api_v1_t *host)
{
    g_host = host;
    return &g_api;
}
