/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "duel.h"

#include <string.h>

#define TURN_S     20.0f              /* a turn's length to aim for, seconds */
#define EASY_GAP   4.0f               /* time enough to hand a mic over */
#define MIN_GAP    0.8f               /* less: only if the song never gives more */
#define AFTER_MS   1000u              /* the turn passes this long after the last line, or halfway to the next */

int duel_names(const char *who, char *a, char *b)
{
    const char *v = strstr(who, DUEL_SEP);
    if (!v || v == who || !v[sizeof(DUEL_SEP) - 1]) return 0;
    const size_t n = (size_t)(v - who);
    if (a) { const size_t m = n < DUEL_NAME - 1 ? n : DUEL_NAME - 1; memcpy(a, who, m); a[m] = '\0'; }
    if (b) {
        const char *r = v + sizeof(DUEL_SEP) - 1;
        const size_t l = strlen(r), m = l < DUEL_NAME - 1 ? l : DUEL_NAME - 1;
        memcpy(b, r, m);
        b[m] = '\0';
    }
    return 1;
}

static float gap_s(const uint32_t *a, const uint32_t *b, int i)      /* between line i and the next */
{
    return a[i + 1] > b[i] ? (float)(a[i + 1] - b[i]) / 1000.0f : 0.0f;
}

/* what a swap after line i costs: nothing in a real pause */
static float swap_cost(const uint32_t *a, const uint32_t *b, int i)
{
    const float g = gap_s(a, b, i);
    return (g >= EASY_GAP ? 0.0f : 0.8f * (1.0f - g / EASY_GAP)) + (g < MIN_GAP ? 1.0f : 0.0f);
}

/* the cheapest way to cut the lines into turns of about `aim` seconds: the turns' count, from[] = each one's first line */
static int split(const uint32_t *a, const uint32_t *b, int n, float aim, int16_t *from)
{
    float cost[DUEL_LINES + 1];
    int16_t back[DUEL_LINES + 1];
    cost[0] = 0.0f;
    for (int j = 1; j <= n; j++) {                       /* lines before j are dealt with */
        cost[j] = 1e30f;
        float sung = 0.0f, pauses = 0.0f;
        for (int i = j - 1; i >= 0; i--) {               /* the last turn: lines i .. j - 1 */
            sung += (float)(b[i] - a[i]) / 1000.0f;
            if (i < j - 1) {
                const float g = gap_s(a, b, i);
                if (g < EASY_GAP) sung += g;
                else pauses += 0.5f;                     /* a break in the song, and nobody swapped */
            }
            const float d = (sung - aim) / aim;
            const float c = cost[i] + (d < 0.0f ? 1.5f * d * d : 0.7f * d * d) + pauses + (i ? swap_cost(a, b, i - 1) : 0.0f);
            if (c < cost[j]) { cost[j] = c; back[j] = (int16_t)i; }
            if (sung > 6.0f * aim) break;
        }
    }
    int m = 0;
    for (int j = n; j > 0; j = back[j]) m++;
    for (int j = n, k = m; j > 0; j = back[j]) from[--k] = back[j];
    return m;
}

int duel_turns(const uint32_t *a, const uint32_t *b, int n, uint32_t *t)
{
    int16_t from[DUEL_LINES];
    if (n > DUEL_LINES) n = DUEL_LINES;
    if (n < 2) return 0;
    int m;
    for (float aim = TURN_S; (m = split(a, b, n, aim, from)) - 1 > DUEL_TURNS; aim *= 1.5f) {}
    if (m < 2) {                                         /* too short for two: each has about half */
        int at = 1;
        float best = 1e30f;
        for (int i = 1; i < n; i++) {
            const float mid = (float)(b[n - 1] + a[0]) * 0.5f, off = ((float)a[i] - mid) / ((float)(b[n - 1] - a[0]) + 1.0f);
            const float c = 4.0f * off * off * 4.0f + swap_cost(a, b, i - 1);
            if (c < best) { best = c; at = i; }
        }
        from[0] = 0;
        from[1] = (int16_t)at;
        m = 2;
    }
    for (int k = 1; k < m; k++) {
        const uint32_t end = b[from[k] - 1], next = a[from[k]] > end ? a[from[k]] : end;
        const uint32_t half = (next - end) / 2;
        t[k - 1] = end + (half < AFTER_MS ? half : AFTER_MS);
    }
    return m - 1;
}

int duel_side(const uint32_t *t, int n, uint32_t ms, uint32_t *next)
{
    int i = 0;
    while (i < n && t[i] <= ms) i++;
    if (next) *next = i < n ? t[i] : 0u;
    return i & 1;
}
