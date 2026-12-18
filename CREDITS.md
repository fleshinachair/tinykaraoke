# Credits

TinyKaraoke is (c) 2026 Mathew Taylor, GPL-3.0-only (see LICENSE).

- **TinyVoice** (c) 2026 Mathew Taylor, GPL-3.0-only: the pitch tracker (`cher`), the TD-PSOLA
  pitch/formant shifter (`psola`), the plate reverb (`verb`) and the 16-band vocoder (`daft`),
  vendored unmodified in `src/tv/`.
- **dr_mp3** v0.7.4 by David Reid, public domain or MIT-0, based on minimp3 by lieff (CC0):
  MP3 decoding. https://github.com/mackron/dr_libs
- **miniz** 3.0.2 by Rich Geldreich and contributors, MIT (`src/third_party/LICENSE.miniz`):
  reading .zip files. https://github.com/richgel999/miniz
- **Schwung plugin API** (`src/host/plugin_api_v1.h`) (c) 2025-2026 Charles Vestal, MIT:
  the host interface TinyKaraoke is built against. https://github.com/charlesvestal/schwung

No songs are included. Test songs made by `tools/ustar2mp3g.py` stay out of the repository
(`testdata/`): they come from the Performous "libre" UltraStar pack, "On the run" by
Joshua Morin (CC BY-SA 2.5) and the GNU "Free Software Song" recording.
