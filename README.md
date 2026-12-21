# TinyKaraoke

**A karaoke machine in your Ableton Move.** Play karaoke songs, sing into the Move's mic or line input, and shape your voice with the knobs and pads: polish, pitch tune, harmony, formant, echo, reverb and eight presets, built on the vocal engine from TinyVoice. Guests queue songs from their phones, and the lyrics go on the Move's screen, the phones and a TV.

<p align="center"><img src="docs/img/tv.png" alt="The lyrics on a TV: the singer's name, note bars, the line being sung, the score with stars, and a QR code to join" width="720"></p>

*The TV page during a song: note bars filling in, a "Great!" line, the score and stars. (A test singer, and a Creative Commons song.)*

TinyKaraoke is an overtake module for [Schwung](https://github.com/charlesvestal/schwung). It's an early development build: it works, but expect rough edges. Ideas for what could come next are in the [roadmap](ROADMAP.md).

**Jump to:** [Quick start](#quick-start) · [Songs](#songs) · [Controls](#controls) · [Phones and TV](#phones-and-tv) · [Score](#score) · [Speaker mode](#speaker-mode) · [Browser remote](#browser-remote) · [Building](#building)

## At a glance

| I want to... | Do this |
|---|---|
| Pick and play a song | Turn the **jog**, click to play; **Play** pauses |
| Change my voice | **Bottom row of pads**: 8 presets. **Knobs 2-7**: polish, pitch tune, harmony, formant, echo, reverb |
| Balance voice and music | **Knob 8** ([Auto blend](#it-follows-the-song) does most of it) |
| Move the song up or down | **Knob 1**, six semitones either way |
| Sing through loudspeakers | Automatic, or **Shift + Back** ([speaker mode](#speaker-mode)) |
| Let guests queue songs from their phones | **Menu** until the QR code shows; they scan it |
| Put the lyrics on a TV | Click the **jog** on the QR code screen and pick the TV |
| Sing against a friend | Enter both names on your phone, or press the **left arrow** ([duel](#duel)) |

## Quick start

1. **You need** an Ableton Move running [Schwung](https://github.com/charlesvestal/schwung) 1.10 or newer, a microphone (the Move's own, or one on its line input), and some [karaoke songs](#songs).
2. **Install** TinyKaraoke from Schwung's module catalog. Or download `TinyKaraoke.tar.gz` from the [latest release](https://github.com/fleshinachair/tinykaraoke/releases/latest), unpack it to `/data/UserData/schwung/modules/overtake/tinykaraoke/` on the Move and restart Schwung (then press **Enable** under Background service on its page in Schwung Manager, for the phones and TV).
3. **Add songs:** open `http://move.local:7700`, **Remote UI**, **Tool** tab, **Import songs** (or drop files on the song list).
4. **Start it:** choose **TinyKaraoke** in Schwung's overtake section, turn the jog to pick a song, click to play, and sing.
5. **To leave:** Shift + Volume + Jog click.

## Songs

| Kind | Files |
|---|---|
| **MP3+G** | A `.zip` with an `.mp3` and a `.cdg`, or the two side by side with the same name. The audio may also be `.ogg`, `.flac` or `.wav` |
| **Timed lyrics** | An audio file with a `.lrc` of the same name, loose or zipped |
| **UltraStar** | A `.txt` chart and the audio it names, in one folder or one `.zip`. The free [UltraStar-Deluxe](https://github.com/UltraStar-Deluxe/songs) and [Performous](https://performous.org/songs) packs come this way; `python tools/zip_ustar.py <folders> <output>` makes one small zip per song |
| **MIDI karaoke** | A `.kar`, or a `.mid` with lyrics in it, loose or zipped |

**No lyrics file?** An audio file on its own (the importer takes one too) isn't in the list until it has words. On the host's page (`/host`) or the Remote UI's song book, **Find lyrics online** looks those songs up on [lrclib.net](https://lrclib.net), a free lyrics site, by their tags (else an "Artist - Title" file name) and length, and saves the timed words beside them as `.lrc`. Their names go to lrclib.net; nothing is sent until you press it. Turn on the **Vocal cut** to sing over the original singer.

Import them from the browser remote, upload them in Schwung Manager (**Modules → TinyKaraoke → Assets**), or copy them into the module's `songs/` folder or `/data/UserData/UserLibrary/Karaoke/`; sub-folders are fine. **Shift + Menu** rescans. Updating keeps your songs; uninstalling deletes the `songs/` folder.

- **UltraStar and MIDI** songs have the tune in the file, so they are [scored on the notes](#score) and show note bars on the TV. Not yet supported: `RELATIVE` charts, and the second part of duets.
- **MIDI** songs play through the General MIDI soundfont that comes with TinyKaraoke (FluidR3Mono). To use another, put a `.sf2` named `soundfont.sf2` in the songs folder (or import one); delete it to go back. A MIDI file without lyrics is left out.
- **`.lrc`** files mostly time whole lines, so the words light up a line at a time; files with a time for every word (`<00:12.30>`) go word by word. A `.lrc` made for the original record only fits a backing track that starts at the same moment: `[offset:+500]` brings the words 500 ms forward.

## Controls

| Control | Does |
|---|---|
| Jog wheel | Turn: the song list (by artist, each with its key). **Shift + turn**: next letter. Click: play / pause |
| Play | Play / pause. **Shift + Play**: stop and rewind |
| Left arrow | Start a [duel](#duel); twice while one plays ends it |
| Right arrow | Skip to the next singer (press twice while a song plays) |
| Back | Close the song list. **Shift + Back**: [speaker mode](#speaker-mode) on / off |
| Menu | Lyrics / song info / the QR code for phones. **Shift + Menu**: rescan songs |
| Knob 1 **Track Key** | The backing track −6 … +6 semitones, same tempo. It stays set for the next song until you turn it back |
| Knob 2 **Polish** | High-pass, compression, de-esser, presence and air |
| Knob 3 **Pitch Tune** | Off at 0, natural correction by ~35%, a hard snap at the top |
| Knob 4 **Harmony** | Off, −1 Oct, +3rd, +5th. The +3rd and +5th follow the song's chords |
| Knob 5 **Formant** | A bigger (left) or smaller (right) voice at the same note. On **Monster/Chipmunk** it moves the pitch too |
| Knob 6 **Echo** | Stereo echo, its repeats on the song's beat |
| Knob 7 **Reverb** | Plate |
| Knob 8 **Mix** | Centre: both at full level. Left: track only. Right: mic only |
| **Shift** + knob 8 **Vocal cut** | Turns the song's own singer down, for songs that aren't backing tracks: sound that is the same in both speakers goes down (up to 24 dB, between 150 Hz and 8 kHz), as lead vocals usually are. Anything else in the centre dips too, often the snare. Does nothing on a mono song. On a MIDI song it is the **Melody cut**: the instrument playing the tune goes down, and nothing else. Kept for each song, so a song you cut comes back cut |
| Touch a knob | Shows its value. **Shift + tap**: reset it |

Your voice settings (preset, the knobs, speaker mode, scoring level) are remembered between sessions and through updates; the song's key shift isn't, and the Vocal cut is kept per song.

**Pads,** from the bottom row up:

1. **Presets:** Clean Studio, Classic Pub K, Arena Ballad, Pop Polish, 90s Hard Tune, Octave Duet, Vocoder, Monster/Chipmunk. The chosen one is white.
2. **Tuner:** a needle that moves left when you're flat and right when you're sharp. Green within 10 cents of a note in the key, yellow within 25, red further.
3. **Lyrics:** before a line, and after any gap of 5 s or more, all 8 light up and go out one every half second; sing when the last one goes out. They fill yellow as the line is sung.
4. **Mic level,** green to red; the top pad stays red for a second after a clip.

With the song list open (turn the jog, or **Shift + any pad**) the 32 pads are songs: tap to pick, tap again to play.

**Vocoder:** the preset turns your voice into a synth singing your words in tune with the song, with the Harmony knob's note and the chord's root under it. Formant makes a bigger or smaller robot; Pitch Tune below 100% makes it glide between notes.

**Another slot on your mic:** if a Schwung slot also uses the mic (Line In with effects, say), you would hear yourself twice. TinyKaraoke warns you; click the jog to mute that slot while you sing. It's unmuted when you leave.

## It follows the song

- **Auto key:** TinyKaraoke listens to each song once, in the background, and finds its key and chords, even through a key change. Pitch Tune and the harmonies follow them. Pick a key yourself in the browser remote and it stays for that song.
- **Echo in time:** the echo's repeats are set to the song's tempo.
- **Auto blend:** your voice is kept just above the music (up to 9 dB either way, holding still between phrases), and the music dips a little where words carry while you sing. The Mix knob sets the balance on top.

Each can be turned off in the browser remote.

## Phones and TV

Guests use their own phones on the same Wi-Fi, with nothing to install: press **Menu** on the Move until the QR code shows, and they scan it.

- **Guests** search the songs, add one with their name, see who's next, and take their own songs off again.
- **Lyrics** on a phone show the same as the TV: words, note bars, score, stars and the moving background.
- **Controls** show the voice settings. Guests can only look until the host unticks **Lock controls to host**.
- **Artwork:** the TV and the phones show each song's cover, from its own files (an UltraStar `#COVER`, a picture with the song's name beside it or in its zip, or the cover in its tags). **Find artwork online** on `/host` looks the rest up in Apple's iTunes search, a song every 3 seconds; their names go to Apple, only when you press it.
- **The host** opens `/host` with the PIN (hold **Shift** on the QR code screen to see it): play, pause, skip, reorder, remove, the lock, and the TV background.
- **The queue** starts the next song 10 seconds after one ends (**Play** starts it at once, **Stop** holds it), carries on with every browser closed, and comes back if you close and reopen TinyKaraoke.

**On a TV:** click the jog on the QR code screen, turn to a **Chromecast** or **Google TV**, and click (again to stop); or use **Cast lyrics to TV** on the host's page. Any other screen can open the address on the QR code screen with `/lyrics` on the end. The TV shows the lyrics full screen, the singer, a meter for how much was in key, the score and stars, who's next, a "Sing in 12" count before each line after a break, a progress bar, and a QR code for guests. A soft background moves with the music (**Bokeh**, **Aurora**, **Swirl** or **Off**), and a line sung well sends a wave of gold light through it. The sound stays on the Move. A Chromecast opens the page with [DashCast](https://github.com/madmod/dashcast), a public Cast app, so it needs internet access.

**Apple TV** (HD or 4K): it's in the same list. The first time, the TV shows a four-digit code: type it on the host's page or enter it with the jog. It shows what the TV page shows (the words, the guests' QR code, singer, score and stars, the meter, note bars, duels, count-ins and the score card) without the moving background. If it doesn't work, please send `airplay.log` from TinyKaraoke's folder.

The phones and TV need the module's background service (Schwung 1.10+). If Menu never shows a QR code, press **Enable** under Background service on TinyKaraoke's page in Schwung Manager. The port and PIN are in `queue.json` in the module's folder.

## Score

<p align="center"><img src="docs/img/remote-score.png" alt="The score card at the end of a song, over the lyrics" width="420"></p>

Sing a song to the end (or stop after 60% of it) and you get a score out of 100 on the Move, the phones and the TV.

- **Songs with notes** (UltraStar, most MIDI): how much of each note you held, in any octave. Golden notes count double. **Easy, Medium or Hard** sets how close counts (two semitones, one, or a quarter tone); each level keeps its own best.
- **MP3+G and `.lrc`:** 60% in key (sung on a note of the song's key) and 40% words (singing while the words colour in).
- **Line bonus:** good lines earn a little extra, more from the third in a row. It never takes points away.
- **Stars:** at 20, 40, 60, 75 and 90 points.

Each song's best is kept, and the card says when you beat it.

## Duel

Two singers share one mic, taking verses in turn, and each gets a score. Add a song on your phone with a second name under **Singing against someone?**, or press the **left arrow** on the Move. TinyKaraoke swaps singers about every 20 seconds where the song leaves a gap, and the TV counts down to each swap. A duel doesn't count as a song's best.

## Speaker mode

For singing through loudspeakers instead of headphones. It turns itself on when the mic hears the song coming back from speakers, or hears feedback starting; **Shift + Back** turns it on or off by hand. It then:

- turns the mic down between phrases, so the room can't build a ring;
- notches out feedback tones as they start;
- shifts the voice up 3 Hz, so a room resonance can't build in place;
- cuts the lows and trims the reverb and echo;
- lowers the music under your voice instead of raising the voice.

Placement still matters most: speakers in front of you and facing away, mic held close. The Move's built-in mic next to its own speakers will always howl; use a wired mic.

## Browser remote

<p align="center"><img src="docs/img/remote.png" alt="The browser remote: lyrics, transport, live meters, vocal presets and knobs, queue and song list" width="420"></p>

With TinyKaraoke open on the Move, go to `http://move.local:7700`, **Remote UI**, **Tool** tab: transport and seek, the song list with search, import and delete, the queue, the lyrics (**⛶** for full screen), meters, and every voice control, kept in step with the knobs.

## Building

Needs [zig](https://ziglang.org/download/), [Go](https://go.dev/dl/) and bash (Git Bash works on Windows).

```bash
bash scripts/test.sh              # tests
bash scripts/build.sh             # cross-compile -> build/TinyKaraoke.tar.gz
bash scripts/install.sh --build   # sideload to the Move (MOVE_HOST, MOVE_USER to change)
```

## Licence

GPL-3.0-only, (c) 2026 Mathew Taylor. Third-party code, the soundfont and test material: [CREDITS.md](CREDITS.md).
