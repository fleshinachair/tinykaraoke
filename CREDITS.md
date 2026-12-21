# Credits

TinyKaraoke is (c) 2026 Mathew Taylor, GPL-3.0-only (see LICENSE).

- **TinyVoice** (c) 2026 Mathew Taylor, GPL-3.0-only: the pitch tracker (`cher`), the TD-PSOLA
  pitch/formant shifter (`psola`), the plate reverb (`verb`) and the 16-band vocoder (`daft`),
  vendored unmodified in `src/tv/`.
- **dr_mp3** v0.7.4 by David Reid, public domain or MIT-0, based on minimp3 by lieff (CC0):
  MP3 decoding. https://github.com/mackron/dr_libs
- **dr_wav** and **dr_flac** (mackron/dr_libs, development snapshot of 2026-11-26, commit dfbebc36e7), public domain or MIT-0:
  WAV and FLAC decoding. https://github.com/mackron/dr_libs
- **stb_vorbis** 1.25 by Sean Barrett (nothings/stb, commit 21866938dc), public domain or MIT: Ogg Vorbis
  decoding. One local change: a page with an absurd granule position is treated as "position unknown" instead
  of failing the file (found on a real song), marked "TinyKaraoke patch" in `src/third_party/stb_vorbis.c`.
- **Aileron** (by "dot colon"; the font Pillow bundles as its default), CC0: the lyric font for UltraStar songs. Only glyph bitmaps
  made from it by `tools/make_font.py` are kept, in `src/dsp/ustar_font.h`.
- **TinySoundFont** (`tsf.h`, schellingb/TinySoundFont, commit a3621a19c6) by Bernhard Schelling, MIT
  (`src/third_party/LICENSE.tsf`): the SoundFont synthesizer that plays MIDI karaoke songs. Changed here (marked
  "TinyKaraoke patch"): samples stay 16 bit, and a packed soundfont's are unpacked when first played.
- **FluidR3Mono GM** (c) 2000-2002, 2008 Frank Wen, (c) 2014-16 Michael Cowgill, with instruments by Ethan Winer and Michael
  Schorsch, MIT (`LICENSE-SOUNDFONT.txt` in the package): the soundfont MIDI karaoke songs play through. Not in this
  repository: `scripts/get_soundfont.sh` fetches it from MuseScore 2.1's.
- **miniz** 3.0.2 by Rich Geldreich and contributors, MIT (`src/third_party/LICENSE.miniz`):
  reading .zip files. https://github.com/richgel999/miniz
- **DashCast** (c) Steve Stagg, MIT (https://github.com/madmod/dashcast): the public Cast receiver that opens
  the lyrics page on a TV. Not included: the TV loads it. The Cast protocol was worked out from **pychromecast** and **catt**.
- **doubletake** by Omar Roth (https://github.com/omarroth/doubletake, commit 3c768321b2), LGPL-3.0: the AirPlay sender inside
  `tinykaraoke-airplay`. Not in this repository: `scripts/build_airplay.sh` fetches it, removes its FairPlay code and its
  receiving half, and adds `airplay/lib/`. The licences of everything in that program are in the package's
  `LICENSE-AIRPLAY.txt`, and its whole source is `TinyKaraoke-airplay-source.tar.gz` on the releases page.
- **NoSleep.js** (c) Rich Tibbett, MIT (https://github.com/richtr/NoSleep.js, 0.12.0): the two one-second silent
  clips `sidecar/web/awake.webm` and `awake.mp4` that keep a phone's screen on while the lyrics are up, and the way to play them.
- **Go** standard library and runtime (c) The Go Authors, BSD 3-clause (`sidecar/LICENSE-GO.txt`): built into
  `tinykaraoke-queue`, the phone queue's service. https://go.dev
- **Schwung plugin API** (`src/host/plugin_api_v1.h`) (c) 2025-2026 Charles Vestal, MIT:
  the host interface TinyKaraoke is built against. https://github.com/charlesvestal/schwung

No songs are included. Test songs made by `tools/ustar2mp3g.py` stay out of the repository
(`testdata/`): they come from the Performous "libre" UltraStar pack, "On the run" by
Joshua Morin (CC BY-SA 2.5) and the GNU "Free Software Song" recording.
