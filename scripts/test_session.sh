#!/usr/bin/env bash
# Usage: scripts/test_session.sh [--now] [--timeout SECS] [--baseline DIR|FILE | --no-baseline]
#                                [--save-baseline] [phase...]
# One game launch tests every remote-player feature, with no one at the keyboard: waits until the
# game is in the world (trace.log), drives the server's test endpoint through the phases below,
# then prints the observer-side checks (AvatarMP/checks.log, core/checks.h) per phase, and what
# regressed against a known-good session (docs/design/regression_testing.md).
#
# --now             do not wait for a new game start (the game is already in the world)
# --timeout SECS    give up (exit 3) when the game is not in the world after SECS (default: wait)
# --baseline X      compare with this summary.json, or the one in folder X
#                   (default: tests/baseline/summary.json when there is one)
# --no-baseline     do not compare
# --save-baseline   copy this session's summary.json to tests/baseline/ (the new known-good)
# phase...          run only these phases (default: all, in order)
#
# Writes builds/test-sessions/<stamp>/: summary.txt (the table, the commit tested, the regressions)
# and summary.json (commit, phase -> check -> pass, fail, worst; exceptions per phase).
# Exit: 0 no regression (or no baseline), 1 regressions, 2 not set up (server, game folder,
# baseline, an unknown phase), 3 the game never reached the world (--timeout), 4 this commit cannot
# run the test (a phase the baseline has checks for ran none here, or the server refused a test
# command: an older commit without the checks, the recordings or the endpoint).
#
# AVATARMP_GAME_DIR  the folder holding afop.exe (as scripts/deploy_game.sh)
# AVATARMP_API       the server's HTTP API (default http://127.0.0.1:27015)
# AVATARMP_NICK      the nickname replays are placed beside (default Player)
# AVATARMP_REPO      the checkout tested, when this script runs from a copy (scripts/bisect_step.sh)
# AVATARMP_RESULTS   the folder for this session's results (default builds/test-sessions/<stamp>)
# AVATARMP_TRACE_FROM  wait for a game start after this byte of trace.log (default: its size now)
# AVATARMP_TEST_TOKEN  sent as X-AvatarMP-Test-Token: a server started with this variable set
#                      refuses /avatarmp/test without it (without it set, localhost alone is enough)
set -euo pipefail
repo=${AVATARMP_REPO:-$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)}
prefix=${AVATARMP_PREFIX:-$HOME/Games/Heroic/Prefixes/default/Title}
game=${AVATARMP_GAME_DIR:-$prefix/drive_c/Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games/AFOP}
api=${AVATARMP_API:-http://127.0.0.1:27015}
nick=${AVATARMP_NICK:-Player}
trace="$game/AvatarMP/trace.log"
checks="$game/AvatarMP/checks.log"
recordings="$repo/builds/linux/bin/recordings"
results=${AVATARMP_RESULTS:-$repo/builds/test-sessions/$(date +%Y%m%d-%H%M%S)}

wait_now=0
timeout=0
baseline=
use_baseline=1
save_baseline=0
phases=()
while (( $# )); do
    case "$1" in
        --now) wait_now=1 ;;
        --timeout) timeout=${2:?--timeout needs seconds}; shift ;;
        --baseline) baseline=${2:?--baseline needs a folder or a summary.json}; shift ;;
        --no-baseline) use_baseline=0 ;;
        --save-baseline) save_baseline=1 ;;
        -h|--help) sed -n 2,27p "$0"; exit 0 ;;
        -*) echo "unknown option $1 (--help)" >&2; exit 2 ;;
        *) phases+=("$1") ;;
    esac
    shift
