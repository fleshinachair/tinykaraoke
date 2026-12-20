#!/usr/bin/env bash
# The soundfont in the package: FluidR3Mono_GM.sf3 (MIT), from MuseScore 2.1's repository, 14.6 MB. Kept out of this one.
#
#   scripts/get_soundfont.sh     -> build/soundfont/{FluidR3Mono_GM.sf3,LICENSE-SOUNDFONT.txt}, fetched once
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build/soundfont"
FROM=https://raw.githubusercontent.com/musescore/MuseScore/871c8ce2002e8b3c198f532fdb4fbcce7914f951/share/sound

get() {                                    # name there, name here, sha256
    local f="$OUT/$2"
    [ -f "$f" ] && echo "$3 *$f" | sha256sum -c --status && return
    echo "fetching $1"
    curl -fsSL --retry 3 -o "$f.part" "$FROM/$1"
    echo "$3 *$f.part" | sha256sum -c --status || { rm -f "$f.part"; echo "error: $1 is not the file it should be" >&2; exit 1; }
    mv -f "$f.part" "$f"
}
mkdir -p "$OUT"
get FluidR3Mono_GM.sf3 FluidR3Mono_GM.sf3 cfcd66d89e8386823400eca64934b14fbea7bf48ba1f00d21189af1262794ec2
get FluidR3Mono_License.md FluidR3Mono_License.md 09926f9451f751408abd65162c99343f840234d2a708584808fd46427633063f
LC_ALL=C sed 's/\xa9/(c)/g' "$OUT/FluidR3Mono_License.md" > "$OUT/LICENSE-SOUNDFONT.txt"     # it is in Latin-1
