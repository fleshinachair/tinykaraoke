/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * On-device smoke test (scripts/smoke_on_device.sh): dlopen the installed
 * tinykaraoke.so through the real ABI, outside Schwung. It scans, loads each
 * song, renders it with a synthetic mic, and times the render against the
 * host's ~2370 us budget per 128-frame block. Run it with the Move's audio
 * running: it is a separate process and does not touch the Move's audio.
 * TK_KEY=<st> plays every song shifted, and changes key halfway through each:
 * blocks that waited for the shifted track are counted (none once it plays).
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "plugin_api_v1.h"

static uint8_t g_mem[8192];
static void hlog(const char *m) { printf("host log: %s\n", m); }

static double cpu_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static double now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "/data/UserData/schwung/modules/overtake/tinykaraoke";
    char so[512];
    snprintf(so, sizeof(so), "%s/tinykaraoke.so", dir);
    void *h = dlopen(so, RTLD_NOW | RTLD_LOCAL);
    if (!h) { printf("FAIL dlopen: %s\n", dlerror()); return 1; }
    move_plugin_init_v2_fn init = (move_plugin_init_v2_fn)dlsym(h, MOVE_PLUGIN_INIT_V2_SYMBOL);
    if (!init) { printf("FAIL no %s\n", MOVE_PLUGIN_INIT_V2_SYMBOL); return 1; }

    host_api_v1_t host;
    memset(&host, 0, sizeof(host));
    host.api_version = MOVE_PLUGIN_API_VERSION;
    host.sample_rate = MOVE_SAMPLE_RATE;
    host.frames_per_block = MOVE_FRAMES_PER_BLOCK;
    host.mapped_memory = g_mem;
    host.audio_in_offset = MOVE_AUDIO_IN_OFFSET;
    host.audio_out_offset = MOVE_AUDIO_OUT_OFFSET;
    host.log = hlog;
    plugin_api_v2_t *api = init(&host);
    if (!api || api->api_version != 2) { printf("FAIL api\n"); return 1; }

    double t0 = now_us();
    void *inst = api->create_instance(dir, NULL);
    printf("create_instance: %.0f us\n", now_us() - t0);
    if (!inst) { printf("FAIL create_instance\n"); return 1; }

    char buf[2048];
    int16_t out[2 * MOVE_FRAMES_PER_BLOCK];
    int16_t *mic = (int16_t *)(g_mem + MOVE_AUDIO_IN_OFFSET);
    int count = 0;
    for (int i = 0; i < 400 && count == 0; i++) {
        api->render_block(inst, out, MOVE_FRAMES_PER_BLOCK);
        if (api->get_param(inst, "song_count", buf, sizeof(buf)) > 0) count = atoi(buf);
        usleep(2900);
    }
    api->get_param(inst, "module_id", buf, sizeof(buf));
    printf("module_id: %s, songs: %d\n", buf, count);
    if (count == 0) { api->get_param(inst, "status", buf, sizeof(buf)); printf("FAIL no songs (status %s)\n", buf); return 1; }

    int fails = 0;
    if (getenv("TK_SONGS") && atoi(getenv("TK_SONGS")) > 0 && atoi(getenv("TK_SONGS")) < count) count = atoi(getenv("TK_SONGS"));
    const char *tk_key = getenv("TK_KEY");
    if (tk_key && !*tk_key) tk_key = NULL;
    if (tk_key) { api->set_param(inst, "key", tk_key); printf("key shift %s\n", tk_key); }
    for (int s = 0; s < count; s++) {
        char key[24], name[256];
        snprintf(key, sizeof(key), "song:%d", s);
        api->get_param(inst, key, name, sizeof(name));
        snprintf(key, sizeof(key), "%d", s);
        double tl = now_us();
        api->set_param(inst, "play_song", key);
        /* the costliest voices, in turn: two PSOLA voices, or the vocoder (its synth on three notes) */
        const char *preset = s % 2 ? "Vocoder" : "90s Hard Tune";
        api->set_param(inst, "preset", preset);
        api->set_param(inst, "harmony", "+5th");
        api->set_param(inst, "echo", "60");
        api->set_param(inst, "reverb", "60");
        api->set_param(inst, "vocut", "100");              /* the vocal cut: an FFT pair every 256 frames */
        api->set_param(inst, "speaker", "1");              /* the most expensive settings: speaker mode too */
        double sum = 0, worst = 0, first_sound = -1, cpu_worst = 0, cpu_sum = 0;
        int worst_block = -1, cpu_worst_block = -1;
        long blocks = 0;
        double peak = 0;
        int waits = 0, waits_change = 0, playing = 0;
        for (int b = 0; b < 344 * 8; b++) {                 /* 8 s of audio, in real time */
            for (int i = 0; i < MOVE_FRAMES_PER_BLOCK; i++) {
                float v = 0.25f * sinf(2 * 3.14159265f * 196.0f * (b * 128 + i) / 44100.0f);
                mic[2 * i] = mic[2 * i + 1] = (int16_t)(v * 32767);
            }
            if (tk_key && b == 344 * 4) {                  /* halfway: another key */
                char k2[8];
                snprintf(k2, sizeof(k2), "%d", atoi(tk_key) > 0 ? atoi(tk_key) - 3 : atoi(tk_key) + 3);
                api->set_param(inst, "key", k2);
            }
            double a = now_us(), ca = cpu_us();
            api->render_block(inst, out, MOVE_FRAMES_PER_BLOCK);
            double d = now_us() - a, cd = cpu_us() - ca;
            sum += d;
            cpu_sum += cd;
            if (d > worst) { worst = d; worst_block = b; }
            if (cd > cpu_worst) { cpu_worst = cd; cpu_worst_block = b; }
            blocks++;
            for (int i = 0; i < 2 * MOVE_FRAMES_PER_BLOCK; i++) if (abs(out[i]) > peak) peak = abs(out[i]);
            api->get_param(inst, "status", buf, sizeof(buf));
            if (first_sound < 0) {
                if (strtod(strchr(buf, '|') ? strchr(strchr(buf, '|') + 1, '|') + 1 : buf, NULL) > 0.0) { first_sound = (now_us() - tl) / 1000.0; playing = 1; }
            } else {
                int bf = 0;
                sscanf(buf, "%*u|%*d|%*f|%*f|%d", &bf);
                if (bf && playing && b >= 344) { if (b >= 344 * 4) waits_change++; else waits++; }   /* past the first second: loading is over */
            }
            double sleep_left = 2902 - d;
            if (sleep_left > 0) usleep((useconds_t)sleep_left);
        }
        api->get_param(inst, "status", buf, sizeof(buf));
        printf("%-30s %-13s wall avg %4.0f worst %4.0f us (block %d) | cpu avg %4.0f worst %4.0f us (block %d) | playing after %3.0f ms, peak %5.0f\n",
               name, preset, sum / blocks, worst, worst_block, cpu_sum / blocks, cpu_worst, cpu_worst_block, first_sound, peak);
        printf("  status %s\n", buf);
        if (tk_key) {
            printf("  shifted: waited %d blocks while playing, %d after the key change\n", waits, waits_change);
            if (waits + waits_change > 0) { printf("  FAIL the shifted track ran dry\n"); fails++; }
        }
        {   /* the pads' reading, as ui.js polls it */
            char pads[96] = "";
            if (api->get_param(inst, "pads", pads, sizeof(pads)) <= 0 || !strchr(pads, '|')) { printf("  FAIL pads \"%s\"\n", pads); fails++; }
            else printf("  pads %s\n", pads);
        }
        float pos = 0, dur = 0;
        sscanf(buf, "%*u|%*d|%f|%f", &pos, &dur);
        double late = first_sound > 400 ? first_sound / 1000.0 - 0.4 : 0;   /* the first MIDI song reads the soundfont */
        if (first_sound < 0 || late > 2 || pos < 7.0 - late || dur < 30.0f) { printf("  FAIL pos %.2f dur %.2f\n", pos, dur); fails++; }
        if (cpu_worst > 1500) { printf("  FAIL a block used %.0f us of CPU (the whole device has ~2370)\n", cpu_worst); fails++; }
    }
    t0 = now_us();
    api->destroy_instance(inst);
    printf("destroy_instance: %.0f us\n", now_us() - t0);
    printf(fails ? "SMOKE FAILED\n" : "SMOKE OK\n");
    return fails ? 1 : 0;
}
