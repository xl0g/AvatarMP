#!/usr/bin/env bash
# Usage: scripts/test_session.sh [--now] [phase...]
# One game launch tests every remote-player feature, with no one at the keyboard: waits until the
# game is in the world (trace.log), drives the server's test endpoint through the phases below,
# then prints the observer-side checks (AvatarMP/checks.log, core/checks.h) per phase.
#
# --now          do not wait for a new game start (the game is already in the world)
# phase...       run only these phases (default: all, in order)
#
# AVATARMP_GAME_DIR  the folder holding afop.exe (as scripts/deploy_game.sh)
# AVATARMP_API       the server's HTTP API (default http://127.0.0.1:27015)
# AVATARMP_NICK      the nickname replays are placed beside (default Player)
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
prefix=${AVATARMP_PREFIX:-$HOME/Games/Heroic/Prefixes/default/Title}
game=${AVATARMP_GAME_DIR:-$prefix/drive_c/Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games/AFOP}
api=${AVATARMP_API:-http://127.0.0.1:27015}
nick=${AVATARMP_NICK:-Player}
trace="$game/AvatarMP/trace.log"
checks="$game/AvatarMP/checks.log"
recordings="$repo/builds/linux/bin/recordings"
results="$repo/builds/test-sessions/$(date +%Y%m%d-%H%M%S)"

wait_now=0
phases=()
for arg in "$@"; do
    case "$arg" in
        --now) wait_now=1 ;;
        -h|--help) sed -n 2,13p "$0"; exit 0 ;;
        *) phases+=("$arg") ;;
    esac
done

# Looks for the bot (item GUIDs as item_catalog.txt prints them).
look_a=(9E5631E95FAE5FFD00000EC024907071 1F5D8B0A6388E4AF000141A4B03CEACB 9E5631E95FB2374800000ECD6DAF0B39 9E5631E9619BBD85000042A87CCC2336
    46519E04621F91FA0000F4EF8A3CDAD8 46519E04621F837E0000F2F0FE839FB2 657E59926336F58500025177F3CD9E0E 657E59926336F44800025157E6B412A0 5958060560DB21370000834CD6F1D626
    657E599263317CE7000200B6864EB245)
look_b=(9E5631E9619BBAD1000041E01017166F 9E5631E9619BBA3D000041C8A4231218 1F5D8B0A6388E526000141B64C78BB44 83ED36DA647DDE160000A4E653EE9332
    6863E08266ACC2B800017F48CF2E0199 657E5992633419D40001A10E8C4BC9BA 657E59926336F5620002516BC692E185 6863E08264887AEA0000B9C1F4F6C4D6 9E5631E960DD86150017A3B48737BDEA
    46519E04621F84730000F353DA753C83 657E59926331C83A0003657E50C912BD)
# Look B without its outfit pieces for legs and waist (pants): taken off, not left drawn.
look_c=(9E5631E9619BBAD1000041E01017166F 9E5631E9619BBA3D000041C8A4231218 1F5D8B0A6388E526000141B64C78BB44 83ED36DA647DDE160000A4E653EE9332
    6863E08266ACC2B800017F48CF2E0199 657E59926336F5620002516BC692E185 6863E08264887AEA0000B9C1F4F6C4D6 9E5631E960DD86150017A3B48737BDEA
    46519E04621F84730000F353DA753C83)

say() { printf '%s %s\n' "$(date +%T)" "$*"; }
send() {
    local reply
    reply=$(curl -s --max-time 5 -X POST --data "$1" "$api/avatarmp/test") || { say "server unreachable at $api"; exit 1; }
    [[ "$reply" == ok* ]] || say "server answered '$reply' to '$1'"
}
hold() { sleep "$1"; }

[[ -f "$trace" ]] || { echo "no trace.log in $game/AvatarMP" >&2; exit 1; }
curl -s --max-time 5 -o /dev/null "$api/" || { echo "the server does not answer at $api (scripts/run_server.sh)" >&2; exit 1; }

# 1. The game in the world: a client start then the item catalog (written once the world is up), in
# what the trace gained since this script began; with --now, after the latest start in the file.
from=$(stat -c %s "$trace")
(( wait_now )) && from=0 && say "checking the game is in the world" || say "waiting for the game to start and enter the world..."
until tail -c +"$((from + 1))" "$trace" | python3 -I -c '
import sys
lines = sys.stdin.buffer.read().decode("utf-8", "replace").splitlines()
start = max((i for i, l in enumerate(lines) if "Framework client started" in l), default=-1)
sys.exit(0 if start >= 0 and any("look: catalog of" in l for l in lines[start:]) else 1)'
do
    (( wait_now )) && { echo "the game is not in the world" >&2; exit 1; }
    sleep 3
done
say "game in the world; settling 10 s"
sleep 10

mkdir -p "$results" "$recordings"
cp -f "$repo/tests/recordings/ride_direhorse.rec" "$recordings/scenario_ride.rec"
cp -f "$repo/tests/recordings/ride_ikran.rec" "$recordings/scenario_ikran.rec"
marks="$results/phases.tsv"
calltrace_cmd="$game/AvatarMP/calltrace.cmd"
: > "$marks"
checks_from=$(stat -c %s "$checks" 2>/dev/null || echo 0)
calltrace_from=$(stat -c %s "$game/AvatarMP/calltrace.log" 2>/dev/null || echo 0)

