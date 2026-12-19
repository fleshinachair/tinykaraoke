/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * The module without a Move, for trying the phone queue on a computer (scripts/queue_dev.sh): the real engine
 * with its worker and its link, rendered in real time to nowhere, with a silent mic
 * (TK_SING=1: one that sings A3, sliding in and out of tune, three seconds in every four).
 *
 *   queue_host <module folder> <songs folder> [seconds]
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "engine.h"

#ifdef _WIN32
#include <windows.h>
static double now_s(void) { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (double)c.QuadPart / (double)f.QuadPart; }
static void nap(void) { Sleep(2); }
#else
#include <time.h>
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static void nap(void) { struct timespec t = { 0, 2000000L }; nanosleep(&t, NULL); }
#endif

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: queue_host <module folder> <songs folder> [seconds]\n"); return 2; }
    const double end = argc > 3 ? atof(argv[3]) : 0.0;
    kar_t *k = kar_create(argv[1], argv[2], 1);
    if (!k) { fprintf(stderr, "can't start the engine\n"); return 1; }
    printf("the module is open (Ctrl+C closes it)\n");
    fflush(stdout);
    const double t0 = now_s();
    double said = -1.0, ph = 0.0;
    const int sing = getenv("TK_SING") != NULL;
    for (long long n = 0;; n++) {
        static int16_t out[256];
        const double t = now_s() - t0;
        if (end > 0.0 && t > end) break;
        while ((double)n * 128.0 / KAR_SR > now_s() - t0) nap();
        int16_t mic[256];
        for (int i = 0; i < 128 && sing; i++) {
            const double ts = ((double)n * 128.0 + i) / KAR_SR, cents = 45.0 * sin(6.2832 * ts / 7.0);
            ph += 6.283185307 * 220.0 * pow(2.0, cents / 1200.0) / KAR_SR;
            const double v = fmod(ts, 4.0) < 3.0 ? 0.2 * sin(ph) + 0.1 * sin(2 * ph) + 0.05 * sin(3 * ph) : 0.0;
            mic[2 * i] = mic[2 * i + 1] = (int16_t)(v * 32767.0);
        }
        kar_render(k, sing ? mic : NULL, out, 128);
        if (t - said >= 5.0) {
            char q[256], j[96];
            said = t;
            if (kar_get_param(k, "queue", q, sizeof(q)) > 0 && kar_get_param(k, "join", j, sizeof(j)) > 0) {
                printf("%6.0f s  queue %s  join %s\n", t, q, j);
                fflush(stdout);
            }
        }
    }
    kar_destroy(k);
    return 0;
}
