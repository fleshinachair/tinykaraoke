#!/usr/bin/env python3
"""Convert an UltraStar song (txt + ogg/mp3) into an MP3+G pair and a .zip.

Test-data tool only: it builds realistic karaoke files from freely licensed
UltraStar songs so TinyKaraoke can be tested without commercial discs.
It is written straight from the CD+G spec and shares no code with the C
decoder (src/dsp/cdg.c), so the two check each other.

What it emits, per page of up to four lyric lines:
  - Memory Preset (clear) + Border Preset before each page
  - each tile drawn like real discs do: a Tile Block Normal (background /
    outline colour) then a Tile Block XOR that turns the letter pixels white
  - a syllable-timed left-to-right wipe: Tile Block XOR, white -> yellow,
    in 2-pixel steps across each syllable's duration
plus a Load Color Table Low at the start and a title card.

usage: ustar2mp3g.py SONG.txt OUT_DIR [--kbps 192] [--font arialbd.ttf]
needs: pillow numpy soundfile lameenc (see tools/requirements.txt)
"""
import argparse
import math
import os
import re
import sys
import zipfile

import numpy as np
from PIL import Image, ImageDraw, ImageFont

PPS = 300                      # CD+G packets per second
W, H = 300, 216                # full screen
TW, TH = 6, 12                 # tile size
COLS, ROWS = 50, 18
VIS_X0, VIS_X1 = 6, 294        # visible area: tile columns 1..48
CMD_CDG = 0x09
I_MEM, I_BORDER, I_TILE, I_TILE_XOR = 1, 2, 6, 38
I_SCROLL_PRESET, I_SCROLL_COPY, I_TRANSP, I_COLOR_LO, I_COLOR_HI = 20, 24, 28, 30, 31

# palette indices
BG, WHITE, YELLOW, OUTLINE = 0, 1, 2, 3          # WHITE ^ 3 == YELLOW; OUTLINE ^ 2 == WHITE
PALETTE = [(1, 2, 7), (15, 15, 15), (15, 13, 0), (0, 0, 0)] + [(0, 0, 0)] * 4
LINE_ROWS = (2, 6, 10, 14)     # top tile row of each of the 4 line slots (2 tile rows = 24 px each)


def packet(instr, data):
    d = bytes(data) + bytes(16 - len(data))
    return bytes([CMD_CDG, instr & 0x3F, 0, 0]) + bytes(b & 0x3F for b in d) + bytes(4)


def color_table_lo(pal):
    data = []
    for r, g, b in pal[:8]:
        data += [(r << 2) | (g >> 2), ((g & 3) << 4) | b]
    return packet(I_COLOR_LO, data)


def tile(instr, c0, c1, row, col, bits12):
    """bits12: 12 ints, 6 bits each, bit 5 = leftmost pixel."""
    return packet(instr, [c0, c1, row, col] + list(bits12))


# ---------------------------------------------------------------- UltraStar
def parse_ultrastar(path):
    hdr, lines, cur = {}, [], []
    with open(path, encoding="utf-8", errors="replace") as f:
        for raw in f:
            s = raw.rstrip("\r\n")
            if not s:
                continue
            if s.startswith("#"):
                k, _, v = s[1:].partition(":")
                hdr[k.strip().upper()] = v.strip()
            elif s[0] in ":*FRG":
                m = re.match(r"^[:*FRG]\s+(-?\d+)\s+(\d+)\s+(-?\d+)\s(.*)$", s)
                if m:
                    cur.append((int(m.group(1)), int(m.group(2)), int(m.group(3)), m.group(4)))
            elif s[0] == "-":
                if cur:
                    lines.append(cur)
                cur = []
            elif s[0] == "E":
                break
    if cur:
        lines.append(cur)
    if hdr.get("RELATIVE", "").lower() == "yes":
        sys.exit("RELATIVE UltraStar files are not supported")
    bpm = float(hdr["BPM"].replace(",", "."))
    gap = float(hdr.get("GAP", "0").replace(",", ".")) / 1000.0
    beat = 60.0 / (bpm * 4.0)            # UltraStar beats are quarter-beats
    out = []
    for ln in lines:
        out.append([(gap + st * beat, max(ln_ * beat, 0.05), pitch, txt) for st, ln_, pitch, txt in ln])
    return hdr, out


