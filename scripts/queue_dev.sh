#!/usr/bin/env bash
# Try the phone queue on this computer: the sidecar, and the real engine standing in for the Move
# (tests/queue_host.c: real time, no sound). Then open http://localhost:8088, /host and /lyrics.
#
#   scripts/queue_dev.sh [songs folder]      default: testdata, else the test fixtures
#
# Ctrl+C stops both. The PIN is printed, and kept in build/queue_dev/queue.json.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
GO="${GO:-go}"
command -v "$GO" >/dev/null || { [ -x "/c/Program Files/Go/bin/go.exe" ] && GO="/c/Program Files/Go/bin/go.exe"; }
DEV="$ROOT/build/queue_dev"
SONGS="${1:-$ROOT/testdata}"
[ -d "$SONGS" ] || SONGS="$ROOT/tests/fixtures/songs"
mkdir -p "$DEV/songs"
{ bash "$ROOT/scripts/get_soundfont.sh" && cp -u "$ROOT/build/soundfont/FluidR3Mono_GM.sf3" "$DEV/"; } || echo "no soundfont: MIDI songs won't play"
LIBS=(-lm -lpthread); EXE=""
case "$(uname -s)" in MINGW*|MSYS*) LIBS+=(-lws2_32); EXE=.exe ;; esac

(cd "$ROOT/sidecar" && "$GO" build -o "$DEV/tinykaraoke-queue$EXE" .) & B1=$!
"${ZIG:-zig}" cc -O2 -std=c11 -w -I"$ROOT/src/dsp" -I"$ROOT/src/tv" -I"$ROOT/src/third_party" \
    "$ROOT"/src/dsp/{engine,vocal,limiter,resample,library,decoder,midikar,midisynth,ustar,ustar_cdg,notes,lines,lrc,duel,cdg,speaker,bleed,blend,vocut,keyfind,shift,viz,link}.c \
    "$ROOT"/src/tv/{cher,psola,verb,daft}.c "$ROOT"/src/third_party/{third_party,third_party_tsf}.c "$ROOT/tests/queue_host.c" \
    -o "$DEV/queue_host$EXE" "${LIBS[@]}" & B2=$!
wait "$B1"; wait "$B2"
[ "${BUILD_ONLY:-}" = 1 ] && exit 0

cd "$DEV"                                  # relative paths: short enough for a socket, and the same to both programs
export TINYKARAOKE_SOCK="./tk.sock" TK_QUEUE_FILE="./saved_queue.json" TK_QUEUE_DIR="."
"./tinykaraoke-queue$EXE" & A=$!
"./queue_host$EXE" . "$SONGS" & H=$!
trap 'kill "$A" "$H" 2>/dev/null || true' EXIT INT TERM
sleep 1
echo "PIN: $(sed -n 's/.*"pin": "\([0-9]*\)".*/\1/p' queue.json)   http://localhost:${TK_QUEUE_PORT:-8088}  /host  /lyrics"
wait "$A"
