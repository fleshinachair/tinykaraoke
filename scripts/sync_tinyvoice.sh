#!/usr/bin/env bash
# Copy the TinyVoice DSP files TinyKaraoke reuses into src/tv/, unmodified,
# and record which TinyVoice commit they came from (src/tv/VENDOR.txt).
#
#   scripts/sync_tinyvoice.sh            # from ../TinyVoice
#   TINYVOICE=/path/to/TinyVoice scripts/sync_tinyvoice.sh
#
# src/tv/dsp.h is ours, not TinyVoice's: cher.c only needs the vt_scale enum
# from TinyVoice's dsp.h, so a two-line stand-in keeps the rest of it out.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TV="${TINYVOICE:-$ROOT/../TinyVoice}"
FILES="cher.c cher.h psola.c psola.h verb.c verb.h vt_floor.h daft.c daft.h"
[ -d "$TV/src/dsp" ] || { echo "TinyVoice not found at $TV (set TINYVOICE=...)" >&2; exit 1; }
mkdir -p "$ROOT/src/tv"
for f in $FILES; do cp "$TV/src/dsp/$f" "$ROOT/src/tv/$f"; done
# the scale enum must match TinyVoice's, value for value
grep -q 'typedef enum { VT_SCALE_CHROMATIC = 0, VT_SCALE_MAJOR, VT_SCALE_MINOR, VT_SCALE_PENTATONIC, VT_SCALE_DORIAN } vt_scale;' "$TV/src/dsp/dsp.h" \
  || { echo "error: TinyVoice's vt_scale enum changed; update src/tv/dsp.h" >&2; exit 1; }
REV="$(git -C "$TV" log -1 --format='%h %ad' --date=short 2>/dev/null || echo unknown)"
DIRTY="$(git -C "$TV" status --porcelain -- $(printf 'src/dsp/%s ' $FILES) 2>/dev/null | wc -l | tr -d ' ')"
{
  echo "Vendored from TinyVoice (GPL-3.0-only, (c) Mathew Taylor), unmodified."
  echo "commit: $REV$([ "$DIRTY" != 0 ] && echo " + local changes")"
  echo "files:  $FILES"
  echo "Re-run scripts/sync_tinyvoice.sh to update. Do not edit these files here."
} > "$ROOT/src/tv/VENDOR.txt"
cat "$ROOT/src/tv/VENDOR.txt"
