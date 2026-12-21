# Roadmap

What TinyKaraoke can do so far, oldest first, and then ideas for later. The ideas are only ideas: nothing here is promised, and they have no order, dates or version numbers.

## Delivered

- **0.1.0** (2026-12-18)
  - MP3+G songs, with lyrics full screen on the Move and in a browser.
  - The live voice: polish, pitch tune, harmony, echo, reverb, eight presets, and a vocoder.
  - Speaker mode against feedback, and a warning when the mic howls with it off.
  - Auto blend, auto key and chords, echo in time with the song, and a key shift of up to 6 semitones either way.
  - A score for each song, a queue, pads for presets, tuner, lyrics and song launching, and a browser remote with meters.
- **0.1.1** (2026-12-18)
  - UltraStar songs, with MP3, Ogg Vorbis, WAV or FLAC audio.
  - A clearer voice in speaker mode, and brighter preset pads.
- **0.1.2** (2026-12-18)
  - UltraStar zips whose audio has the wrong file ending now load, and `tools/zip_ustar.py` makes one small zip per song.
- **0.2.0** (2026-12-18)
  - MIDI karaoke (`.kar`, or `.mid` with lyrics), through a soundfont you supply.
  - Sharper lyrics in the browser, and `.kar`, `.mid` and `.sf2` import there.
- **0.2.1** (2026-12-18)
  - The remote's import button says it takes a soundfont too.
- **0.2.2** (2026-12-18)
  - A Formant knob: a bigger or smaller voice at the same note, on its own or with a harmony.
- **0.3.0** (2026-12-19)
  - Phone queue: guests scan a QR code and queue songs from their phones, with lyrics and voice controls; the host has a page of their own behind a PIN.
  - A lyrics page for a TV, with the singer's name, an in-key meter, the score, and who is next. It can be cast to a Chromecast, from the host page or the Move.
  - Fixed: the score and the pads' count-in no longer take the dashes some discs count a break down with for words to sing, and the preset pads show the preset's name again.
- **0.4.0** (2026-12-20)
  - Duels: two singers share one mic and take the verses in turn, each with their own score.
  - The TV page counts down to the next line in an intro or a long break.
  - Scoring on the notes for UltraStar and most MIDI karaoke songs, at Easy, Medium or Hard, with note bars on the TV page.
  - Speaker mode turns itself on when the sound comes out of loudspeakers.
  - The Move's right arrow skips to the next singer, and the line being sung is taller on its screen.
  - The guests' QR code on the TV page.
  - An animated background on the TV page that moves with the music (aurora or bokeh, or off), chosen on the host's page.
  - A small progress bar and the time left under the title on the TV page.
  - The TV page plays a tiny hidden video while casting, to keep a Chromecast's screensaver off (not yet tried on every Chromecast).
- **0.5.0** (2026-12-20)
  - Lyrics on an Apple TV over AirPlay, from the host's page or the Move, with nothing else to install. Experimental: not yet tried on a real Apple TV.
- **0.6.0** (2026-12-20)
  - Stars that fill as you sing, and a bonus for good lines in a row.
  - The TV's background lights up after a line sung well, and a new swirling one to choose.
  - The phones' Lyrics tab shows what the TV shows, without the QR code.
  - Songs with timed lyrics (`.lrc`), and `.ogg`, `.flac` or `.wav` audio next to a `.cdg` or `.lrc`.
- **0.7.0** (2026-12-20)
  - MIDI karaoke plays straight away: a soundfont comes with TinyKaraoke. Your own `soundfont.sf2` still comes first.
  - Busy MIDI songs no longer distort, and use much less memory.
  - A shorter README, with a picture of the TV page.
- **0.8.0** (2026-12-21)
  - The Apple TV works (tried by a tester), and now shows what the TV page shows: the guests' QR code, stars, the in-key meter, note bars, duels, the time left, and the score card with the best so far. Only the moving background stays on the TV page.
- **0.8.1** (2026-12-21)
  - Phones keep their screen on while the Lyrics tab is open (tried on Android in Chrome).
- **0.9.0** (2026-12-21)
  - Lyrics for MP3s that have none: **Find lyrics online** looks them up on LRCLIB and saves them beside the song. The importer now takes a lone MP3.
  - Song artwork on the TV page and the phones: from the song's own files or tags, or **Find artwork online** (iTunes search).
  - **Vocal cut** (Shift + the Mix knob, a slider on the phones, a knob in the Remote UI) turns a song's own singer down. On MIDI songs it is a **Melody cut** that mutes the instrument playing the tune.
  - The song title on one line with the artist small underneath, on every screen; the guests' QR code is now top right on the TV page, as big as the artwork.
  - Song names are tidied: `Artist:` / `Title:` labels, years in brackets, key tags and underscores go.
  - **Find lyrics online** and **Find artwork online** also in the Remote UI.
- **0.9.1** (2026-12-21)
  - Your voice settings (preset, the knobs, speaker mode, scoring level) are remembered between sessions and through updates. The **Vocal cut** is kept for each song.
  - **Melody cut** on MIDI songs also takes out the instruments that play the tune again (Cecilia's brass), not just the first.
  - The phones' controls are knobs, not sliders: a tap does nothing, so scrolling can't push one to full.

## Ideas

- **Schwung catalog:** install from Schwung's own module list ([pull request open](https://github.com/charlesvestal/schwung/pull/763)).
- **Screen reader:** speak what the Move's screen shows.
- **Duets:** the two parts in UltraStar duet files. Two singers at once needs a second mic input, which needs an experiment first.
- **Medley and shuffle:** song snippets one after another, or random songs as background music.
- **Guide vocals:** on or off, for songs with a separate vocal track.
- **Cleaner key and tempo changes for MIDI songs:** move the notes themselves instead of shifting the audio.
- **Cleaner vocal removal for your own MP3s:** the Vocal cut only dims a centred voice. A tool for your computer could take the vocals out properly and hand the Move an ordinary MP3+G zip; separating vocals is too much work for the Move itself.
- **Note scoring for your own MP3s:** timed lyrics from LRCLIB carry no pitches, so an MP3 only scores on singing during the lines and staying in key. The idea: take the singer out of the original with the vocal cut, run the pitch tracker over what's left, and use that as the tune to score against. It should work on songs with a clear, centred lead vocal and go wrong with backing vocals, doubled leads or effects, so it would need trying on a few real songs first.
- **Apple TV picture:** the guests' QR code in the top right, as on the TV page.
- **Record your take,** saved with the backing track.
- **Playlists, favourites and filters:** saved on the Move, by year, genre, artist, most played or never sung.

Not planned: Karafun `.kfn` files, video karaoke, and SingStar's own song packages, which are protected or need video.
