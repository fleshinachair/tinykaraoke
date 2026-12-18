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
SRC=("$ROOT"/src/dsp/{engine,vocal,limiter,resample,library,decoder,midikar,midisynth,ustar,ustar_cdg,cdg,speaker,blend,keyfind,shift}.c "$ROOT"/src/tv/{cher,psola,verb,daft}.c)

# third-party libraries: their own warnings are not ours
[ "$OUT/third_party.o" -nt "$ROOT/src/third_party/third_party.c" ] && [ "$OUT/third_party.o" -nt "$ROOT/src/third_party/dr_mp3.h" ] && [ "$OUT/third_party.o" -nt "$ROOT/src/third_party/stb_vorbis.c" ] \
  || "${CCMD[@]}" -std=c11 -O2 -w "${EXTRA[@]}" -c "$ROOT/src/third_party/third_party.c" -o "$OUT/third_party.o"

[ "$OUT/third_party_tsf.o" -nt "$ROOT/src/third_party/tsf.h" ] && [ "$OUT/third_party_tsf.o" -nt "$ROOT/src/third_party/third_party_tsf.c" ] \
  || "${CCMD[@]}" -std=c11 -O2 -w "${EXTRA[@]}" -c "$ROOT/src/third_party/third_party_tsf.c" -o "$OUT/third_party_tsf.o"

# ours: strict, and every allocation counted (tests/alloc_hook.h)
"${CCMD[@]}" -std=c11 -O1 -g -Wall -Wextra -Werror -pedantic "${EXTRA[@]}" "${INC[@]}" \
    -include "$ROOT/tests/alloc_hook.h" "${SRC[@]}" \
    -x c "$ROOT/tests/test_main.c" -x none "$OUT/third_party.o" "$OUT/third_party_tsf.o" -o "$OUT/test_runner" -lm -lpthread

cd "$ROOT"
"$OUT/test_runner"

if command -v node >/dev/null && ls "$ROOT"/tests/*.mjs >/dev/null 2>&1; then
    for t in "$ROOT"/tests/*.mjs; do node "$t"; done
fi
