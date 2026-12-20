#!/usr/bin/env python3
"""Write the small synthetic test songs in tests/fixtures/songs/ (committed).

  Tone Test - Sine 440.zip   48 kHz MONO mp3 (2.0 s, 440 Hz) + a tiny .cdg
  Loose Test - Pair.mp3/.CDG 44.1 kHz stereo (1.0 s, 1 kHz L / 500 Hz R), upper-case .CDG
  Orphan.mp3                 no .cdg: the scan must skip it

and tests/fixtures/midi/ (Twinkle Test.kar: a .kar with Text-event lyrics; Twinkle Lyric.mid: Lyric events; Zipped Kar.zip)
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
import io
import os
import sys
import zipfile

import lameenc
import numpy as np
import soundfile as sf

OUT = os.path.join(os.path.dirname(__file__), "..", "tests", "fixtures", "songs")
LOUT = os.path.join(os.path.dirname(__file__), "..", "tests", "fixtures", "lrc")
UOUT = os.path.join(os.path.dirname(__file__), "..", "tests", "fixtures", "ustar")


def chart(title, audio_tag):
    """a 3 s chart at 120 BPM (a beat = 125 ms, 4 per second... UltraStar beats are quarter-beats: 125 ms)"""
    return "\n".join([
        "#TITLE:" + title, "#ARTIST:Fixture", audio_tag, "#BPM:120", "#GAP:200",
        ": 0 4 0 Tiny", ": 4 4 2 Song", "- 12", ": 12 4 4 Test", ": 16 6 5 chart", "E", ""])


def lrc_fixtures():
    """tests/fixtures/lrc/: audio with timed lyrics beside it, from the other fixtures' sound (run after them)"""
    os.makedirs(LOUT, exist_ok=True)
    def read(*p):
        with open(os.path.join(*p), "rb") as f:
            return f.read()
    def put(name, data):
        with open(os.path.join(LOUT, name), "wb") as f:
            f.write(data)
    ogg, flac, wav = read(UOUT, "Ogg Song", "audio.ogg"), read(UOUT, "Flac Song", "audio.flac"), read(UOUT, "Wav Song", "audio.wav")
    cdg = read(OUT, "Loose Test - Pair.CDG")
    lrc = b"[00:00.50]one two\n[00:01.50]three four\n[00:03.00]\n"
    put("Fixture - Ogg Words.ogg", ogg); put("Fixture - Ogg Words.lrc", lrc)
    put("Fixture - Flac Disc.flac", flac); put("Fixture - Flac Disc.cdg", cdg)
    for ext, data in (("wav", wav), ("ogg", ogg), ("cdg", cdg), ("lrc", lrc)):      # one song, and its .cdg goes first
        put("Fixture - Both." + ext, data)
    put("No Times.ogg", ogg); put("No Times.lrc", b"one two\nthree four\n")           # not a song
    with zipfile.ZipFile(os.path.join(LOUT, "Fixture - Zipped Wav.zip"), "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("song.wav", wav)
        z.writestr("song.lrc", lrc)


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


MOUT = os.path.join(os.path.dirname(__file__), "..", "tests", "fixtures", "midi")


def vlq(n):
    out = [n & 0x7F]
    n >>= 7
    while n:
        out.append((n & 0x7F) | 0x80)
        n >>= 7
    return bytes(reversed(out))


def midi_fixtures():
    """Twinkle Test.kar: a .kar of the traditional tune and words (public domain): format 1, 480 ticks a quarter,
    100 BPM, lyrics as Text events on a "Words" track ("/" starts a line, "@T" lines give title and artist),
    a melody (flute), chords (strings) and drums; plus Twinkle Lyric.mid, the same with Lyric events."""
    os.makedirs(MOUT, exist_ok=True)
    tpq = 480
    q = tpq
    C, D, E, F, G, A = 60, 62, 64, 65, 67, 69
    # (note, quarters, syllable)
    phrases = [
        [(C, 1, "Twin"), (C, 1, "kle "), (G, 1, "twin"), (G, 1, "kle "), (A, 1, "lit"), (A, 1, "tle "), (G, 2, "star")],
        [(F, 1, "How "), (F, 1, "I "), (E, 1, "won"), (E, 1, "der "), (D, 1, "what "), (D, 1, "you "), (C, 2, "are")],
        [(G, 1, "Up "), (G, 1, "a"), (F, 1, "bove "), (F, 1, "the "), (E, 1, "world "), (E, 1, "so "), (D, 2, "high")],
        [(G, 1, "Like "), (G, 1, "a "), (F, 1, "di"), (F, 1, "a"), (E, 1, "mond "), (E, 1, "in "), (D, 1, "the "), (D, 1, "sky")],
        [(C, 1, "Twin"), (C, 1, "kle "), (G, 1, "twin"), (G, 1, "kle "), (A, 1, "lit"), (A, 1, "tle "), (G, 2, "star")],
        [(F, 1, "How "), (F, 1, "I "), (E, 1, "won"), (E, 1, "der "), (D, 1, "what "), (D, 1, "you "), (C, 2, "are")],
    ]
    def meta(dt, typ, data):
        return vlq(dt) + bytes([0xFF, typ]) + vlq(len(data)) + data
    def track(body):
        body += meta(0, 0x2F, b"")
        return b"MTrk" + len(body).to_bytes(4, "big") + body

    def events(evs, head=b""):
        """[(tick, order, bytes)] -> track body: deltas from absolute ticks (note offs first at one tick)"""
        body, last = head, 0
        for tick, _, data in sorted(evs, key=lambda e: (e[0], e[1])):
            body += vlq(tick - last) + data
            last = tick
        return body

    def build(kind):
        t0 = meta(0, 0x03, b"Twinkle Test") + meta(0, 0x51, (60000000 // 100).to_bytes(3, "big")) + meta(0, 0x58, bytes([4, 2, 24, 8]))
        wev, mev = [], []
        if kind == "kar":
            for txt in (b"@KMIDI KARAOKE FILE", b"@LENGL", b"@TTwinkle Test", b"@TTraditional"):
                wev.append((0, 0, bytes([0xFF, 0x01]) + vlq(len(txt)) + txt))
        t = 0
        for pi, ph in enumerate(phrases):
            for ni, (note, beats, syl) in enumerate(ph):
                text = syl.encode()
                if ni == 0 and pi:
                    text = b"/" + text
                wev.append((t, 1, bytes([0xFF, 0x01 if kind == "kar" else 0x05]) + vlq(len(text)) + text))
                mev.append((t, 2, bytes([0x90, note, 90])))
                mev.append((t + beats * q - 20, 1, bytes([0x80, note, 0])))
                t += beats * q
        cev = []
        prog = [(48, 52, 55), (53, 57, 60), (48, 52, 55), (55, 59, 62)]
        for b in range(t // (4 * q) + 1):
            for k in prog[b % 4]:
                cev.append((b * 4 * q, 2, bytes([0x91, k, 60])))
                cev.append((b * 4 * q + 4 * q - 10, 1, bytes([0x81, k, 0])))
        dev = []
        for b in range(t // q):
            k = 36 if b % 2 == 0 else 38
            dev.append((b * q, 2, bytes([0x99, k, 90])))
            dev.append((b * q + 60, 1, bytes([0x89, k, 0])))
        words = events(wev, meta(0, 0x03, b"Words"))
        mel = events(mev, meta(0, 0x03, b"Melody") + vlq(0) + bytes([0xC0, 73]))
        ch = events(cev, meta(0, 0x03, b"Chords") + vlq(0) + bytes([0xC1, 48]))
        dr = events(dev, meta(0, 0x03, b"Drums"))
        header = b"MThd" + (6).to_bytes(4, "big") + (1).to_bytes(2, "big") + (5).to_bytes(2, "big") + tpq.to_bytes(2, "big")
        return header + track(t0) + b"MTrk" + len(words + meta(0, 0x2F, b"")).to_bytes(4, "big") + words + meta(0, 0x2F, b"") \
            + track(mel) + track(ch) + track(dr)

    kar = build("kar")
    with zipfile.ZipFile(os.path.join(MOUT, "Zipped Kar.zip"), "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("Twinkle Test.kar", kar)
    open(os.path.join(MOUT, "Twinkle Test.kar"), "wb").write(kar)
    open(os.path.join(MOUT, "Twinkle Lyric.mid"), "wb").write(build("mid"))
    print("wrote", os.path.normpath(MOUT))


def soundfont_fixture():
    """tiny.sf3: a General MIDI soundfont in miniature, each sample an Ogg file as in a real one: a looped sine for
    instrument 0 (and, as the player falls back to it, for all the others), a tick for the drum kit, and a second sine
    for instrument 40 that the test songs never play."""
    sr = 22050
    t = np.arange(sr // 2) / sr
    sines = [0.6 * np.sin(2 * np.pi * f * t) for f in (441.0, 882.0)]
    tick = 0.6 * np.sin(2 * np.pi * 180 * t[:3000]) * np.exp(-t[:3000] * 40)
    smpl, shdr = b"", b""
    name = lambda s: s.encode().ljust(20, b"\0")
    u16 = lambda *v: b"".join(int(x).to_bytes(2, "little") for x in v)
    u32 = lambda *v: b"".join(int(x).to_bytes(4, "little") for x in v)
    for nm, x, key, loop in (("Sine", sines[0], 69, (2000, 7000)), ("Tick", tick, 60, (0, 0)), ("Unused", sines[1], 81, (2000, 7000))):
        b = io.BytesIO()
        sf.write(b, x.astype(np.float32), sr, format="OGG", subtype="VORBIS")
        shdr += name(nm) + u32(len(smpl), len(smpl) + len(b.getvalue()), *loop, sr) + bytes([key, 0]) + u16(0, 0x11)
        smpl += b.getvalue()
    shdr += name("EOS") + bytes(26)
    smpl += bytes(len(smpl) & 1)
    chunk = lambda i, d: i + u32(len(d)) + d
    pdta = b"".join((
        chunk(b"phdr", b"".join(name(n) + u16(p, b, i) + bytes(12) for n, p, b, i in
                                (("Sine", 0, 0, 0), ("Unused", 40, 0, 1), ("Kit", 0, 128, 2), ("EOP", 0, 0, 3)))),
        chunk(b"pbag", u16(0, 0, 1, 0, 2, 0, 3, 0)), chunk(b"pmod", bytes(10)),
        chunk(b"pgen", u16(41, 0, 41, 2, 41, 1, 0, 0)),
        chunk(b"inst", b"".join(name(n) + u16(i) for n, i in (("Sine", 0), ("Tick", 1), ("Unused", 2), ("EOI", 3)))),
        chunk(b"ibag", u16(0, 0, 2, 0, 3, 0, 5, 0)), chunk(b"imod", bytes(10)),
        chunk(b"igen", u16(54, 1, 53, 0, 53, 1, 54, 1, 53, 2, 0, 0)),       # 54 sample mode (1 = loop), 53 sample
        chunk(b"shdr", shdr)))
    body = b"sfbk" + chunk(b"LIST", b"INFO" + chunk(b"ifil", u16(3, 1))) + chunk(b"LIST", b"sdta" + chunk(b"smpl", smpl)) + chunk(b"LIST", b"pdta" + pdta)
    open(os.path.join(MOUT, "tiny.sf3"), "wb").write(chunk(b"RIFF", body))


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
    midi_fixtures()
    soundfont_fixture()
    lrc_fixtures()


if __name__ == "__main__":
    sys.exit(main())
