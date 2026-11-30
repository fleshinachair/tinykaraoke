#!/usr/bin/env python3
"""Lay out cdg_preview frames as one PNG: per time, the full CD+G screen next
to the Move's OLED (full screen), both enlarged.

usage: cdg_sheet.py FRAMES_DIR OUT.png
"""
import glob
import os
import sys

from PIL import Image, ImageDraw


def main():
    src, out = sys.argv[1], sys.argv[2]
    cdgs = sorted(glob.glob(os.path.join(src, 'cdg_*.ppm')))
    rows = []
    for c in cdgs:
        t = os.path.basename(c)[4:-4]
        o = os.path.join(src, 'oled_' + t + '.pgm')
        full = Image.open(c).convert('RGB').resize((600, 432), Image.NEAREST)
        win = Image.open(o)
        oled = Image.new('L', (128, 64), 0)
        if win.size[1] < 64:                       # an older window under the title bar
            ImageDraw.Draw(oled).rectangle([0, 0, 127, 9], fill=255)
        oled.paste(win, (0, 64 - win.size[1]))
        oled = oled.resize((512, 256), Image.NEAREST).convert('RGB')
        rows.append((t, full, oled))
    sheet = Image.new('RGB', (600 + 512 + 30, len(rows) * 452 + 10), (40, 40, 40))
    d = ImageDraw.Draw(sheet)
    for i, (t, full, oled) in enumerate(rows):
        y = 10 + i * 452
        sheet.paste(full, (10, y))
        sheet.paste(oled, (620, y))
        d.text((620, y + 266), 't = ' + t.lstrip('0') + ' s', fill=(255, 255, 255))
    sheet.save(out)


if __name__ == '__main__':
    main()
