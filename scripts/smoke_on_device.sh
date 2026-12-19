#!/usr/bin/env bash
# Run the installed tinykaraoke.so on the Move, outside Schwung, through the real ABI
# (tests/device_smoke.c): scan, load each song, render 8 s of each in real time, time it.
#   MOVE_HOST (move.local), MOVE_USER (ableton), TK_KEY (semitones), TK_SONGS (only the first so many),
#   TINYKARAOKE_SOCK (a path that isn't there: without the phone queue)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
HOST="${MOVE_HOST:-move.local}"; USER_="${MOVE_USER:-ableton}"
mkdir -p "$ROOT/build"
zig cc -target aarch64-linux-gnu.2.35 -O2 -std=c11 -Wall -Wextra -Werror -I"$ROOT/src/host" \
    "$ROOT/tests/device_smoke.c" -o "$ROOT/build/tk_smoke" -ldl -lm
ssh "$USER_@$HOST" "cat > /tmp/tk_smoke && chmod 755 /tmp/tk_smoke && TK_KEY=${TK_KEY:-} TK_SONGS=${TK_SONGS:-} TINYKARAOKE_SOCK=${TINYKARAOKE_SOCK:-/tmp/tinykaraoke.sock} /tmp/tk_smoke; rc=\$?; rm -f /tmp/tk_smoke; exit \$rc" < "$ROOT/build/tk_smoke"
