/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "limiter.h"
#include "kar_util.h"

#include <string.h>

void lim_init(limiter_t *m, float sr, float ceiling_db)
{
    memset(m, 0, sizeof(*m));
    m->g = 1.0f;
    m->gr_min = 1.0f;
    m->ceiling = kar_db_to_lin(ceiling_db);
    m->rel = kar_onepole_coef(120.0f, sr);
    for (int i = 0; i < LIM_LOOK; i++) m->need[i] = 1.0f;
}

void lim_process(limiter_t *m, float *l, float *r, int n)
{
    const float c = m->ceiling;
    for (int i = 0; i < n; i++) {
        float a = fabsf(l[i]), b = fabsf(r[i]);
        float pk = a > b ? a : b;
        m->buf[0][m->w] = l[i];
        m->buf[1][m->w] = r[i];
        m->need[m->w] = pk > c ? c / pk : 1.0f;
        /* the sample leaving now entered LIM_LOOK - 1 samples ago; every need in
         * the ring covers it or a sample still to come */
        float gmin = 1.0f;
        for (int k = 0; k < LIM_LOOK; k++) if (m->need[k] < gmin) gmin = m->need[k];
        m->g = gmin < m->g ? gmin : m->g + m->rel * (gmin - m->g);
        if (m->g < m->gr_min) m->gr_min = m->g;
        int o = (m->w + 1) & (LIM_LOOK - 1);
        float yl = m->buf[0][o] * m->g, yr = m->buf[1][o] * m->g;
        l[i] = kar_clampf(yl, -c, c);
        r[i] = kar_clampf(yr, -c, c);
        m->w = (m->w + 1) & (LIM_LOOK - 1);
    }
}
