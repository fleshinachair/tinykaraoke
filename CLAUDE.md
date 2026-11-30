# TinyKaraoke

Schwung **overtake** module for Ableton Move: plays MP3+G karaoke (`.zip` with `.mp3` + `.cdg`, or loose pairs), runs a live vocal chain on the mic (TinyVoice's tracker + PSOLA + reverb, plus our own polish, echo, limiter), and drives the OLED, jog, Play and the 8 encoders from `ui.js`.

Module id `tinykaraoke`, library `tinykaraoke.so`, installs to `/data/UserData/schwung/modules/overtake/tinykaraoke/`, archive `build/TinyKaraoke.tar.gz`, C prefix `kar_`.

## Commands
- `bash scripts/test.sh` - native tests (`tests/test_main.c`, every alloc on the audio thread is counted) + `tests/ui_test.mjs` (ui.js under node with stubbed host). Must stay green.
- `bash scripts/build.sh` - zig cross-compile, `aarch64-linux-gnu.2.35`, `-std=c11 -Wall -Wextra -Werror -pedantic`, never `-ffast-math`.
- `bash scripts/install.sh [--build]` - sideload over SSH; keeps `songs/`.
- `bash scripts/sync_tinyvoice.sh` - refresh `src/tv/` from `../TinyVoice` (never edit `src/tv/` by hand).
- Test songs: `.venv/Scripts/python -I tools/ustar2mp3g.py <ultrastar.txt> testdata/songs` (UltraStar -> MP3+G with syllable wipes; `testdata/` is gitignored). `tools/make_fixtures.py` regenerates the committed synthetic fixtures.

## Architecture (read before changing threads)
- `plugin.c` is the only file with Schwung headers. The overtake shim loads it as a **v2 generator** (`move_plugin_init_v2`); `render_block` output is mixed into the device output; mic = `host->mapped_memory + audio_in_offset`.
- **Every host entry point runs on the SPI audio thread** (see `src/host/plugin_api_v1.h`): no alloc, locks, I/O, logging. `engine.c` splits work: RT (`kar_render`, `kar_set_param`, `kar_get_param`) and the worker thread (`kar_worker_step`: scan, unzip, dr_mp3 decode, resample to 44.1 kHz into a PCM buffer).
- Hand-off is lock-free: commands RT->worker via an SPSC ring; songs/libraries worker->RT via atomic pointers. Every RT entry point starts with `rt_sync` and ends with `rt_end` (bumps `rt_calls`); the worker frees a replaced pointer only when `rt_calls` has passed its stamp. Keep that pairing in any new entry point.
- Songs are fully decoded into RAM (int16 stereo, ~42 MB for 4 min) and published at once; `frames_ready` grows while decoding, so play starts immediately and seeking is free.
- **Mic clash:** slots whose synth reports `synth:consumes_line_input` double the voice. Only `ui.js` can reach slot params (`shadow_get_param` / `slot:muted`), so it scans, mutes on request and restores in `onUnload` (and from `muted-slots.txt` after a crash); the web page asks through the DSP (`clash_mute` -> `muteReq` in `state`).
- `module.json` has `suspend_keeps_js` at the top level, but the host reads it from `capabilities`, so TinyKaraoke does not suspend: Back reaches `ui.js`. Moving it would hand Back to the host.
- **Reserved keys:** the shim swallows `set_param("load"/"unload")` (it swaps the overtake DSP library itself), so the DSP never sees them and gets unloaded. Never use those as param names; songs are picked with `play_song` / `cue`.
- **Speaker mode** (`speaker.c`, `vp.speaker`): gate on the mic before the vocal chain, then on the vocal bus: feedback notches (1024-pt FFT every 512 samples on RT, a tone 20 dB above everything else for ~93 ms), and a +3 Hz single-sideband shift (Niemitalo IIR Hilbert pair: delay the *first* path). `vocal_set` adds the 150 Hz low cut, half make-up, 0.7x reverb, echo feedback cap. `tests/test_main.c` simulates a howling room.
- **Pads** (`ui.js`, ~30 Hz `pads` reading): presets / tuner (`meter_cents` averaged ~150 ms on RT: `cents_avg`) / lyrics / mic meter, bottom to top; the song list turns them into a 32-song launchpad. The count-in comes from `cue_step`: a second `cdg_t` on the worker reads the whole CD+G ahead, recolours < 5 s apart make one sung stretch, `kar_cue_count` (the first stretch only counts if >= 5 s in: discs colour in their title card at ~1.3 s). `pads` also carries the sung line's progress (`cdg_view.prog`; hidden over a title card), shown on row 3 (ui.js lets it step back only for a new line: the page turning at a line's end jitters it). LEDs: at most 12 changes a tick plus one pad re-sent every 4 ticks (the LED buffer holds ~60).
- `ui.js` talks to the DSP only through `host_module_get_param` (`status`, `state`, `song:<i>`, `song_name`, `meters`, `pads`) and `host_module_set_param`. `src/ui/web_ui.html` (Schwung Manager, Tool tab) reads the flat-JSON `state` (the song list is its last field, pre-escaped by the worker at scan time so the audio thread only copies it) and the `rui_poll` digest, and writes `overtake_dsp:<key>`.

## Status
- Milestone 1 (this code): loading, decoding, playback, vocal chain, encoders, OLED HUD + song browser. Songs play on a Move.
- Milestone 2 (done): `cdg.c` decodes on the worker (`lyrics_step` follows `pub_pos`; a seek back replays from the start), finds the line being sung from text pixels changing colour, and draws the full 128x64 screen: text lines found from the ink, the sung line at the top and the next ones while they fit, zoomed so the widest fills the width (never closer than 1.4), 4-of-9 area sampling, a 2-px underline for the sung part. RT only copies it out (`lyrics:<rev>`, seqlock). The worker also copies the song's CD+G to `<module>/now-playing.cdg` (`state.cdg` = its gen); `web_ui.html` fetches it from the manager's module-assets route and decodes it in JS (same instructions as `cdg.c`; pixel-identical on real discs). Check by eye with `tests/cdg_preview.c` + `tools/cdg_sheet.py`. `health.log` in the module folder records decoder waits, slowest render and limiting per 10 s of playback.
- Milestone 3: key shifter on the worker (track is pre-rendered ahead of the playhead) and the rest of `web_ui.html` (basic transport / songs / voice controls exist; still to do: queue, meters). Import is done: it posts to the manager's `/modules/tinykaraoke/assets/upload` with the `csrf_token` cookie as `X-CSRF-Token`.
- The "Vocoder" preset is a stand-in (hard snap + buzzy grains + fifth) until TinyVoice's `daft` vocoder is wired in.
- Everything is tuned on synthetic signals. Judge the vocal chain by ear on a real voice.
- Reference: Schwung source/docs snapshot at `C:/Github/TinyK/schwung` (`docs/MODULES.md` "Overtake Modules", "Remote UI for overtake tools").