run_phase() {
    local name=$1
    if (( ${#phases[@]} )) && [[ ! " ${phases[*]} " == *" $name "* ]]; then
        return
    fi
    local begin
    begin=$(date +%T)
    say "phase $name"
    "phase_$name"
    printf '%s\t%s\t%s\n' "$name" "$begin" "$(date +%T)" >> "$marks"
}

phase_spawn() { send "rec stop"; send "bot off"; hold 3; send "items ${look_a[*]}"; send "bot stand"; hold 20; }
phase_gender_female() { send "bot look female"; hold 15; }
phase_gender_male() { send "bot look male"; hold 15; }
phase_items() {
    printf 'start looks\n' > "$calltrace_cmd"; hold 2
    send "items ${look_b[*]}"; hold 15
    printf 'stop\n' > "$calltrace_cmd"
}
phase_outfit_remove() { send "items ${look_c[*]}"; hold 15; }
phase_respawn() { send "bot off"; hold 6; send "items ${look_a[*]}"; send "bot stand"; hold 20; }
# The ride is also call-traced (core/call_trace.h, set tools/re/trace_sets/riding.txt): the riding path
# as this client's game runs it for the replayed rider's replica.
phase_ride() {
    send "bot off"; hold 3
    printf 'start riding\n' > "$calltrace_cmd"; hold 2
    send "rec play scenario_ride.rec $nick here"; hold 48
    printf 'stop\n' > "$calltrace_cmd"
    send "rec stop"; hold 4
}

# The same ride with our animation copies off (mount and rider): A/B of who should animate a native
# rider (core/test_switches.h).
switches="$game/AvatarMP/switches.txt"
rm -f "$switches"
phase_ride_nocopy() {
    printf 'mount_anim_copy 0\nrider_anim_copy 0\n' > "$switches"; hold 2
    send "bot off"; hold 2
    send "rec play scenario_ride.rec $nick here"; hold 48
    send "rec stop"; hold 4
    rm -f "$switches"
}

# The ikran: take-off, flight, landing (native flying: banshee mount config, flying block).
phase_ikran() { send "bot off"; hold 2; send "rec play scenario_ikran.rec $nick here"; hold 34; send "rec stop"; hold 4; }

for phase in spawn gender_female gender_male items outfit_remove respawn ride ride_nocopy ikran; do
    run_phase "$phase"
done
send "bot off"
send "rec stop"
sleep 6 # the last 5 s window of checks

# The call trace of this session (its part of calltrace.log).
[[ -f "$game/AvatarMP/calltrace.log" ]] && tail -c +"$((calltrace_from + 1))" "$game/AvatarMP/calltrace.log" > "$results/calltrace.log"

# 2. The table: each phase's checks (lines of checks.log written during it), summed.
tail -c +"$((checks_from + 1))" "$checks" > "$results/checks.log" 2>/dev/null || true
python3 -I - "$results/checks.log" "$marks" <<'PY' | tee "$results/summary.txt"
import re, sys
from collections import OrderedDict
lines = open(sys.argv[1], encoding='utf-8', errors='replace').read().splitlines()
phases = [l.split('\t') for l in open(sys.argv[2]).read().splitlines() if l]
pat = re.compile(r'^\[(\d\d:\d\d:\d\d)\.\d+\] (\S+) (?:PASS (\d+)(?: FAIL (\d+) \(worst: (.*)\))?|(\d+))$')
def secs(t):
    h, m, s = map(int, t.split(':')); return h * 3600 + m * 60 + s
rows = []
for name, begin, end in phases:
    b, e = secs(begin), secs(end) + 5
    agg = OrderedDict()
    for l in lines:
        m = pat.match(l)
        if not m or not (b <= secs(m.group(1)) <= e):
            continue
        check = m.group(2)
        a = agg.setdefault(check, [0, 0, ''])
        if check == 'exceptions':
            a[0] += int(m.group(6) or 0)
            continue
        a[0] += int(m.group(3) or 0)
        a[1] += int(m.group(4) or 0)
        if m.group(5):
            a[2] = m.group(5)
    rows.append((name, agg))
verdict_ok = True
for name, agg in rows:
    print(f'== {name}')
    if not agg:
        print('   (no checks ran)')
    for check, (p, f, worst) in sorted(agg.items()):
        if check == 'exceptions':
            print(f'   {"exceptions":16} {p}')
            continue
        state = 'PASS' if f == 0 else 'FAIL'
        verdict_ok &= f == 0
        print(f'   {check:16} {state}  pass {p:5} fail {f:5}' + (f'  worst: {worst}' if f else ''))
print('ALL PASS' if verdict_ok else 'SOME CHECKS FAILED')
PY
say "results in $results"

# 3. Calibration lines of this session: our own rider against our own mount (the reference for
# ride.saddle), and which override block each side reads (look.outfit).
{
    echo "== calibration"
    tail -c +"$((from + 1))" "$trace" | grep -a -E "calib: |server blocks: " | sed -E 's/^\[[^]]*\] \[tid [0-9]+\] /   /' | cut -c1-260 | tail -n 12
} | tee -a "$results/summary.txt"
