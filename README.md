# TinyKaraoke

**A karaoke machine in your Ableton Move.** Load MP3+G, UltraStar or MIDI karaoke songs, sing into the Move's mic or line input, and shape your voice with the knobs (polish, pitch tune, harmony, formant, echo and reverb) and eight presets on the pads, built on the vocal engine from TinyVoice.

TinyKaraoke is an overtake module for [Schwung](https://github.com/charlesvestal/schwung). **v0.6.0 is an early development build**: songs (MP3+G, and newer and rougher UltraStar and MIDI karaoke), playback, the vocal chain, key shift, a browser remote, a song queue guests join from their phones, lyrics on a TV, and lyrics on the Move's screen work. Ideas for what could come next are in the [roadmap](ROADMAP.md).

<p align="center"><img src="docs/img/remote.png" alt="The browser remote: lyrics, transport, live meters, vocal presets and knobs, queue and song book" width="420"></p>

*The browser remote (Schwung Manager, Remote UI, Tool tab), showing a made-up demo song.*

**Jump to:** [Quick start](#quick-start) · [Controls](#controls) · [Songs](#songs) · [Browser remote](#browser-remote) · [Phone queue](#phone-queue) · [Speaker mode](#speaker-mode) · [Building](#building) · [Roadmap](ROADMAP.md)

## At a glance

| I want to... | Do this | More |
|---|---|---|
| Pick and play a song | Turn the **jog**, click to play; **Play** pauses | [Controls](#controls), [Songs](#songs) |
| Play UltraStar, MIDI karaoke (`.kar`) or `.lrc` songs | Copy them in like any song; MIDI needs a `soundfont.sf2` beside them | [Songs](#songs) |
| Change my voice | **Bottom row of pads**: the 8 presets. **Knobs 2-7**: polish, pitch tune, harmony, formant, echo, reverb | [Controls](#controls), [Vocoder](#vocoder) |
| Balance voice and music | **Knob 8** (Auto blend does most of it) | [Auto blend](#auto-blend) |
| Move the song up or down | **Knob 1**, six semitones either way | [Track key](#track-key) |
| Sing through loudspeakers | Automatic, or **Shift + Back** (speaker mode) | [Speaker mode](#speaker-mode) |
| See how I'm doing | The **pads**: tuner, lyrics count-in, mic level | [Pads](#pads), [Score](#score) |
| Let guests queue songs from their phones | **Menu** until the QR code shows; they scan it | [Phone queue](#phone-queue) |
| Put the lyrics on a TV | Click the **jog** on the QR code screen and pick a Chromecast or an Apple TV (experimental), or open the address it shows with `/lyrics` on any screen | [Phone queue](#phone-queue) |
| Sing against a friend with one mic | Enter both names on your phone, or press the **left arrow** on the Move | [Duel](#duel) |
| Use a browser instead | `http://move.local:7700`: songs, queue, meters, all the controls | [Browser remote](#browser-remote), [Queue](#queue) |
| Have it follow the song | Automatic: key, chords and tempo | [Auto key](#auto-key), [Echo in time](#echo-in-time) |

## Quick start

1. **You need** an Ableton Move running [Schwung](https://github.com/charlesvestal/schwung), a microphone (the Move's own, or one on its line input), and some karaoke songs (MP3+G, UltraStar or MIDI `.kar`: see [Songs](#songs)).
2. **Install:** download `TinyKaraoke.tar.gz` from the [latest release](https://github.com/fleshinachair/tinykaraoke/releases/latest), unpack it so you have `/data/UserData/schwung/modules/overtake/tinykaraoke/` on the Move, and restart Schwung. Or build and sideload in one step (see [Building](#building)):
   ```bash
   bash scripts/install.sh --build
   ```
3. **Add songs:** open `http://move.local:7700`, **Remote UI**, **Tool** tab, and use **Import songs / soundfont** (or drop files on the song book). More ways are in [Songs](#songs). MIDI karaoke (`.kar`) also needs a General MIDI soundfont named `soundfont.sf2` in the songs folder.
4. **Start it:** on the Move, choose **TinyKaraoke** in Schwung's overtake section. Turn the jog wheel to pick a song, click it to play, and sing. Knobs 1-8 shape your voice (see [Controls](#controls)).
5. **Singing through loudspeakers?** [Speaker mode](#speaker-mode) stops the mic whistling. It turns itself on when it notices; press **Shift + Back** to have it on from the start.
6. **To leave:** Shift + Volume + Jog click.

## Songs

TinyKaraoke plays standard **MP3+G** files:

- a `.zip` holding one `.mp3` and one `.cdg`, or
- an `.mp3` and a `.cdg` with the same name, side by side

(the audio may be `.ogg`, `.flac` or `.wav` too), any of those audio files with **timed lyrics** (`.lrc`, see below) in place of the `.cdg`, and **MIDI karaoke** (`.kar`, or a `.mid` that has lyrics; loose or in a `.zip`) and **UltraStar** songs (both new, and rough still, see below): a `.txt` chart and the audio it names (`.mp3`, `.ogg`, `.wav` or `.flac`) in one folder, or both inside a `.zip`. The free [UltraStar-Deluxe songs](https://github.com/UltraStar-Deluxe/songs) (Creative Commons) and [Performous](https://performous.org/songs) packs come that way. The lyrics are drawn from the chart's syllables, so the screen, the count-in and the pads work as for MP3+G. The easiest way in is **one `.zip` per song**: `python tools/zip_ustar.py <song folders or a whole pack> <output folder>` makes a small zip for each chart (the chart and its audio only, named "Artist - Title"), and those import from the browser remote or Schwung Manager like any MP3+G zip. They are [scored on the chart's notes](#score). Not supported yet: `RELATIVE` charts and duets (the first singer's part plays).

**MIDI karaoke** needs a **General MIDI soundfont** to turn the notes into sound: put a `.sf2` file named `soundfont.sf2` in TinyKaraoke's songs folder (it's kept when you update). Without one the Move says "No soundfont.sf2". None is bundled: [GeneralUser GS](https://www.schristiancollins.com/generaluser) (about 32 MB; its licence allows use in software, though its author says he can't be sure of every sample's origin) works well, and any General MIDI `.sf2` will do. The file's lyric events are drawn like any other song's, and the key finder, key shift and the vocal chain work as usual. The song is played from the soundfont as it loads, so a long song takes a few seconds to be ready, and the soundfont uses memory (roughly twice its size) while a MIDI song is open. The sound is only as good as the soundfont. Lyric markers vary between files (`/` starts a line, `\` a paragraph; `@T` lines give title and artist), so tell me about any file that shows odd lines or timing.

**Timed lyrics (`.lrc`):** put a `.lrc` with the same name beside an audio file (or both in a `.zip`), and it's a song. Most `.lrc` files only say when each *line* starts, so on the phones and the TV a line lights up whole, and on the Move and an Apple TV the colouring runs through it at an even pace, which is a guess. Files with a time for every word (`<00:12.30>`) light up word by word. There is no tune in them, so they are scored as MP3+G is. If a song has both, the `.cdg` is used. A `.lrc` made for the original record only fits a backing track that starts at the same moment; an `[offset:+500]` line in it brings the words 500 ms forward. Remember that an ordinary song still has its singer on it.

Import them from the browser remote (below), upload them in Schwung Manager (`http://move.local:7700`, **Modules → TinyKaraoke → Assets**), or copy them into `/data/UserData/schwung/modules/overtake/tinykaraoke/songs/` or `/data/UserData/UserLibrary/Karaoke/`. Sub-folders are fine. A MIDI file without lyrics in it (an instrumental) isn't a karaoke song, and is left out. MIDI songs are listed by the title and artist inside the file when there are any, else by the file's name. Press **Shift + Menu** on the Move to rescan. Updating TinyKaraoke keeps your songs; uninstalling it deletes the `songs/` folder inside it.

Any sample rate works (songs are converted to the Move's 44.1 kHz as they load).

## Browser remote

With TinyKaraoke open on the Move, go to `http://move.local:7700`, **Remote UI**, **Tool** tab. It has play / pause / stop and seek, the song list with search, and the voice controls (including mic gain and the tuning key and scale), kept in step with the knobs. **Import songs** (or drop files on the song list) takes `.zip` files, and `.mp3` + `.cdg` pairs with the same name picked together; a file with the same name as one already there replaces it. **Delete** beside a song (then **Delete from Move**) removes its files from the Move. The lyrics play on its screen in the disc's own colours, in step with the song; **⛶** (or double-click) makes them full screen, where the browser allows it.

### Queue

**+ Queue** beside a song adds it to **Up next** (up to 32; the same song can be there twice). When a song ends, the first queued one starts 10 seconds later, long enough to see your score; the Move shows **Next in 7s** with its title. Move songs up or take them off in the list.

- **Play** (or **Play next now**) starts the next one at once.
- **Stop** holds the queue: nothing starts by itself until another song ends.
- With no song loaded yet, queue some and press **Play**.
- The queue is on the Move, so it carries on with the browser closed. It's cleared when you leave TinyKaraoke (the [phone queue](#phone-queue) brings it back), and a song you delete or replace drops off it.

### Meters

Above the voice controls: **Mic** (what goes into the voice effects; says **Clip** if the input is overloading, and dims while speaker mode's gate is shut), **Music**, **Output**, and **Pitch** (how far you are from the nearest note of the tuning key, with the note's name).

## Phone queue

Guests pick songs on their own phones, on the same Wi-Fi as the Move. Nothing to install and no sign-in: press **Menu** on the Move until the **Join** screen shows, and scan the QR code (or type the address beside it).

- **Guests** search the songs, add one with their name, see what's playing and who's next, and can take their own songs off again. It's the same queue as the remote's, so the Move and the remote show the singers' names too.
- **Lyrics** on the phone are the TV's page without the QR code: the same words, note bars, score, stars and moving background, upright or on its side. UltraStar and MIDI songs scroll line by line; MP3+G lyrics are pictures, so they show as the disc draws them.
- **On a TV or tablet,** open `/lyrics`: the lyrics full screen, with the singer's name, a meter that fills up the more of the last few seconds was sung in the song's key, the score as it builds up, and who is next with which song. In an intro or a break of 8 seconds or more it counts down to the next line ("Sing in 12"), and so does the foot of the Move's screen. When a song ends, the score card shows how much was in tune, how many of the words were sung, the song's best, and the five best scores since the Move was switched on. The meter says "In key" when TinyKaraoke knows the song's key, and "In tune" (any of the twelve notes) when it doesn't; it doesn't know the melody. For songs whose file has the tune (UltraStar, and most MIDI karaoke) there are **note bars** instead: each line's notes fill in as you hit them, what you sang instead is drawn in pink, golden notes count double, and a good line gets a Good, Great or Perfect. A QR code in the corner lets anyone join from the sofa, and fills the screen while nothing is playing.
- **Controls** show the voice settings and the song's key, in step with the Move's knobs. Guests can only look until the host unticks **Lock controls to host**. Mic gain, mute and speaker mode stay with the host either way, since they can make the room howl.
- **The host** opens `/host` and signs in with the PIN (hold **Shift** on the Join screen for the host page's own QR code and the PIN, or look in the remote's Tool tab): play, pause, skip, reorder, remove, rescan, and the lock. Nobody has to: everything can be run from the Move, where Play starts the queue.
- **Cast the lyrics to a TV** (a Chromecast or Google TV on the same network) from the Move: click the jog wheel on the Join screen, turn to a TV and click; click again to stop. Or from the host's page, with **Cast lyrics to TV**. The TV opens it with [DashCast](https://github.com/madmod/dashcast), a public Cast app that isn't ours, so the TV needs internet access, and it sees the Move's local address. The sound still comes from the Move. Under the title a small bar shows how far through the song it is, with the time left. Behind the lyrics a soft background moves with the music: drifting glows (**Aurora**), floating lights (**Bokeh**) or slowly turning bands of colour (**Swirl**); it starts as Bokeh, and the host picks one or **Off** next to the cast button, for the TV and the phones alike. Sing a line well and a wave of gold light goes up through it (in a duel, in the singer's colour): for songs with note bars by the notes, for the others by how much of the line was sung, and in key. The Move measures each song's bass, middle and top once, after it has loaded, so the TV only draws and the Move does no extra work while somebody sings; a TV too slow for it gets a lighter picture, then a plain one.
- **Apple TV (experimental, not yet tried on a real one):** it's in the same list. The first time, the TV shows a four-digit code: type it on the host's page, or put it in with the jog wheel on the Move. It gets the words, the singer, the score, the count-in and who is next, but not the moving background, the note bars or the QR code. It should work with an Apple TV HD or 4K, not a 3rd generation one. If it doesn't work, `airplay.log` in the module's folder says why: please send it in.
- Close TinyKaraoke and the queue is put back when you open it again, until the Move is switched off.

It runs as a [background service](https://github.com/charlesvestal/schwung/blob/main/docs/MODULES.md), which needs **Schwung 1.10 or newer**. If there is no Join screen, open TinyKaraoke's page in Schwung Manager and press **Enable** under Background service (an update from an older version leaves it off until you do). The port (8088) and the PIN are in `queue.json` in TinyKaraoke's folder; restart the service after changing them. Anyone on your Wi-Fi can reach the guest page while the service runs.

## Another slot on your mic

If a Schwung slot is also using the mic (for example Line In with effects), you would hear your voice twice. TinyKaraoke warns you on the Move and on the web page. **Click the jog wheel** to mute that slot while you sing (**Shift + click** toggles it later). It is unmuted when you leave TinyKaraoke, or the next time you open it if it closed abnormally.

## Controls

| Control | Does |
|---|---|
| Jog wheel | Turn: the song list, by artist (disc codes like `VSPH04-611` are left off, and "The" doesn't count); the song's key is at the top. **Shift + turn**: to the next letter. **Menu** in the list: one song at a time, its title as big as fits. Click: load the song (it plays) / play-pause |
| Play | Play / pause. **Shift + Play**: stop and rewind |
| Left arrow | Start a [duel](#duel) on the loaded song; while one plays, twice ends it |
| Right arrow | Skip to the next singer, if someone doesn't want to finish. While a song plays it asks, and a second press skips; with nobody waiting it stops the song |
| Back | Close the song list. **Shift + Back**: speaker mode on / off |
| Menu | Lyrics (full screen) / song info / the [phone queue](#phone-queue)'s QR code. **Shift + Menu**: rescan the song folders |
| Knob 1 **Track Key** | Moves the backing track −6 … +6 semitones, same tempo (see **Track key**) |
| Knob 2 **Polish / Comp** | High-pass, compression, de-esser, presence and air |
| Knob 3 **Pitch Tune** | Off at 0; full-strength natural correction by ~35%; a hard, instant snap at the top |
| Knob 4 **Harmony** | Off, −1 Oct, +3rd, +5th. +3rd and +5th follow the song's chords (see **Auto key**) |
| Knob 5 **Formant** | −100 … +100%: a bigger (left) or smaller (right) voice at the same note, up to ~5 semitones; centre is your own voice. On **Monster/Chipmunk** it moves the pitch too: −100% is Monster (where the preset starts), +100% Chipmunk |
| Knob 6 **Echo / Delay** | Stereo echo, its repeats on the song's beat (see **Echo in time**) |
| Knob 7 **Reverb** | Plate |
| Knob 8 **Mic / Track Mix** | Centre: both at full level (with Auto blend, your voice levelled just above the music; touching the knob shows by how much). Left: track only. Right: mic only |
| Pads, bottom row | The 8 vocal presets: Clean Studio, Classic Pub K, Arena Ballad, Pop Polish, 90s Hard Tune, Octave Duet, Vocoder, Monster/Chipmunk (see **Pads**) |
| Touch a knob | Shows its value. **Shift + touch**: reset it |
| Shift + Volume + Jog click | Exit (Schwung's own escape) |

Pitch Tune and the +3rd / +5th harmonies follow the song's key (see **Auto key**), or the key and scale you set in the browser remote. The harmonies also follow the song's chords.

## Vocoder

The **Vocoder** preset turns your voice into a synth that sings your words: TinyVoice's 16-band vocoder, its synth playing the note you sing snapped to the song's key, a harmony note, and the chord's root underneath, so the robot sings in tune with the song (it follows the chords, see **Auto key**).

- Knob 4 **Harmony** picks the synth's second note: **+3rd** (the preset's), **+5th**, **−1 Oct** or **Off** (just your note and the chord's root).
- Knob 5 **Formant** makes a bigger (left) or smaller (right) robot.
- Knob 3 **Pitch Tune** at 100% jumps from note to note; lower, the synth glides between them.
- It's as loud as your own voice would be, so Auto blend and the Mix knob work as usual. Before you've sung a note it plays the key's root and fifth.

## Track key

Knob 1 (or **Track key** in the browser remote) moves the whole backing track up or down a semitone at a time, up to six either way, without changing its tempo or the lyrics' timing. Turn it down if the song sits too high for you, up if it's too low.

- A new key takes a moment to get going: the old key carries on until it's ready, then fades over. After jumping somewhere else in the song, the music waits a moment for the new key there.
- The tuning key and scale, and the chords the harmonies follow, move with it (a song in C played at +2 tunes your voice to D).
- The setting stays for the next song too, until you turn it back (Shift + touch the knob resets it).

## Pads

While a song plays, the four rows of pads are, from the bottom:

| Row | Shows |
|---|---|
| 1 (bottom) | The 8 vocal presets (Clean Studio … Monster/Chipmunk, left to right), each in its own bright colour. Tap one to switch; the chosen one is white |
| 2 | A tuner: a needle that glides left when you're flat and right when you're sharp (half a semitone at the edges). Green when you hold a note within 10 cents of the nearest note of the voice key (or the nearest semitone on Chromatic): both middle pads light. Yellow within 25 cents, red further. It can't tell you whether it's the *right* note: it doesn't read the song's melody (not even from UltraStar or MIDI songs, yet) |
| 3 | The lyrics. Before the first line, and after any gap of 5 s or more, all 8 light cyan and go out one every half second (the last second in white): sing when the last one goes out. While a line is sung it fills yellow as the words are coloured in |
| 4 (top) | Mic level, green to red. The top pad stays red for a second if the mic clipped. In speaker mode the meter dims while the gate is shut, and the row flashes violet when a howl is caught |

With the song list open (turn the jog, or **Shift + any pad**) the 32 pads are songs, from the top left: tap one to pick it (it shows on the screen), tap it again to play it. White is the one picked, green the one playing; more than 32 songs page with the jog.

Songs are in order of artist and title everywhere: on the Move, the pads, the browser remote and the phones.

## Auto blend

On unless you turn it off (the **Auto blend** button in the browser remote). It keeps your voice sitting in the song:

- **Level:** it listens to the music and to your voice while you sing, and turns your voice up or down (by up to 9 dB, a few dB a second) to sit just above the music. Between phrases it holds still, so it never turns up the room. In speaker mode the voice is boosted by 3 dB at most, so it can't push the room into feedback; instead the music gives way (never less than 3 dB while you sing, up to 12 dB) so your voice sits about 6 dB over it. The Mix label and the remote's **Auto blend** button show the music's cut.
- **Room for the words:** while you sing, the music dips by 4 dB around 2.5 kHz, where words carry, so you don't fight the guide melody or backing vocals. The music doesn't sound quieter, and it comes back within half a second of you stopping.

The Mix knob still sets the balance on top of that.

## Auto key

On unless you turn it off (the **Auto key** button in the browser remote). TinyKaraoke listens to every song once to find its key: in the background, one song after another, after it starts (the song playing goes first). The key is worked out from the track itself, so a backing track recorded in a different key from the original record still gets the right one. Keys found are kept in `keys.txt` in TinyKaraoke's folder, so each song is only listened to once; a song you import or replace is listened to when it arrives.

- The song book (on the Move and in the browser) shows each song's key.
- When a song plays, the tuning key and scale are set to it, and follow any key change partway through (the last chorus going up, say).
- A song without a clear key (very chromatic, modal, or spoken) stays chromatic, and so does a song still being listened to.
- Pick a key or scale yourself in the browser and it stays for the rest of that song.

A major key and its relative minor (C and Am) have the same notes, so even where the name could go either way, the tuning is the same.

While it listens it also works out the song's chords (major and minor triads, a few a second), and the **+3rd** and **+5th** harmonies sing them. When you sing a note of the chord playing, the harmony takes the chord's next note up (+3rd) or the one after (+5th), so you and the harmony make the chord, even when it isn't one of the key's own (the A major in a song in C, say). Between chord notes, and before a song has been listened to, the harmonies keep to the key's scale. Turn Auto key off and they keep to the scale too.

## Echo in time

On unless you turn it off (the **Echo in time** button in the browser remote). While TinyKaraoke listens to a song for its key, it also finds its tempo, and sets the echo's two repeats to the note lengths nearest to the preset's own times: Clean Studio's quick slapback becomes a sixteenth and a dotted sixteenth, Arena Ballad's long echo an eighth and a dotted eighth, and so on, so the repeats land on the beat. Touch knob 6 to see the tempo. Before a song has been listened to, or in a song without a steady beat, the preset's times are used.

## Score

<p align="center"><img src="docs/img/remote-score.png" alt="The score card at the end of a song, over the lyrics" width="420"></p>

*The score at the end of a song: in-tune and words, with your best kept for next time.*

Sing a song to the end (or stop it at least 60% of the way through) and the Move shows your score out of 100, with the pads filling up to it. The browser remote shows it too. Press any button, turn the jog or tap a pad to close it.

- **In tune:** how much of what you sang sat on a note of the song's key: within 20 cents counts in full, 50 cents or more counts nothing (the same reading as the tuner pads, before any pitch correction).
- **Words:** how much of the time the words were colouring in you were singing. Instrumental breaks don't count, nor do the dashes some discs count them down with.
- **Score:** 60% In tune and 40% Words (In tune alone if the song has no lyrics to follow).
- **Songs with the tune in the file** (UltraStar, and MIDI karaoke when one of its instruments plays the melody) are scored on the **notes** instead: how much of each one you held, in any octave, and following the song if you change its key. A golden note counts double, a rapped one only needs a voice, and a freestyle one isn't scored. In tune and Words are still shown.
- **Easy, Medium or Hard** sets how far off a note still counts: about two semitones, one, or a quarter tone. Set it in the browser remote, or under Controls on the phone pages. Each level keeps its own best.
- **Line bonus:** every line sung well ("Great!" or better) earns a little on top, and more from the third in a row: up to a quarter of what your score is short of 100. It never takes points away.
- **Stars:** one from 20 points, then 40, 60, 75, and all five from 90. On the TV page they fill as the song goes on.

Each song's best score is kept in `scores.txt` in TinyKaraoke's folder, and the card says when you beat it. You need to have sung for 10 seconds or more to get a score. MP3+G has no melody in it, so there the score can't tell a right note from a wrong note that is still in the key.

## Duel

Two singers, one microphone: you take the verses in turn, and each get your own score.

- **From a phone:** add a song with your name, and the other singer's under **Singing against someone?**
- **On the Move:** press the **left arrow** with a song loaded. Without names it's Player 1 against Player 2. Starting or ending one clears the scores so far.

TinyKaraoke finds the verses from the words and swaps where the song leaves time to hand the mic over, about every 20 seconds of singing. The TV page counts down to each swap and shows both names and scores, with the lines that scroll by in their singer's colour. On the Move the count is at the foot of the screen. At the end the better score wins; a duel doesn't count as a song's best, since nobody sang all of it.

## Speaker mode

For singing through loudspeakers instead of headphones. It turns itself on:

- when the mic hears the song coming back from loudspeakers (the Move's own, or ones in its output socket), about 10 seconds into the music. Headphones don't set it off;
- as soon as it hears feedback (one steady tone, with no harmonics, that is growing or already very loud; a held "ooh" isn't).

The Move says so when it happens. **Shift + Back**, or **Speaker mode** in the browser remote, turns it on or off by hand, and then it stays as you set it until something is plugged into or pulled out of the output socket. **Auto speaker mode** in the browser remote turns the automatic part off.

Like a karaoke machine's feedback guard, it:

- turns the mic down 18 dB between phrases, so the room can't build up a ring;
- listens for feedback (one steady tone with no harmonics, and not one of the note you are singing) and puts a narrow notch on it, deeper if it keeps ringing; up to 8 notches, each released after 2 quiet minutes;
- shifts the voice up 3 Hz, so a room resonance can't build in place;
- raises the low cut to 150 Hz, halves the compressor's make-up gain, and trims reverb and echo repeats;
- keeps your voice audible without turning it up: the track is lowered under you (see [Auto blend](#auto-blend)), because the mic also hears the track from the speakers.

With **Auto speaker mode** off it only warns you about feedback: it shows **Feedback? Shift + Back turns on speaker mode** on the Move, blinks the mic-meter pad row red, and puts a banner with a **Turn on speaker mode** button in the browser remote. At most one warning every 20 seconds.

Placement still matters most: speakers in front of you and facing away, mic held close. Nothing can stop the Move's built-in mic howling next to its own speakers; use a wired mic.

## Building

Needs [zig](https://ziglang.org/download/), [Go](https://go.dev/dl/) (for the phone queue) and bash (Git Bash works on Windows).

```bash
bash scripts/test.sh              # native tests + the ui.js test (node)
bash scripts/build.sh             # cross-compile -> build/TinyKaraoke.tar.gz
bash scripts/install.sh --build   # sideload to the Move (MOVE_HOST, MOVE_USER to change)
```

## Licence

GPL-3.0-only, (c) 2026 Mathew Taylor. Third-party code and test material: [CREDITS.md](CREDITS.md).
