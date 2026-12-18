#!/usr/bin/env bash
# Cross-compile TinyKaraoke for Move (aarch64 Linux, glibc 2.35) with zig cc and package it.
#
#   scripts/build.sh     -> build/tinykaraoke/ + build/TinyKaraoke.tar.gz
#
# Env overrides: ZIG, TARGET, OPT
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
    "$ROOT"/src/dsp/{plugin,engine,vocal,limiter,resample,library,decoder,midikar,midisynth,ustar,ustar_cdg,cdg,speaker,blend,keyfind,shift}.c "$ROOT"/src/tv/{cher,psola,verb,daft}.c \
    "$OBJ/third_party.o" "$OBJ/third_party_tsf.o" \
    -o "$OUT/$MODULE_ID.so" -lm -lpthread
chmod 755 "$OUT/$MODULE_ID.so"

cp "$ROOT/module.json" "$OUT/module.json"
cp "$ROOT/src/ui/ui.js" "$OUT/ui.js"
cp "$ROOT/src/ui/web_ui.html" "$OUT/web_ui.html"
cp "$ROOT/src/help.json" "$OUT/help.json"
cp "$ROOT/LICENSE" "$OUT/LICENSE"
cp "$ROOT/CREDITS.md" "$OUT/CREDITS.txt"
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
tar -C "$ROOT/build" -czf "$ROOT/build/TinyKaraoke.tar.gz" "$MODULE_ID"
echo "built $OUT/$MODULE_ID.so ($TARGET)"
echo "package build/TinyKaraoke.tar.gz"
