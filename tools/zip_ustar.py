#!/usr/bin/env python3
"""Turn UltraStar song folders into one small .zip per song for TinyKaraoke.

  python tools/zip_ustar.py SRC [SRC ...] OUT_DIR

SRC is a song folder or a pack of them (searched all the way down). Each chart (a .txt with
#BPM and #MP3/#AUDIO) becomes "OUT_DIR/Artist - Title.zip" holding just the chart and the audio
it names: covers, backgrounds, videos and licence files are left out, so the zip stays small
(TinyKaraoke reads zips up to 64 MB) and imports from the browser remote or Schwung Manager.
A folder with two charts (song.txt and instrumental.txt) gives two zips.
Python 3 standard library only.
"""
import os
import re
import sys
import zipfile

AUDIO = (".mp3", ".ogg", ".wav", ".flac")


def read_text(path):
    raw = open(path, "rb").read()
    if raw[:3] == b"\xef\xbb\xbf":
        raw = raw[3:]
    try:
        return raw.decode("utf-8")
    except UnicodeDecodeError:
        return raw.decode("cp1252", "replace")


def header(path):
    tags = {}
    for line in read_text(path).splitlines():
        if not line.startswith("#"):
            if tags:
                break
            continue
        k, _, v = line[1:].partition(":")
        tags.setdefault(k.strip().upper(), v.strip())
    return tags


def audio_of(folder, tags):
    want = tags.get("AUDIO") or tags.get("MP3") or ""
    want = re.split(r"[\\/]", want)[-1]
    names = os.listdir(folder)
    for n in names:                                   # the named file, any case
        if want and n.lower() == want.lower():
            return n
    stem = os.path.splitext(want)[0].lower()          # named .mp3 but shipped as .ogg, and the like
    for ext in AUDIO:
        for n in names:
            if stem and n.lower() == stem + ext:
                return n
    return None


def safe(name):
    return re.sub(r'[<>:"/\\|?*\x00-\x1f]', "", name).strip(" .")


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    out = argv[-1]
    os.makedirs(out, exist_ok=True)
    made = 0
    for src in argv[1:-1]:
        for folder, _, files in os.walk(src):
            for f in sorted(files):
                if not f.lower().endswith(".txt"):
                    continue
                chart = os.path.join(folder, f)
                tags = header(chart)
                if "BPM" not in tags or not (tags.get("AUDIO") or tags.get("MP3")):
                    continue
                audio = audio_of(folder, tags)
                if not audio:
                    print("skipped (audio not found):", chart)
                    continue
                if tags.get("RELATIVE", "").upper() == "YES":
                    print("skipped (RELATIVE charts aren't supported):", chart)
                    continue
                title, artist = tags.get("TITLE", ""), tags.get("ARTIST", "")
                name = safe(f"{artist} - {title}" if artist and title else os.path.splitext(f)[0])
                path = os.path.join(out, name + ".zip")
                with zipfile.ZipFile(path, "w") as z:
                    z.write(chart, "song.txt", zipfile.ZIP_DEFLATED)
                    z.write(os.path.join(folder, audio), audio, zipfile.ZIP_STORED)   # already compressed
                z = os.path.getsize(path)
                print(f"{path}  ({z / 1e6:.1f} MB)" + ("  over 64 MB: TinyKaraoke will refuse it" if z > 64 << 20 else ""))
                made += 1
    print(made, "zip(s)")
    return 0 if made else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