done
[[ "$timeout" =~ ^[0-9]+$ ]] || { echo "--timeout takes whole seconds" >&2; exit 2; }
# The phases, in order (each a phase_<name> function below). A name not in it is a mistake: run
# silently as nothing, it would make every commit look good.
all_phases=(spawn walk props gender_female gender_male items outfit_remove respawn ride ride_nocopy ikran)
for phase in "${phases[@]}"; do
    [[ " ${all_phases[*]} " == *" $phase "* ]] || { echo "unknown phase '$phase' (phases: ${all_phases[*]})" >&2; exit 2; }
done
if (( use_baseline )); then
    [[ -z $baseline && -f "$repo/tests/baseline/summary.json" ]] && baseline=$repo/tests/baseline/summary.json
    [[ -n $baseline && -d $baseline ]] && baseline=$baseline/summary.json
    [[ -z $baseline || -f $baseline ]] || { echo "no baseline at $baseline" >&2; exit 2; }
else
    baseline=
fi
# The commit tested: what was built and deployed, when it was built from this checkout.
commit=$(git -C "$repo" rev-parse --short HEAD 2>/dev/null || echo unknown)
if [[ $commit != unknown ]] && ! git -C "$repo" diff --quiet HEAD -- 2>/dev/null; then
    commit+=-dirty
fi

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
    reply=$(curl -s --max-time 5 -X POST ${AVATARMP_TEST_TOKEN:+-H "X-AvatarMP-Test-Token: $AVATARMP_TEST_TOKEN"} --data "$1" "$api/avatarmp/test") || { say "server unreachable at $api"; exit 2; }
    if [[ "$reply" != ok* ]]; then
        say "server answered '$reply' to '$1'"
        printf '%s\t%s\n' "$1" "$reply" >> "$results/refused.txt"
    fi
}
hold() { sleep "$1"; }

[[ -d "$game/AvatarMP" ]] || { echo "no AvatarMP folder in $game (scripts/deploy_game.sh)" >&2; exit 2; }
curl -s --max-time 5 -o /dev/null "$api/" || { echo "the server does not answer at $api (scripts/run_server.sh)" >&2; exit 2; }

# 1. The game in the world: a client start then the item catalog (written once the world is up), in
# what the trace gained since this script began; with --now, after the latest start in the file.
# trace.log is only appended to; a game not started yet may not have made it.
from=${AVATARMP_TRACE_FROM:-$(stat -c %s "$trace" 2>/dev/null || echo 0)}
(( wait_now )) && from=0 && say "checking the game is in the world" || say "waiting for the game to start and enter the world..."
waited=0
until [[ -f "$trace" ]] && tail -c +"$((from + 1))" "$trace" | python3 -I -c '
import sys
lines = sys.stdin.buffer.read().decode("utf-8", "replace").splitlines()
start = max((i for i, l in enumerate(lines) if "Framework client started" in l), default=-1)
sys.exit(0 if start >= 0 and any("look: catalog of" in l for l in lines[start:]) else 1)'
do
    (( wait_now )) && { echo "the game is not in the world" >&2; exit 3; }
    (( timeout && waited >= timeout )) && { say "the game did not reach the world in $timeout s"; exit 3; }
    sleep 3
    waited=$((waited + 3))
done
say "game in the world; settling 10 s"
sleep 10

mkdir -p "$results" "$recordings"
rm -f "$results/refused.txt"
# An older checkout (git bisect) may lack a recording: its phase then shows no checks.
for rec in walk:scenario_walk ride_direhorse:scenario_ride ride_ikran:scenario_ikran; do
    if [[ -f "$repo/tests/recordings/${rec%%:*}.rec" ]]; then
        cp -f "$repo/tests/recordings/${rec%%:*}.rec" "$recordings/${rec#*:}.rec"
    else
        say "no tests/recordings/${rec%%:*}.rec in $repo"
    fi