# ---------------------------------------------------------------- raster
class Raster:
    def __init__(self, font_path):
        self.font_path = font_path

    def font(self, size):
        return ImageFont.truetype(self.font_path, size)

    def line(self, text, max_w=VIS_X1 - VIS_X0 - 4):
        """Render text into a 24-px tall strip. Returns (ink, outline, x_offsets, font)."""
        for size in range(20, 9, -1):
            f = self.font(size)
            if f.getlength(text) <= max_w:
                break
        w = int(math.ceil(f.getlength(text))) + 4
        img = Image.new("L", (w, 24), 0)
        d = ImageDraw.Draw(img)
        asc, desc = f.getmetrics()
        y = (24 - (asc + desc)) // 2
        d.text((2, y), text, font=f, fill=255)
        ink = np.array(img) >= 128
        pad = np.pad(ink, 1)
        outline = np.zeros_like(ink)
        for dy in (-1, 0, 1):
            for dx in (-1, 0, 1):
                outline |= pad[1 + dy:1 + dy + ink.shape[0], 1 + dx:1 + dx + ink.shape[1]]
        return ink, outline, f


def place(strip, x0, row0):
    """Place a (24, w) bool strip at pixel x0 / tile row row0 on a full-screen bool canvas."""
    canvas = np.zeros((H, W), dtype=bool)
    h, w = strip.shape
    canvas[row0 * TH:row0 * TH + h, x0:x0 + w] = strip
    return canvas


def tile_bits(mask, row, col):
    blk = mask[row * TH:(row + 1) * TH, col * TW:(col + 1) * TW]
    return [int("".join("1" if p else "0" for p in r), 2) for r in blk]


def draw_text_packets(ink, outline):
    """Tiles for one text block: Normal (outline colour on bg) then XOR (letters white)."""
    out = []
    for row in range(ROWS):
        for col in range(COLS):
            ob = tile_bits(outline, row, col)
            if not any(ob):
                continue
            out.append(tile(I_TILE, BG, OUTLINE, row, col, ob))
            ib = tile_bits(ink, row, col)
            if any(ib):
                out.append(tile(I_TILE_XOR, 0, OUTLINE ^ WHITE, row, col, ib))
    return out


# ---------------------------------------------------------------- song
CRIT, FLEX = 0, 1              # CRIT: must land on its time (wipes, clears); FLEX: any free slot after it (drawing)


