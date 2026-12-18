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

[ "${1:-}" = "--build" ] && bash "$ROOT/scripts/build.sh"
[ -f "$ROOT/build/TinyKaraoke.tar.gz" ] || { echo "no build/TinyKaraoke.tar.gz: run scripts/build.sh" >&2; exit 1; }

ssh "$USER_@$HOST" "set -e
mkdir -p $DEST/songs /tmp/tk_stage
rm -rf /tmp/tk_stage/*
tar -C /tmp/tk_stage -xzf -
for f in tinykaraoke.so module.json ui.js web_ui.html help.json LICENSE CREDITS.txt; do mv -f /tmp/tk_stage/tinykaraoke/\$f $DEST/\$f; done
[ -f $DEST/songs/README.txt ] || mv -f /tmp/tk_stage/tinykaraoke/songs/README.txt $DEST/songs/README.txt
chmod 755 $DEST/tinykaraoke.so
rm -rf /tmp/tk_stage
echo installed to $DEST" < "$ROOT/build/TinyKaraoke.tar.gz"
echo "Restart Schwung the first time (new module): ssh $USER_@$HOST 'nohup /data/UserData/schwung/restart-move.sh >/dev/null 2>&1 &'"
