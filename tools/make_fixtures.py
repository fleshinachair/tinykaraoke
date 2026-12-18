#!/usr/bin/env python3
"""Write the small synthetic test songs in tests/fixtures/songs/ (committed).

  Tone Test - Sine 440.zip   48 kHz MONO mp3 (2.0 s, 440 Hz) + a tiny .cdg
  Loose Test - Pair.mp3/.CDG 44.1 kHz stereo (1.0 s, 1 kHz L / 500 Hz R), upper-case .CDG
  Orphan.mp3                 no .cdg: the scan must skip it

and tests/fixtures/ustar/ (UltraStar charts, one folder each, 3 s at 44.1 kHz):
  Ogg Song/    song.txt + audio.ogg             Vorbis
  Wav Song/    song.txt + audio.wav             16-bit mono 11.025 kHz
  Flac Song/   song.txt + audio.flac            mono 22.05 kHz
  Zipped Song.zip   a chart and its .ogg inside
  Zipped Named.zip  the chart says .mp3, the zip holds the .ogg
  Named Mp3 Song/   chart says #MP3:audio.mp3 but only audio.ogg is there (found by its stem)
  Broken Song/ song.txt (no #BPM: not a chart)  README.txt (not a chart either)

needs: numpy lameenc (tools/requirements.txt)
"""
import os
import sys
import zipfile

import lameenc
import numpy as np
import soundfile as sf

OUT = os.path.join(os.path.dirname(__file__), "..", "tests", "fixtures", "songs")
UOUT = os.path.join(os.path.dirname(__file__), "..", "tests", "fixtures", "ustar")


def chart(title, audio_tag):
    """a 3 s chart at 120 BPM (a beat = 125 ms, 4 per second... UltraStar beats are quarter-beats: 125 ms)"""
    return "\n".join([
        "#TITLE:" + title, "#ARTIST:Fixture", audio_tag, "#BPM:120", "#GAP:200",
        ": 0 4 0 Tiny", ": 4 4 2 Song", "- 12", ": 12 4 4 Test", ": 16 6 5 chart", "E", ""])


def ustar_fixtures():
    import io
    t = np.arange(3 * 44100) / 44100
    st = (0.3 * 32767 * np.stack([np.sin(2 * np.pi * 220 * t), np.sin(2 * np.pi * 330 * t)], axis=1)).astype(np.int16)
    def put(folder, name, data):
        d = os.path.join(UOUT, folder)
        os.makedirs(d, exist_ok=True)
        open(os.path.join(d, name), "wb").write(data if isinstance(data, bytes) else data.encode())
    def encode(fmt, sub, data, rate):
        b = io.BytesIO()
        sf.write(b, data, rate, format=fmt, subtype=sub)
        return b.getvalue()
    # the WAV is 11.025 kHz mono and the FLAC 22.05 kHz mono: the engine has to resample them
    ogg = encode("OGG", "VORBIS", st, 44100)
    wav = encode("WAV", "PCM_16", st[::4, 0], 11025)
    flac = encode("FLAC", "PCM_16", st[::2, 0], 22050)
    put("Ogg Song", "song.txt", chart("Ogg Song", "#MP3:audio.ogg")); put("Ogg Song", "audio.ogg", ogg)
    put("Wav Song", "song.txt", chart("Wav Song", "#AUDIO:audio.wav")); put("Wav Song", "audio.wav", wav)
    put("Flac Song", "song.txt", chart("Flac Song", "#MP3:audio.flac")); put("Flac Song", "audio.flac", flac)
    put("Named Mp3 Song", "song.txt", chart("Named Mp3", "#MP3:audio.mp3")); put("Named Mp3 Song", "audio.ogg", ogg)
    put("Broken Song", "song.txt", "#TITLE:Not a chart\n#ARTIST:Nobody\n"); put("Broken Song", "README.txt", "just a note\n")
    with zipfile.ZipFile(os.path.join(UOUT, "Zipped Song.zip"), "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("Zipped/song.txt", chart("Zipped Song", "#MP3:audio.ogg"))
        z.writestr("Zipped/audio.ogg", ogg)
    with zipfile.ZipFile(os.path.join(UOUT, "Zipped Named.zip"), "w", zipfile.ZIP_DEFLATED) as z:   # chart says .mp3, the zip has .ogg
        z.writestr("song.txt", chart("Zipped Named", "#MP3:audio.mp3"))
        z.writestr("audio.ogg", ogg)
    print("wrote", os.path.normpath(UOUT))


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
    ustar_fixtures()


if __name__ == "__main__":
    sys.exit(main())
