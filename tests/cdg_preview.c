/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * Lyric preview (scripts/cdg_preview.sh): decode a song's CD+G the way the
 * worker does (advance, redraw the OLED window every 6 packets) and, at each
 * requested time, write the full screen (PPM, palette colours) and the OLED
 * window (PGM, 128 x 64) to OUT_DIR. Lets a person check the decoder and the
 * window by eye; tools/cdg_sheet.py lays them out side by side.
 *
 *   cdg_preview SONG.zip|SONG.mp3 OUT_DIR t1 [t2 ...]     (seconds)
 */
#include "cdg.h"
#include "library.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void write_frames(const cdg_t *c, const uint8_t *bits, const char *dir, double t)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/cdg_%07.2f.ppm", dir, t);
    FILE *f = fopen(path, "wb");
    if (f) {
        fprintf(f, "P6\n%d %d\n255\n", CDG_W, CDG_H);
        for (int y = 0; y < CDG_H; y++)
            for (int x = 0; x < CDG_W; x++) {
                const uint16_t p = c->pal[c->px[y][x]];
                const unsigned char rgb[3] = { (unsigned char)(((p >> 8) & 15) * 17), (unsigned char)(((p >> 4) & 15) * 17),
                                               (unsigned char)((p & 15) * 17) };
                fwrite(rgb, 1, 3, f);
            }
        fclose(f);
    }
    snprintf(path, sizeof(path), "%s/oled_%07.2f.pgm", dir, t);
    f = fopen(path, "wb");
    if (f) {
        fprintf(f, "P5\n%d %d\n255\n", CDG_OLED_W, CDG_OLED_H);
        for (int y = 0; y < CDG_OLED_H; y++)
            for (int x = 0; x < CDG_OLED_W; x++)
                fputc(bits[y * CDG_OLED_ROW + (x >> 3)] & (0x80 >> (x & 7)) ? 255 : 0, f);
        fclose(f);
    }
}

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: cdg_preview SONG OUT_DIR t1 [t2 ...]\n"); return 2; }
    kar_entry e;
    memset(&e, 0, sizeof(e));
    snprintf(e.path, sizeof(e.path), "%s", argv[1]);
    if (kar_has_ext(argv[1], ".zip")) e.kind = KAR_KIND_ZIP;
    else if (kar_has_ext(argv[1], ".kar") || kar_has_ext(argv[1], ".mid") || kar_has_ext(argv[1], ".midi")) e.kind = KAR_KIND_MIDI;
    else {
        e.kind = KAR_KIND_LOOSE;
        snprintf(e.cdg_path, sizeof(e.cdg_path), "%.*s.cdg", (int)strlen(argv[1]) - 4, argv[1]);
    }
    uint8_t *mp3 = NULL, *cdgd = NULL;
    size_t mp3_len = 0, cdg_len = 0;
    char err[128];
    if (kar_song_files(&e, &mp3, &mp3_len, &cdgd, &cdg_len, err, sizeof(err)) != 0) { fprintf(stderr, "%s\n", err); return 1; }
    free(mp3);

    static cdg_t c;
    cdg_view v;
    uint8_t bits[CDG_OLED_ROW * CDG_OLED_H];
    cdg_reset(&c);
    cdg_view_reset(&v);
    int shots = 0;
    for (int a = 3; a < argc; a++) {
        const double t = atof(argv[a]);
        const uint32_t target = (uint32_t)(t * CDG_RATE);
        if (target < c.pkt) { cdg_reset(&c); cdg_view_reset(&v); }
        while (c.pkt < target) {
            uint32_t step = target - c.pkt < 6 ? target - c.pkt : 6;
            cdg_run(&c, cdgd, (uint32_t)cdg_len, c.pkt + step, step);
            cdg_render_oled(&c, &v, bits);
            if (c.pkt >= cdg_len / CDG_PACKET) break;
        }
        int any = cdg_render_oled(&c, &v, bits);
        write_frames(&c, bits, argv[2], t);
        printf("t=%7.2f pkt=%u wipe x=%d rows=%d-%d hl=%d line %d of the page, %d shown, zoom %d, ink=%d\n", t, c.pkt, c.wipe_x,
               c.wipe_row_lo, c.wipe_row_hi, c.hl, v.cur, v.lines, v.zoom, any);
        shots++;
    }
    free(cdgd);
    return shots ? 0 : 1;
}