def build_events(hdr, lines, raster, duration):
    """Returns a list of (time_s, cls, seq, packet, tag). Lines rotate through 4 slots:
    a line is drawn once the line it replaces has been sung, the way real discs do it."""
    ev = []
    seq = [0]

    def add(t, cls, p, tag=None):
        ev.append((t, cls, seq[0], p, tag))
        seq[0] += 1

    add(0.0, CRIT, color_table_lo(PALETTE))
    add(0.0, CRIT, packet(I_MEM, [BG, 0]))
    add(0.0, CRIT, packet(I_BORDER, [BG]))

    # title card
    title, artist = hdr.get("TITLE", "?"), hdr.get("ARTIST", "?")
    t_ink, t_out, _ = raster.line(title)
    a_ink, a_out, _ = raster.line(artist)
    tx = VIS_X0 + max(0, (VIS_X1 - VIS_X0 - t_ink.shape[1]) // 2)
    ax = VIS_X0 + max(0, (VIS_X1 - VIS_X0 - a_ink.shape[1]) // 2)
    for p in draw_text_packets(place(t_ink, tx, 6) | place(a_ink, ax, 10),
                               place(t_out, tx, 6) | place(a_out, ax, 10)):
        add(0.02, FLEX, p)
    for p in wipe_packets(place(t_ink, tx, 6), 0, W):      # title turns yellow: two colours on the card
        add(1.2, CRIT, p)

    first = lines[0][0][0] if lines else 3.0
    t0 = max(2.0, first - 4.0)
    add(t0, CRIT, packet(I_MEM, [BG, 0]))                  # title card off

    slot_old = [None] * 4                                  # outline mask still on screen per slot
    slot_free = [t0 + 0.01] * 4
    for i, ln in enumerate(lines):
        s = i % 4
        text = "".join(x[3] for x in ln).strip()
        ink_s, out_s, f = raster.line(text)
        x0 = VIS_X0 + max(0, (VIS_X1 - VIS_X0 - ink_s.shape[1]) // 2)
        ink = place(ink_s, x0, LINE_ROWS[s])
        out = place(out_s, x0, LINE_ROWS[s])
        when = slot_free[s]
        if slot_old[s] is not None:                       # erase the line sung in this slot
            for row in range(ROWS):
                for col in range(COLS):
                    if any(tile_bits(slot_old[s], row, col)):
                        add(when, FLEX, tile(I_TILE, BG, BG, row, col, [0] * 12), ("draw", i))
        for p in draw_text_packets(ink, out):
            add(when + 0.001, FLEX, p, ("draw", i))
        slot_old[s] = out
        # wipes, syllable by syllable, 2 px steps
        full = "".join(x[3] for x in ln)
        lead = len(full) - len(full.lstrip())
        prefix = ""
        for (t, dur, _pitch, txt) in ln:
            a = x0 + 2 + int(round(f.getlength(prefix[lead:])))
            prefix += txt
            b = x0 + 2 + int(round(f.getlength(prefix[lead:])))
            if b <= a:
                continue
            steps = max(1, (b - a + 1) // 2)
            for k in range(steps):
                xa = a + (b - a) * k // steps
                xb = a + (b - a) * (k + 1) // steps
                for p in wipe_packets(ink, xa, xb):
                    add(t + dur * (k + 1) / steps, CRIT, p, ("wipe", i))
        slot_free[s] = ln[-1][0] + ln[-1][1] + 0.3
    return ev


def wipe_packets(ink, xa, xb):
    """XOR white->yellow for letter pixels in x range [xa, xb)."""
    m = np.zeros_like(ink)
    m[:, xa:xb] = ink[:, xa:xb]
    out = []
    for col in range(max(0, xa // TW), min(COLS, (xb + TW - 1) // TW)):
        for row in range(ROWS):
            b = tile_bits(m, row, col)
            if any(b):
                out.append(tile(I_TILE_XOR, 0, WHITE ^ YELLOW, row, col, b))
    return out


def schedule(events, duration):
    """Pack into 300 packets/s. CRIT events first, as close to their time as possible;
    then FLEX events in order into the earliest free slot at or after their time.
    Checks that every line is fully drawn before its first wipe."""
    n = int(math.ceil(duration * PPS)) + 4 * PPS
    slots = [None] * n

    def free_from(i):
        while i < len(slots) and slots[i] is not None:
            i += 1
        if i >= len(slots):
            slots.extend([None] * (i - len(slots) + PPS))
        return i

    late_crit = 0.0
    where = {}
    for cls in (CRIT, FLEX):
        nxt = 0
        for t, c, sq, p, tag in sorted((e for e in events if e[1] == cls), key=lambda e: (e[0], e[2])):
            want = max(int(math.floor(t * PPS)), 0)
            i = free_from(max(want, nxt) if cls == FLEX else want)
            slots[i] = p
            if cls == FLEX:
                nxt = i + 1               # keep drawing order (erase before draw, normal before XOR)
            else:
                late_crit = max(late_crit, (i - want) / PPS)
            if tag:
                kind, line = tag
                lo, hi = where.get((kind, line), (i, i))
                where[(kind, line)] = (min(lo, i), max(hi, i))
    worst = None
    for (kind, line), (lo, hi) in where.items():
        if kind == "draw" and ("wipe", line) in where:
            margin = (where[("wipe", line)][0] - hi) / PPS
            worst = margin if worst is None else min(worst, margin)
    if worst is not None and worst < 0:
        sys.exit(f"a line is still being drawn {-worst:.2f} s after its first wipe")
    empty = bytes(24)
    return b"".join(s if s is not None else empty for s in slots), late_crit, worst


def encode_mp3(audio_path, kbps):
    import soundfile as sf
    import lameenc
    data, sr = sf.read(audio_path, dtype="int16", always_2d=True)
    if data.shape[1] == 1:
        data = np.repeat(data, 2, axis=1)
    data = data[:, :2]
    enc = lameenc.Encoder()
    enc.set_bit_rate(kbps)
    enc.set_in_sample_rate(sr)
    enc.set_channels(2)
    enc.set_quality(2)
    mp3 = enc.encode(np.ascontiguousarray(data).tobytes()) + enc.flush()
    return mp3, data.shape[0] / sr, sr


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("txt")
    ap.add_argument("out_dir")
    ap.add_argument("--kbps", type=int, default=192)
    ap.add_argument("--font", default=os.path.join(os.environ.get("WINDIR", "C:/Windows"), "Fonts", "arialbd.ttf"))
    a = ap.parse_args()

    hdr, lines = parse_ultrastar(a.txt)
    audio = os.path.join(os.path.dirname(a.txt), hdr["MP3"])
    mp3, duration, sr = encode_mp3(audio, a.kbps)
    events = build_events(hdr, lines, Raster(a.font), duration)
    cdg, late, margin = schedule(events, duration)

    base = f'{hdr.get("ARTIST", "Unknown")} - {hdr.get("TITLE", "Untitled")}'
    loose = os.path.join(a.out_dir, "loose")
    os.makedirs(loose, exist_ok=True)
    with open(os.path.join(loose, base + ".mp3"), "wb") as f:
        f.write(mp3)
    with open(os.path.join(loose, base + ".cdg"), "wb") as f:
        f.write(cdg)
    with zipfile.ZipFile(os.path.join(a.out_dir, base + ".zip"), "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr(base + ".mp3", mp3)
        z.writestr(base + ".cdg", cdg)
    print(f"{base}: {duration:.1f} s @ {sr} Hz, {len(lines)} lines, {len(events)} packets, "
          f"cdg {len(cdg) // 24} slots, wipe lateness max {late * 1000:.0f} ms, "
          f"draw-to-wipe margin min {margin:.2f} s")


if __name__ == "__main__":
    main()
