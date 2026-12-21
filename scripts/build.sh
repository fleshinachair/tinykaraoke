#!/usr/bin/env bash
# Cross-compile TinyKaraoke for Move (aarch64 Linux, glibc 2.35) with zig cc and package it.
#
#   scripts/build.sh     -> build/tinykaraoke/ + build/TinyKaraoke.tar.gz
#
# Needs zig, and Go for the phone queue's service (sidecar/) and the AirPlay part (airplay/, which fetches its library
# from GitHub the first time, as the soundfont is).
# Env overrides: ZIG, GO, TARGET, OPT
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ZIG="${ZIG:-zig}"
# dlopen()ed into a glibc process (Move ships glibc 2.35): target glibc, not musl.
TARGET="${TARGET:-aarch64-linux-gnu.2.35}"
OPT="${OPT:--O2}"
MODULE_ID=tinykaraoke
OUT="$ROOT/build/$MODULE_ID"
OBJ="$ROOT/build/obj"

command -v "$ZIG" >/dev/null || { echo "zig not found (https://ziglang.org/download/)" >&2; exit 1; }
GO="${GO:-go}"
command -v "$GO" >/dev/null || { [ -x "/c/Program Files/Go/bin/go.exe" ] && GO="/c/Program Files/Go/bin/go.exe"; }
command -v "$GO" >/dev/null || { echo "go not found (https://go.dev/dl/)" >&2; exit 1; }
[ -f "$ROOT/LICENSE" ] || { echo "error: LICENSE is missing (the archive carries the GPL-3.0 text)" >&2; exit 1; }

rm -rf "$OUT"
mkdir -p "$OUT" "$OBJ"

# No -ffast-math: it can pull in libmvec, which the device lacks.
# Third-party single-file libraries: built once, their warnings are not ours.
"$ZIG" cc -target "$TARGET" $OPT -fPIC -fvisibility=hidden -std=c11 -w \
    -c "$ROOT/src/third_party/third_party.c" -o "$OBJ/third_party.o"
"$ZIG" cc -target "$TARGET" $OPT -fPIC -fvisibility=hidden -std=c11 -w \
    -c "$ROOT/src/third_party/third_party_tsf.c" -o "$OBJ/third_party_tsf.o"

"$ZIG" cc -target "$TARGET" $OPT -shared -fPIC -fvisibility=hidden \
    -std=c11 -Wall -Wextra -Werror -pedantic \
    -I"$ROOT/src/host" -I"$ROOT/src/dsp" -I"$ROOT/src/tv" -I"$ROOT/src/third_party" \
    "$ROOT"/src/dsp/{plugin,engine,vocal,limiter,resample,library,decoder,midikar,midisynth,ustar,ustar_cdg,notes,lines,lrc,duel,cdg,speaker,bleed,blend,vocut,keyfind,shift,viz,link}.c "$ROOT"/src/tv/{cher,psola,verb,daft}.c \
    "$OBJ/third_party.o" "$OBJ/third_party_tsf.o" \
    -o "$OUT/$MODULE_ID.so" -lm -lpthread
chmod 755 "$OUT/$MODULE_ID.so"

# The phone queue: one static file, the pages inside it. module.json names it as the module's service.
(cd "$ROOT/sidecar" && CGO_ENABLED=0 GOOS=linux GOARCH=arm64 "$GO" build -trimpath -ldflags "-s -w" -o "$OUT/tinykaraoke-queue" .)
chmod 755 "$OUT/tinykaraoke-queue"
[ "$(head -c 20 "$OUT/tinykaraoke-queue" | od -An -tx1 -j18 -N2 | tr -d ' ')" = b700 ] || { echo "error: tinykaraoke-queue is not an arm64 program" >&2; exit 1; }
grep -q '"exec": "tinykaraoke-queue"' "$ROOT/module.json" || { echo "error: module.json doesn't name the service" >&2; exit 1; }

# The lyrics on an Apple TV: a program of its own, which the service runs while it is cast to.
bash "$ROOT/scripts/build_airplay.sh"
cp "$ROOT/build/airplay/tinykaraoke-airplay" "$ROOT/build/airplay/LICENSE-AIRPLAY.txt" "$OUT/"
chmod 755 "$OUT/tinykaraoke-airplay"

# The soundfont MIDI karaoke plays through when the user has put none of their own there.
bash "$ROOT/scripts/get_soundfont.sh"
cp "$ROOT/build/soundfont/FluidR3Mono_GM.sf3" "$ROOT/build/soundfont/LICENSE-SOUNDFONT.txt" "$OUT/"

cp "$ROOT/module.json" "$OUT/module.json"
cp "$ROOT/src/ui/ui.js" "$OUT/ui.js"
cp "$ROOT/src/ui/web_ui.html" "$OUT/web_ui.html"
cp "$ROOT/src/help.json" "$OUT/help.json"
cp "$ROOT/LICENSE" "$OUT/LICENSE"
cp "$ROOT/CREDITS.md" "$OUT/CREDITS.txt"
cat "$ROOT/sidecar/LICENSE-GO.txt" >> "$OUT/CREDITS.txt"
mkdir -p "$OUT/songs"
cp "$ROOT/songs-README.txt" "$OUT/songs/README.txt"

# The overtake loader dlsym()s the v2 generator entry point.
grep -aq move_plugin_init_v2 "$OUT/$MODULE_ID.so" || { echo "error: move_plugin_init_v2 not exported" >&2; exit 1; }
NM=""; for c in llvm-nm nm; do command -v "$c" >/dev/null && { NM="$c"; break; }; done
if [ -n "$NM" ]; then
    "$NM" -D "$OUT/$MODULE_ID.so" | grep -q " T move_plugin_init_v2$" || { echo "error: move_plugin_init_v2 is not a defined export" >&2; exit 1; }
    if "$NM" -D "$OUT/$MODULE_ID.so" | grep -q libmvec; then echo "error: links libmvec" >&2; exit 1; fi
fi

# Archive: the folder inside is the module id (the host needs folder == id).
# The programs go in last with their execute bit, which a build on Windows can't see.
PROGRAMS=("$MODULE_ID"/{tinykaraoke.so,tinykaraoke-queue,tinykaraoke-airplay})
TAR="$ROOT/build/TinyKaraoke.tar"
rm -f "$TAR"
tar -C "$ROOT/build" -cf "$TAR" "${PROGRAMS[@]/#/--exclude=}" "$MODULE_ID"
tar -C "$ROOT/build" -rf "$TAR" --mode=755 "${PROGRAMS[@]}"
gzip -nf "$TAR"
echo "built $OUT/$MODULE_ID.so ($TARGET)"
echo "package build/TinyKaraoke.tar.gz"