done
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
# A real player's walk replayed beside us: the replica must walk with it (replica.walk: its on-foot
# block follows the character's; replica.place: it stands where the character is). Both slid in idle
# until 2026-11-27 (docs/re/native/replication.md 6.4).
# A recording replays where it was made, on its own terrain, and we are taken beside it (tp): moved
# beside us ("here"), its positions no longer fit the ground there, and the game's ground alignment
# tilted the mount nose down (2026-11-27). Start points (x y z) of tests/recordings/<name>.rec:
walk_at=(6520 109 -5605)
ride_at=(6631 100 -5573)
ikran_at=(6755 -10 -5652)
play_at() { # play_at <scenario file> <x> <y> <z>: tp beside its start, then replay it there
    send "tp $2 $3 $4"; hold 6
    send "rec play $1 $nick"
}
phase_walk() { send "bot off"; hold 2; play_at scenario_walk.rec "${walk_at[@]}"; hold 30; send "rec stop"; hold 4; }
# A server prop put in front of us, then removed: our game must make it (world.prop) and remove it
# (world.prop.removed).
phase_props() { send "bot off"; hold 2; send "prop Encounter_LM_RDA_Prop_Storage_Box_net"; hold 12; send "unprop"; hold 6; }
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
    play_at scenario_ride.rec "${ride_at[@]}"; hold 48
    printf 'stop\n' > "$calltrace_cmd"
    send "rec stop"; hold 4
}

# The same ride with our animation copies off (mount and rider): A/B of who should animate a native
# rider (core/test_switches.h).
# The user's own switches.txt is put aside for the session and put back after it, whatever ends it;
# a calltrace started by a phase is stopped.
switches="$game/AvatarMP/switches.txt"
switches_kept="$results/switches.txt.user"
[[ -f "$switches" ]] && mv -f "$switches" "$switches_kept"
cleanup() {
    rm -f "$switches"
    [[ -f "$switches_kept" ]] && mv -f "$switches_kept" "$switches"
    [[ -f "$calltrace_cmd" ]] && printf 'stop\n' > "$calltrace_cmd"
    return 0
}
trap cleanup EXIT
phase_ride_nocopy() {
    printf 'mount_anim_copy 0\nrider_anim_copy 0\n' > "$switches"; hold 2
    send "bot off"; hold 2
    play_at scenario_ride.rec "${ride_at[@]}"; hold 48
    send "rec stop"; hold 4
    rm -f "$switches"
}

# The ikran: take-off, flight, landing (native flying: banshee mount config, flying block).
phase_ikran() { send "bot off"; hold 2; play_at scenario_ikran.rec "${ikran_at[@]}"; hold 34; send "rec stop"; hold 4; }

for phase in "${all_phases[@]}"; do
    run_phase "$phase"
done
send "bot off"
send "rec stop"
sleep 6 # the last 5 s window of checks

# The call trace of this session (its part of calltrace.log).
[[ -f "$game/AvatarMP/calltrace.log" ]] && tail -c +"$((calltrace_from + 1))" "$game/AvatarMP/calltrace.log" > "$results/calltrace.log"

# 2. The table: each phase's checks (lines of checks.log written during it), summed, then what
# regressed against the baseline (tests/baseline/summary.json, a session of a known-good commit).
tail -c +"$((checks_from + 1))" "$checks" > "$results/checks.log" 2>/dev/null || true
status=0
python3 -I - "$results/checks.log" "$marks" "$commit" "$results/summary.json" "$results/regressions.txt" "$baseline" <<'PY' | tee "$results/summary.txt" || status=$?
import json, re, sys, time
from collections import OrderedDict

# Checks that must pass in their phase whatever the baseline says (they guard fixed bugs): a
# failure, or no line of them at all, is a regression.
MUST_PASS = {'walk': ['replica.walk', 'replica.place', 'replica.shown'], 'props': ['world.prop', 'world.prop.removed']}
# A failure count "grew a lot": at least FAIL_FACTOR times the baseline's and FAIL_SLACK more.
FAIL_FACTOR, FAIL_SLACK = 2, 10
# Exceptions are counted, not judged (the game raises a few by itself): new ones are more than
# EXC_SLACK above the baseline's in a phase.
EXC_SLACK = 2

