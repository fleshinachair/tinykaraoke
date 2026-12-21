#!/usr/bin/env bash
# Build and run the host-native tests (no Schwung headers, no device).
#
#   scripts/test.sh                 # zig cc (falls back to cc/gcc/clang)
#   SANITIZE=1 scripts/test.sh      # + ASan/UBSan (needs a Linux/macOS toolchain)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build/tests"
mkdir -p "$OUT"

# Only plugin.c may include the Schwung headers (and tests/device_smoke.c, which plays the host).
SCHWUNG_INC='#[[:space:]]*include[[:space:]]*[<"](audio_fx_api|plugin_api|host_api)'
if grep -rEn "$SCHWUNG_INC" "$ROOT/src/dsp" "$ROOT/tests" | grep -v -E '/src/dsp/plugin.c:|/tests/device_smoke.c:'; then   # device_smoke plays the host
    echo "error: a Schwung header is included outside plugin.c" >&2; exit 1
fi

if [ -n "${CC:-}" ]; then CCMD=($CC)
elif command -v zig >/dev/null; then CCMD=(zig cc)
elif command -v cc >/dev/null; then CCMD=(cc)
else echo "no C compiler found (install zig)" >&2; exit 1; fi

EXTRA=()
[ "${SANITIZE:-0}" = 1 ] && EXTRA+=(-fsanitize=address,undefined -fno-omit-frame-pointer)

INC=(-I"$ROOT/src/dsp" -I"$ROOT/src/tv" -I"$ROOT/src/third_party")
SRC=("$ROOT"/src/dsp/{engine,vocal,limiter,resample,library,decoder,midikar,midisynth,ustar,ustar_cdg,notes,lines,lrc,duel,cdg,speaker,bleed,blend,vocut,keyfind,shift,viz,link}.c "$ROOT"/src/tv/{cher,psola,verb,daft}.c)

LIBS=(-lm -lpthread)
case "$(uname -s)" in MINGW*|MSYS*) LIBS+=(-lws2_32) ;; esac   # link.c's socket

# third-party libraries: their own warnings are not ours
[ "$OUT/third_party.o" -nt "$ROOT/src/third_party/third_party.c" ] && [ "$OUT/third_party.o" -nt "$ROOT/src/third_party/dr_mp3.h" ] && [ "$OUT/third_party.o" -nt "$ROOT/src/third_party/stb_vorbis.c" ] \
  || "${CCMD[@]}" -std=c11 -O2 -w "${EXTRA[@]}" -c "$ROOT/src/third_party/third_party.c" -o "$OUT/third_party.o"

[ "$OUT/third_party_tsf.o" -nt "$ROOT/src/third_party/tsf.h" ] && [ "$OUT/third_party_tsf.o" -nt "$ROOT/src/third_party/third_party_tsf.c" ] \
  || "${CCMD[@]}" -std=c11 -O2 -w "${EXTRA[@]}" -c "$ROOT/src/third_party/third_party_tsf.c" -o "$OUT/third_party_tsf.o"

# ours: strict, and every allocation counted (tests/alloc_hook.h). One object per file, built side by side and
# kept while neither the file, any header nor the flags have changed.
FLAGS=(-std=c11 -O1 -g -Wall -Wextra -Werror -pedantic "${EXTRA[@]}" "${INC[@]}")
OBJ="$OUT/obj"; mkdir -p "$OBJ"
echo "${CCMD[*]} ${FLAGS[*]}" > "$OBJ/flags.new"
cmp -s "$OBJ/flags.new" "$OBJ/flags" || { rm -f "$OBJ"/*.o; cp "$OBJ/flags.new" "$OBJ/flags"; }
NEWEST_H="$(ls -t "$ROOT"/src/dsp/*.h "$ROOT"/src/tv/*.h "$ROOT"/src/third_party/*.h "$ROOT"/tests/*.h 2>/dev/null | head -n 1)"
OBJS=(); PIDS=()
for f in "${SRC[@]}" "$ROOT/tests/test_main.c"; do
    o="$OBJ/$(basename "$f" .c).o"; OBJS+=("$o")
    [ "$o" -nt "$f" ] && [ "$o" -nt "$NEWEST_H" ] && continue
    rm -f "$o"
    HOOK=(-include "$ROOT/tests/alloc_hook.h")
    "${CCMD[@]}" "${FLAGS[@]}" "${HOOK[@]}" -c "$f" -o "$o" & PIDS+=($!)
    [ "${#PIDS[@]}" -ge 6 ] && { wait "${PIDS[0]}"; PIDS=("${PIDS[@]:1}"); }
done
for p in "${PIDS[@]}"; do wait "$p"; done
"${CCMD[@]}" "${EXTRA[@]}" "${OBJS[@]}" "$OUT/third_party.o" "$OUT/third_party_tsf.o" -o "$OUT/test_runner" "${LIBS[@]}"

cd "$ROOT"
# the groups of tests/test_main.c side by side, or just the ones named
GROUPS_=("$@"); [ "${#GROUPS_[@]}" -gt 0 ] || GROUPS_=(dsp engine play notes link songs ustar)
PIDS=(); FAILED=0
for g in "${GROUPS_[@]}"; do "$OUT/test_runner" "$g" > "$OUT/$g.log" 2>&1 & PIDS+=($!); done
for i in "${!PIDS[@]}"; do
    wait "${PIDS[$i]}" || FAILED=1
    echo "== ${GROUPS_[$i]}"; cat "$OUT/${GROUPS_[$i]}.log"
done
[ "$FAILED" = 0 ] || { echo "FAILED (see FAIL above)" >&2; exit 1; }

# the phone queue's service, against a stand-in for the module
GO="${GO:-go}"
command -v "$GO" >/dev/null || { [ -x "/c/Program Files/Go/bin/go.exe" ] && GO="/c/Program Files/Go/bin/go.exe"; }
if command -v "$GO" >/dev/null; then (cd "$ROOT/sidecar" && "$GO" vet . && "$GO" test . > "$OUT/sidecar.log" 2>&1) || { cat "$OUT/sidecar.log"; exit 1; }; echo "sidecar: ok"
else echo "sidecar: SKIPPED (go not found)"; fi

if command -v node >/dev/null && ls "$ROOT"/tests/*.mjs >/dev/null 2>&1; then
    for t in "$ROOT"/tests/*.mjs; do node "$t"; done
fi
