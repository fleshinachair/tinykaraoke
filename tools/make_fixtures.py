#!/usr/bin/env python3
"""Write the small synthetic test songs in tests/fixtures/songs/ (committed).

  Tone Test - Sine 440.zip   48 kHz MONO mp3 (2.0 s, 440 Hz) + a tiny .cdg
  Loose Test - Pair.mp3/.CDG 44.1 kHz stereo (1.0 s, 1 kHz L / 500 Hz R), upper-case .CDG
  Orphan.mp3                 no .cdg: the scan must skip it

needs: numpy lameenc (tools/requirements.txt)
"""
import os
import sys
import zipfile

import lameenc
import numpy as np

OUT = os.path.join(os.path.dirname(__file__), "..", "tests", "fixtures", "songs")


def mp3(pcm, sr, ch):
    e = lameenc.Encoder()
    e.set_bit_rate(96)
    e.set_in_sample_rate(sr)
    e.set_channels(ch)
    e.set_quality(2)
    return e.encode(pcm.astype("<i2").tobytes()) + e.flush()


def tiny_cdg(seconds):
    pk = lambda instr, data: bytes([9, instr]) + bytes(2) + bytes(data + [0] * (16 - len(data))) + bytes(4)
    pal = []
    for r, g, b in [(0, 0, 8), (15, 15, 15)] + [(0, 0, 0)] * 6:
        pal += [(r << 2) | (g >> 2), ((g & 3) << 4) | b]
    head = pk(30, pal) + pk(1, [0, 0]) + pk(2, [0])
    return head + bytes(24) * (int(seconds * 300) - 3)


def main():
    os.makedirs(OUT, exist_ok=True)
    t = np.arange(int(48000 * 2.0)) / 48000
    mono = (0.5 * 32767 * np.sin(2 * np.pi * 440 * t)).astype(np.int16)
    with zipfile.ZipFile(os.path.join(OUT, "Tone Test - Sine 440.zip"), "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("Tone Test - Sine 440.mp3", mp3(mono, 48000, 1))
        z.writestr("Tone Test - Sine 440.cdg", tiny_cdg(2.0))
    t = np.arange(44100) / 44100
    st = np.stack([0.4 * np.sin(2 * np.pi * 1000 * t), 0.4 * np.sin(2 * np.pi * 500 * t)], axis=1)
    st = (st * 32767).astype(np.int16)
    open(os.path.join(OUT, "Loose Test - Pair.mp3"), "wb").write(mp3(st, 44100, 2))
    open(os.path.join(OUT, "Loose Test - Pair.CDG"), "wb").write(tiny_cdg(1.0))
    open(os.path.join(OUT, "Orphan.mp3"), "wb").write(mp3(st[:4410], 44100, 2))
    print("wrote", os.path.normpath(OUT))


if __name__ == "__main__":
    sys.exit(main())