def main():
    checks_log, marks, commit, json_out, regressions_out, baseline_path = sys.argv[1:7]
    lines = open(checks_log, encoding='utf-8', errors='replace').read().splitlines()
    phases = [l.split('\t') for l in open(marks).read().splitlines() if l]
    pat = re.compile(r'^\[(\d\d:\d\d:\d\d)\.\d+\] (\S+) (?:PASS (\d+)(?: FAIL (\d+) \(worst: (.*)\))?|(\d+))$')
    def secs(t):
        h, m, s = map(int, t.split(':')); return h * 3600 + m * 60 + s
    summary = OrderedDict(commit=commit, date=time.strftime('%Y-%m-%d %H:%M:%S'),
                          phases=OrderedDict(), exceptions=OrderedDict())
    # Each phase takes the check lines up to 5 s after its end (a line covers the 5 s before it), but
    # not past the next phase's start: a line is counted once. Times past midnight wrap.
    starts = [secs(p[1]) for p in phases]
    prev_e = -1
    for i, (name, begin, end) in enumerate(phases):
        b, e = secs(begin), secs(end) + 5
        if e < b:
            e += 86400
        if i + 1 < len(phases):
            nb = starts[i + 1] + (86400 if starts[i + 1] < b else 0)
            e = min(e, nb - 1)
        b = max(b, prev_e + 1)
        prev_e = e
        agg, exc = OrderedDict(), 0
        for l in lines:
            m = pat.match(l)
            if not m:
                continue
            t = secs(m.group(1))
            if t < b - 43200:
                t += 86400
            if not (b <= t <= e):
                continue
            check = m.group(2)
            if check == 'exceptions':
                exc += int(m.group(6) or 0)
                continue
            a = agg.setdefault(check, {'pass': 0, 'fail': 0, 'worst': ''})
            a['pass'] += int(m.group(3) or 0)
            a['fail'] += int(m.group(4) or 0)
            if m.group(5):
                a['worst'] = m.group(5)
        summary['phases'][name] = OrderedDict(sorted(agg.items()))
        summary['exceptions'][name] = exc

    print(f'commit {commit}')
    verdict_ok = True
    for name, agg in summary['phases'].items():
        print(f'== {name}')
        if not agg:
            print('   (no checks ran)')
        print(f'   {"exceptions":16} {summary["exceptions"][name]}')
        for check, c in agg.items():
            state = 'PASS' if c['fail'] == 0 else 'FAIL'
            verdict_ok &= c['fail'] == 0
            print(f'   {check:16} {state}  pass {c["pass"]:5} fail {c["fail"]:5}' + (f'  worst: {c["worst"]}' if c['fail'] else ''))
    print('ALL PASS' if verdict_ok else 'SOME CHECKS FAILED')

    regressions, untestable, out = [], [], []
    for phase, checks in MUST_PASS.items():
        if phase not in summary['phases']:
            continue
        for check in checks:
            c = summary['phases'][phase].get(check)
            if c is None or c['pass'] + c['fail'] == 0:
                regressions.append(f'{phase} {check}: must pass, did not run')
            elif c['fail']:
                regressions.append(f'{phase} {check}: must pass, fails: pass {c["pass"]} fail {c["fail"]}  worst: {c["worst"]}')
    if baseline_path:
        base = json.load(open(baseline_path, encoding='utf-8'))
        found, untestable = compare(base, summary)
        regressions += found
        out.append(f'== REGRESSIONS against {base.get("commit", "?")} ({baseline_path})')
        skipped = [p for p in base.get('phases', {}) if p not in summary['phases']]
        new = [p for p in summary['phases'] if p not in base.get('phases', {})]
        if new:
            out.append(f'   not in the baseline (not compared): {" ".join(new)}')
        if skipped:
            out.append(f'   not run this time: {" ".join(skipped)}')
        out += [f'   {r}' for r in regressions] or ['   none']
        if untestable:
            out.append('   cannot be compared (no checks ran in them here): ' + ' '.join(untestable))
        summary['baseline'] = OrderedDict(commit=base.get('commit'), path=baseline_path)
    else:
        out.append('== REGRESSIONS: no baseline (scripts/test_session.sh --save-baseline on a good commit); must-pass checks:')
        out += [f'   {r}' for r in regressions] or ['   none']
    summary['regressions'] = regressions
    summary['untestable'] = untestable
    with open(json_out, 'w', encoding='utf-8') as f:
        json.dump(summary, f, indent=1)
        f.write('\n')
    with open(regressions_out, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out) + '\n')
    return 1 if regressions else (4 if untestable else 0)

