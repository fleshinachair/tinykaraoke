#!/usr/bin/env bash
# The AirPlay part (airplay/): tinykaraoke-airplay, the lyrics on an Apple TV.
#
#   scripts/build_airplay.sh           -> build/airplay/{tinykaraoke-airplay,LICENSE-AIRPLAY.txt} for the Move
#   scripts/build_airplay.sh host      -> build/airplay/tinykaraoke-airplay[.exe] for this computer, after its tests
#   scripts/build_airplay.sh source    -> build/TinyKaraoke-airplay-source.tar.gz, all of its source (for a release)
#
# It is built around doubletake (LGPL-3.0), fetched here at a fixed commit. Its FairPlay code and its receiving half
# are removed first, so neither is in the program; airplay/lib/ holds what we add to the library.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REPO=https://github.com/omarroth/doubletake.git
COMMIT=3c768321b21e56b6a2581a498f1be56a98670e4d
LIB="$ROOT/build/airplay-lib"      # the library as it is upstream
SRC="$ROOT/build/airplay-src"      # what is built
OUT="$ROOT/build/airplay"

GO="${GO:-go}"
command -v "$GO" >/dev/null || { [ -x "/c/Program Files/Go/bin/go.exe" ] && GO="/c/Program Files/Go/bin/go.exe"; }
command -v "$GO" >/dev/null || { echo "go not found (https://go.dev/dl/)" >&2; exit 1; }

if [ "$(git -C "$LIB" rev-parse HEAD 2>/dev/null)" != "$COMMIT" ] || [ "$(git -C "$LIB" rev-parse --show-toplevel)" = "$(git -C "$ROOT" rev-parse --show-toplevel)" ]; then
    rm -rf "$LIB"; mkdir -p "$LIB"
    git -C "$LIB" init -q
    git -C "$LIB" config core.autocrlf false
    git -C "$LIB" fetch -q --depth 1 "$REPO" "$COMMIT"      # the full hash: git checks what it gets against it
    git -C "$LIB" checkout -q FETCH_HEAD
fi

rm -rf "$SRC"; mkdir -p "$SRC/internal" "$SRC/cmd/tinykaraoke-airplay" "$OUT"
cp -r "$LIB/internal/airplay" "$SRC/internal/airplay"
cp "$LIB/LICENSE" "$LIB/COPYING.GPL" "$SRC/"
cp "$LIB/README.md" "$SRC/README-doubletake.md"
cp "$ROOT/LICENSE" "$SRC/LICENSE-TinyKaraoke"
(
    cd "$SRC/internal/airplay"
    rm -f ./*_test.go
    rm -f fairplay.go fairplay_*.go fpsap.go fpsap_*.go
    rm -f receiver_{server,media,pairing,raop,fairplay}.go receiver_playback*.go receiver_decoder*.go receiver_eld*.go replay.go
)
cp "$ROOT"/airplay/lib/*.go "$SRC/internal/airplay/"
cp -r "$ROOT/airplay/lyricvideo" "$SRC/internal/lyricvideo"
cp "$ROOT"/airplay/*.go "$SRC/cmd/tinykaraoke-airplay/"
cp "$ROOT/airplay/go.mod" "$ROOT/airplay/go.sum" "$ROOT/airplay/README.md" "$SRC/"

if ls "$SRC"/internal/airplay/*fpsap* "$SRC"/internal/airplay/fairplay* >/dev/null 2>&1 || grep -rnE 'func [^{]*(fpsap|fpSAP|FPSAP|fairPlay(Sap|SAP|Decrypt|Message|MD5))|"FPLY' "$SRC/internal" --include='*.go'; then
    echo "error: FairPlay code is left in the library" >&2; exit 1
fi

export CGO_ENABLED=0
build() {
    (cd "$SRC" && "$GO" build -tags no_gstreamer -trimpath -ldflags "-s -w" -o "$1" ./cmd/tinykaraoke-airplay)
    if grep -aqE 'FPLY|fpsap' "$1"; then echo "error: FairPlay code is left in $1" >&2; exit 1; fi
}

case "${1:-move}" in
host)
    (cd "$SRC" && "$GO" vet ./cmd/... ./internal/lyricvideo && "$GO" test ./cmd/... ./internal/lyricvideo)
    case "$(uname -s)" in MINGW*|MSYS*) build "$OUT/tinykaraoke-airplay.exe" ;; *) build "$OUT/tinykaraoke-airplay" ;; esac ;;
source)
    (cd "$SRC" && "$GO" mod vendor)
    tar -C "$ROOT/build" -czf "$ROOT/build/TinyKaraoke-airplay-source.tar.gz" airplay-src
    rm -rf "$SRC/vendor"
    echo "source build/TinyKaraoke-airplay-source.tar.gz" ;;
move)
    export GOOS=linux GOARCH=arm64
    build "$OUT/tinykaraoke-airplay"
    # the licence of everything inside, from where each was downloaded
    {
        echo "----"
        echo "tinykaraoke-airplay (c) 2026 Mathew Taylor, GPL-3.0-only (see LICENSE). It contains:"
        echo; echo "---- doubletake ($REPO, commit $COMMIT), LGPL-3.0, changed by TinyKaraoke:"
        echo "its FairPlay code and its receiving half removed, airplay/lib/ of TinyKaraoke added. The whole source is"
        echo "TinyKaraoke-airplay-source.tar.gz on TinyKaraoke's releases page."
        echo; cat "$SRC/LICENSE"
        "$GO" version -m "$OUT/tinykaraoke-airplay" | awk '$1=="dep"{d=$2"@"$3} $1=="=>"{d=$2"@"$3} {if(p!=""&&$1!="=>")print p; p=($1=="dep"||$1=="=>")?d:""} END{if(p!="")print p}' | tr -d '\r' | while read -r m; do
            dir="$(cd "$SRC" && "$GO" mod download -json "$m" | sed -n 's/^.*"Dir": "\(.*\)",\{0,1\}\r\{0,1\}$/\1/p' | sed 's/\\\\/\//g')"
            f="$(ls "$dir"/LICEN[SC]E* "$dir"/COPYING* 2>/dev/null | head -n 1 || true)"
            [ -n "$f" ] || { echo "error: no licence found for $m" >&2; exit 1; }
            echo; echo "---- $m"; echo; cat "$f"
        done
    } > "$OUT/LICENSE-AIRPLAY.txt" ;;
*) echo "usage: scripts/build_airplay.sh [host|source]" >&2; exit 1 ;;
esac
