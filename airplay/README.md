# tinykaraoke-airplay

Puts TinyKaraoke's lyrics on an Apple TV. The phone queue's service (`sidecar/airplay.go`) runs it while the host casts
to one; `main.go` says how the two talk. Build it with `scripts/build_airplay.sh`, which `scripts/build.sh` does.
In the source tarball of a release everything is in place already:
`CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -tags no_gstreamer ./cmd/tinykaraoke-airplay`.

- `tv.go` is the TV page (`sidecar/web/stage.js` and the scripts it uses) in Go: told what the page is told, it works
  out the same picture, but for the moving background.
- `lyricvideo/` draws that picture (1080p, 30 a second) and encodes it as H.264 with next to no work: what hasn't
  changed is skipped, the rest is sent as it is.
- `lib/` is what we add to [doubletake](https://github.com/omarroth/doubletake) (LGPL-3.0), the library that speaks
  AirPlay. The build script fetches it at a fixed commit and takes out its FairPlay code and its receiving half.

Without FairPlay it works with receivers that pair with a code on their screen and take the pictures under that pairing's
own keys. By the library's account that is the Apple TV HD and 4K, not the 3rd generation and older.

`airplay.json` in the module's folder keeps the pairings, `airplay.log` what happened the last time (no keys in it).