def compare(base, now):
    """What got worse, for the phases both sessions ran; and the phases this commit could not run
    (the baseline has checks there, this session none: no checks.log, recording or endpoint yet)."""
    found, untestable = [], []
    for phase, now_checks in now['phases'].items():
        if phase not in base.get('phases', {}):
            continue
        base_checks = base['phases'][phase]
        if not now_checks and any(c.get('pass', 0) + c.get('fail', 0) for c in base_checks.values()):
            untestable.append(phase)
            continue
        for check, b in base_checks.items():
            b_pass, b_fail = b.get('pass', 0), b.get('fail', 0)
            n = now_checks.get(check)
            if n is None:
                if b_pass + b_fail:
                    found.append(f'{phase} {check}: ran in the baseline (pass {b_pass} fail {b_fail}), did not run')
                continue
            n_fail = n['fail']
            worst = f'  worst: {n["worst"]}' if n['worst'] else ''
            if b_fail == 0 and b_pass and n_fail:
                found.append(f'{phase} {check}: passed in the baseline (pass {b_pass}), fails now: pass {n["pass"]} fail {n_fail}{worst}')
            elif b_fail and n_fail >= max(b_fail * FAIL_FACTOR, b_fail + FAIL_SLACK):
                found.append(f'{phase} {check}: failures grew from {b_fail} to {n_fail} (pass {n["pass"]}){worst}')
        b_exc = base.get('exceptions', {}).get(phase, 0)
        n_exc = now['exceptions'].get(phase, 0)
        if n_exc > b_exc + EXC_SLACK:
            found.append(f'{phase} exceptions: {n_exc}, baseline {b_exc}')
    return found, untestable

try:
    sys.exit(main())
except SystemExit:
    raise
except Exception as e:
    print(f'summary failed: {e!r}', file=sys.stderr)
    sys.exit(2)
PY
# A test command the server refused (an older server without it): the session did not test what
# it says, unless it already found a regression.
if [[ -f "$results/refused.txt" && $status == 0 ]]; then
    say "the server refused test commands (refused.txt): this commit cannot run the test"
    status=4
fi
say "results in $results"

# 3. Calibration lines of this session: our own rider against our own mount (the reference for
# ride.saddle), and which override block each side reads (look.outfit).
{
    echo "== calibration"
    tail -c +"$((from + 1))" "$trace" | grep -a -E "calib: |server blocks: " | sed -E 's/^\[[^]]*\] \[tid [0-9]+\] /   /' | cut -c1-260 | tail -n 12
} | tee -a "$results/summary.txt" || true

# 4. The regressions last, where a bisect log ends.
if [[ -f "$results/regressions.txt" ]]; then
    tee -a "$results/summary.txt" < "$results/regressions.txt"
fi
if (( save_baseline )) && [[ -f "$results/summary.json" ]]; then
    mkdir -p "$repo/tests/baseline"
    cp -f "$results/summary.json" "$repo/tests/baseline/summary.json"
    say "baseline saved: tests/baseline/summary.json (commit $commit)"
    if [[ $commit == *-dirty ]]; then
        say "the tree is dirty: a baseline is best taken from a clean checkout of a good commit"
    fi
fi
exit "$status"
