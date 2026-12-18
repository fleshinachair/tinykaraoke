# Roadmap

TinyKaraoke plays MP3+G, UltraStar and MIDI karaoke today. This is where it could go next, nearest first. Order is a plan, not a promise; items marked *feasible* have a known route, items marked *research* need an experiment first.

## Next

- [ ] **Schwung catalog:** [pull request open](https://github.com/charlesvestal/schwung/pull/763); once it is merged, update the README install steps to use the catalog.
- [ ] Screen-reader announcements for the Move's screen (the catalog guidelines ask for them).
- [ ] Fix whatever turns up from more people singing through UltraStar and MIDI songs (a 0.2.x patch).

## 0.3: more kinds of song file (feasible)

All of these keep the device doing what it does now (decode on the worker, lyrics drawn by the module); none needs the internet.

| Format | What it adds | Notes |
|---|---|---|
| **Other audio next to a `.cdg`** (`.ogg`, `.flac`, `.wav`) | MP3+G collections that aren't MP3 | The decoders are in (0.1.1, used for UltraStar); the library scan doesn't pair them with a `.cdg` yet |
| **LRC** (`.lrc` next to any audio) | Timed lyrics for ordinary songs, line by line (or word by word in "enhanced" LRC) | Needs a text lyric screen on the OLED (the font is there) and in the browser |
| **UltraStar** (`.txt` + audio) | Syllable-timed lyrics **and the melody**, so the score can tell a right note from a wrong note, and a guide line can be shown | Plays since 0.1.1 (the lyrics are made from the chart); the notes aren't used for scoring yet. Lots of freely licensed songs |
| **MIDI karaoke** (`.kar` / `.mid`) | The huge MIDI karaoke archives | Plays since 0.2.0 (TinySoundFont plus a soundfont you supply); lyrics and timing come with the file. Sounds only as good as the soundfont. See the ideas below for scoring on its melody |
| **Karafun `.kfn`, video (`.mp4`) karaoke** | | Not planned: proprietary or encrypted (`.kfn`), or needs video |

## 0.4: SingStar-style singing game (needs UltraStar songs, which carry the melody)

Once songs carry a target note per syllable, the module can do what the classic singing games do. All of this is on the Move's screen, the pads and the browser remote; none of it needs the internet.

- **Pitch bars:** the song's notes scroll past with your voice drawn against them, so you can see where to go.
- **Per-note scoring:** your pitch against the target note, with bonus for golden notes, and freestyle and rap sections not judged on pitch. The score card says "right note", not just "in the key".
- **Difficulty:** easy, medium and hard tolerance for how close counts. [Vocaluxe](https://github.com/Vocaluxe/Vocaluxe) (a GPL singing game) uses 2, 1 and 0 semitones, and folds your pitch by octaves to within 6 semitones of the note, so a low voice can sing a high song.
- **Line bonus:** part of the score (Vocaluxe: 1000 of 10000) is a bonus per line: nothing at 40% of the line sung right or less, all of it at 90% or more, and a steep curve between ((f - 0.4) x 2 squared). It rewards whole lines over scattered hits.
- **Live rating bar:** a running rating that moves a little after each line (Vocaluxe: up by `fraction x 0.2 - 0.1`, so it takes about five good lines to reach the top), on the pad row or the OLED.
- **Stars and rank** at the end of a song, as well as the number (and the best score kept per song, as now).
- **Guide vocals** on or off, for songs that come with a separate vocals track.
- **Pass-the-mic duel:** two players share the Move's one mic and swap on each line, or each verse (the remote asks you to name them; the screen and pads show whose turn it is). Each player's score is kept apart, and the end card shows both and who won. It needs no second mic input, so it works on a stock Move, and it could use the same swap points as duets once songs mark them.
- **Party modes:** pass the mic between singers, duets (the `P1`/`P2` parts in UltraStar files), and a medley of song snippets. Two singers at once needs two mic inputs (the built-in mic plus line in): *research*.
- **Jukebox / shuffle:** random songs one after another, no scoring, for background music at a party (builds on the queue).
- **Stats and filters:** most played and never sung (the scores file already has what's needed), favourites, and filters by year, genre and artist from the UltraStar headers.
- Not planned: playing SingStar's own song packages. Their audio and notes are in Sony's protected format, so use UltraStar songs (a community format built around the same idea) instead.

## Ideas for MIDI karaoke (potential, not promised)

A `.kar` file often carries the vocal melody as its own track, which an MP3+G file never does. These would use it:

- **Melody guide and per-note scoring:** find the melody track (nothing in the file says which one it is, so match its notes against the lyric timings), give each syllable a target pitch, and score on that. It would share its code with UltraStar scoring. Files with no clear melody track would keep the key-and-words score, and a wrong or doubled melody would give odd scores, so it needs testing on many real files.
- **Sing it yourself:** a switch to mute the melody track (the synth can already mute a channel), or leave it as a guide.
- **Exact key and tempo changes:** transposing the notes before they are rendered, with none of the smearing of shifting audio.
- **A better bundled soundfont,** or an optional download, once one with a clear licence and a sensible size is picked (the licences and sizes of FluidR3 and GeneralUser GS are noted in the README discussion; neither is bundled now).
- Not in `.kar` files, so UltraStar-only: golden notes, rap sections and duets.

## 0.5: bring your own MP3s (feasible, as a PC-side tool)

Turn an ordinary MP3 into a karaoke song: work out what it is, find its lyrics, take the vocals out. Doing it all **on the Move** isn't realistic (see below), so the plan is an **importer that runs on your computer** (or in the browser remote) and hands the Move a normal MP3+G `.zip`. The Move side doesn't change, and the Move needs no internet.

1. **What song is it?** Read the file's tags first (almost always enough). Fall back to the filename, then to an audio fingerprint (Chromaprint, looked up on AcoustID / MusicBrainz) for untagged files. *Feasible.*
2. **Key:** already done: `keyfind.c` finds each song's key, chords and tempo when it's on the Move (and for the importer, from the original track).
3. **Lyrics:** fetch timed lyrics from a free community source such as [LRCLIB](https://lrclib.net) by artist, title and length, then draw them as CD+G pages with a wipe. Line-level timing is common; word-level is rarer, so wipes would be spread across each line. Many songs will have none, or lyrics that don't match the file, so the importer needs a preview and a "paste your own" box. *Feasible; coverage is whatever the source has.* The CD+G writer already exists (`tools/ustar2mp3g.py`).
4. **Remove the vocals:**
   - *Quick, on the Move:* a mid/side "vocal reduce" that keeps the bass and drums. It's cheap enough for real time but only dims a centre-panned lead voice, and leaves echoes and backing vocals. A useful toggle for songs without a stripped track, not a real fix. *Feasible.*
   - *Proper, on a computer:* a neural separation model (Demucs or MDX-Net, run through ONNX Runtime or the Python package) gives a real backing track. It takes a minute or two per song on a PC and needs a model download of a few hundred MB. *Feasible off the Move; not on it:* the Move's single spare core already runs the vocal chain and key shifter.
5. **Package** as `Artist - Title.zip` (mp3 + cdg) and upload it through the same route the **Import songs** button uses.

Fine print: this only makes sense with music you own. Lyrics are copyrighted and community lyric sources vary in quality, so the importer should fetch them for personal use and never bundle them in the repo.

## Later ideas

- Duet mode: two mics (line in plus the built-in), or a split harmony line.
- Record your take and save it with the backing track.
- A guide-melody line for UltraStar songs, shown on the pads and screen.
- Playlists saved on the Move, and a party-mode queue that mixes singers.

## Released (newest first)

### 0.2.2: released (2026-12-18)

- [x] **Formant knob** (knob 5): a bigger or smaller voice at the same note, and it stacks with Harmony (which is now Off / -1 Oct / +3rd / +5th). On Monster/Chipmunk it sweeps from Monster to Chipmunk. The preset knob is gone: presets are on the bottom row of pads and in the browser remote. The remote has the Formant knob too.

### 0.2.1: released (2026-12-18)

- [x] The remote's import button says "Import songs / soundfont", since it also takes a `.sf2`.

### 0.2.0: released (2026-12-18)

- [x] **MIDI karaoke** (`.kar`, or a `.mid` with lyrics; loose or in a `.zip`) plays through a General MIDI soundfont that you supply (`soundfont.sf2` in the songs folder). The lyrics are drawn from the file's lyric events. Key, chords and tempo come from the notes, not the audio. The browser remote imports `.kar` / `.mid` and a `.sf2`, and draws lyrics at 4x with smoothing. Tested with a public-domain `.kar` on a Move. Not bundled: a soundfont is 30 MB or more.

### 0.1.2: released (2026-12-18)

- [x] UltraStar zips: a zipped chart whose audio is named `.mp3` but shipped as `.ogg` (and the like) now loads. `tools/zip_ustar.py` makes one small zip per song from the free packs' folders.

### 0.1.1: released (2026-12-18)

- [x] **UltraStar songs play** (`.txt` + `.mp3`/`.ogg`/`.wav`/`.flac`, loose or in a `.zip`): the lyrics are drawn from the chart. Tried on real songs from the free packs. Still to do: score by the chart's notes, a guide line, the browser Import for them, `RELATIVE` charts, duets.
- [x] Ogg Vorbis, WAV and FLAC decoders (for UltraStar audio).
- [x] Speaker mode: the voice sits 6 dB over the track (the track gives way, never the voice's feedback margin); the Mix label and the web button show the track's cut.
- [x] Preset pads are full-bright colours; the chosen one is white.

### 0.1.0: released (2026-12-18)

- [x] Tried on a real voice and mic on a Move (a few songs, no problems). More listening with different singers is still welcome: the vocal chain was tuned mostly on synthetic signals.
- [x] Speaker mode tested through a loud speaker, plus a "Feedback?" warning on the Move and in the browser when the mic howls with speaker mode off.
- [x] Version bumped, tagged, `TinyKaraoke.tar.gz` attached to the [release](https://github.com/fleshinachair/tinykaraoke/releases/tag/v0.1.0), on-device help added.
- [x] Audio-thread cost measured on a Move: about 0.5 ms of CPU per 2.9 ms block, worst 1.1 ms.

## Done

Playback and decoding, lyrics on the OLED and in the browser, the vocal chain and presets, vocoder, speaker mode, pads, auto blend, auto key and chords, echo in time, key shift, score, queue, browser remote with meters. See the commit history.
