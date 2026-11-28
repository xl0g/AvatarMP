#!/usr/bin/env bash
# Usage: tools/live/console.sh [-t seconds] [command...]     (no command: read them from stdin)
# Sends commands to the running game's live console (code/client/src/core/live_console.h) and prints
# what they wrote to AvatarMP/console.log once they all ran (or after the timeout, default 30 s).
#   tools/live/console.sh help
#   tools/live/console.sh 'chars' 's block c0 11' 'p [local+0x7A8]'
#   tools/live/console.sh < my_test.txt
#   tools/live/console.sh < tools/live/human.txt    (play as the retargeted human, docs/re/play_as_human.md 11)
# A line starting with "s " runs on the game's server thread. "clear" empties the queue.
set -euo pipefail
prefix=${AVATARMP_PREFIX:-$HOME/Games/Heroic/Prefixes/default/Title}
game=${AVATARMP_GAME_DIR:-$prefix/drive_c/Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games/AFOP}
dir="$game/AvatarMP"
timeout=30
if [[ ${1:-} == -t ]]; then
    timeout=$2
    shift 2
fi
[[ -d "$dir" ]] || { echo "no $dir" >&2; exit 1; }
mkdir -p "$dir/console/in"
log="$dir/console.log"
from=$(stat -c %s "$log" 2>/dev/null || echo 0)
id="$(date +%s%N)-$$"
tmp="$dir/console/in/$id.tmp"
{
    if (( $# )); then printf '%s\n' "$@"; else cat; fi
    printf '#done %s\n' "$id"
} > "$tmp"
mv "$tmp" "$dir/console/in/$id.cmd"

end=$((SECONDS + timeout))
while (( SECONDS < end )); do
    if [[ -f "$log" ]] && tail -c +"$((from + 1))" "$log" | grep -aq "#done $id"; then
        tail -c +"$((from + 1))" "$log" | grep -av "#done "
        exit 0
    fi
    sleep 0.2
done
[[ -f "$log" ]] && tail -c +"$((from + 1))" "$log"
[[ -f "$dir/console/in/$id.cmd" ]] && echo "(not picked up: is the game running with this build?)" >&2 || echo "(timed out after ${timeout}s; still queued or running)" >&2
exit 1
