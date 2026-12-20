#!/usr/bin/env bash
# Sideload TinyKaraoke to a Move over SSH, keeping the songs already on it.
#
#   scripts/install.sh [--build]       MOVE_HOST (move.local), MOVE_USER (ableton)
#
# Files are staged next to the module and moved into place, so the loaded .so
# is replaced rather than overwritten under the running process. songs/ is
# never touched.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
HOST="${MOVE_HOST:-move.local}"
USER_="${MOVE_USER:-ableton}"
DEST=/data/UserData/schwung/modules/overtake/tinykaraoke
STAGE=$DEST/.stage                          # not /tmp: that is the system disk, with about 10 MB free

[ "${1:-}" = "--build" ] && bash "$ROOT/scripts/build.sh"
[ -f "$ROOT/build/TinyKaraoke.tar.gz" ] || { echo "no build/TinyKaraoke.tar.gz: run scripts/build.sh" >&2; exit 1; }

ssh "$USER_@$HOST" "set -e
mkdir -p $DEST/songs $STAGE
rm -rf $STAGE/*
tar -C $STAGE -xzf -
for f in tinykaraoke.so tinykaraoke-queue tinykaraoke-airplay module.json ui.js web_ui.html help.json LICENSE CREDITS.txt LICENSE-AIRPLAY.txt FluidR3Mono_GM.sf3 LICENSE-SOUNDFONT.txt; do mv -f $STAGE/tinykaraoke/\$f $DEST/\$f; done
[ -f $DEST/songs/README.txt ] || mv -f $STAGE/tinykaraoke/songs/README.txt $DEST/songs/README.txt
chmod 755 $DEST/tinykaraoke.so $DEST/tinykaraoke-queue $DEST/tinykaraoke-airplay
rm -rf $STAGE
echo installed to $DEST
# the phone queue runs as a Schwung service (1.10 or newer); a module copied in has to be switched on once
for a in enable restart; do
  wget -q -O /dev/null --post-data='' http://127.0.0.1:7700/api/services/tinykaraoke/\$a || { echo 'phone queue not started (needs Schwung 1.10)'; break; }
done" < "$ROOT/build/TinyKaraoke.tar.gz"
echo "Restart Schwung the first time (new module): ssh $USER_@$HOST 'nohup /data/UserData/schwung/restart-move.sh >/dev/null 2>&1 &'"
