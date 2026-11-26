#!/usr/bin/env bash
# Usage: scripts/bisect_step.sh [phase...]
#        scripts/bisect_step.sh --prepare
# One `git bisect run` step on the commit checked out (docs/design/regression_testing.md): builds the
# client (scripts/build_windows_container.sh), deploys it (scripts/deploy_game.sh), rebuilds and
# restarts the server when its sources changed, starts the game, runs scripts/test_session.sh on the
# phases against the baseline, then closes the game. About 5 minutes a step.
#
# Exit, as git bisect run reads it: 0 good, 1 bad (regressions against the baseline), 125 skip (the
# build or deploy failed, the server or the game did not come up, the session broke), 128 stop the
# bisect (not set up: no baseline, Ubisoft Connect not running).
#
# --prepare   copy this script, test_session.sh and the baseline to <git dir>/avatarmp-bisect/, out
#             of the checkouts the bisect makes (older commits have neither the scripts nor that
#             baseline), and print the commands that bisect with them
# phase...    test_session.sh phases (default: all)
#
# The game is started as scripts/launch_second_instance.sh does: afop.exe in the Wine prefix
# Ubisoft Connect runs in, with Heroic's Proton environment. Ubisoft Connect must be running from
# Heroic, and the game must join the local server by itself (AvatarMP/connect.txt, or the last
# server). The test bot is the server's (POST /avatarmp/test).
#
# AVATARMP_GAME_DIR, AVATARMP_PREFIX, AVATARMP_PROTON   as scripts/deploy_game.sh
# AVATARMP_API            the server's HTTP API (default http://127.0.0.1:27015)
# AVATARMP_BASELINE       the summary.json to compare with (default: the --prepare copy, else
#                         tests/baseline/summary.json)
# AVATARMP_BUILD_CONFIG   the client's configuration (default Release: builds/build-prod-64)
# AVATARMP_WORLD_TIMEOUT  seconds for the game to reach the world before the step is skipped (300)
# AVATARMP_START_GAME     a command that starts the game instead (run with bash -c)
# Logs: builds/bisect/<commit>-<stamp>/ (build, deploy, server, game) and the session's results.
set -uo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
# git bisect run runs in the top of the work tree; this script may be a copy out of it.
repo=${AVATARMP_REPO:-$(git rev-parse --show-toplevel 2>/dev/null)} || true
[[ -n $repo && -e $repo/.git ]] || { echo "run this from the AvatarMP checkout" >&2; exit 128; }
api=${AVATARMP_API:-http://127.0.0.1:27015}
config=${AVATARMP_BUILD_CONFIG:-Release}
world_timeout=${AVATARMP_WORLD_TIMEOUT:-300}
game_dir=${AVATARMP_GAME_DIR:-${AVATARMP_PREFIX:-$HOME/Games/Heroic/Prefixes/default/Title}/drive_c/Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games/AFOP}

if [[ ${1:-} == --prepare ]]; then
    dest=$(cd "$repo" && cd "$(git rev-parse --git-common-dir)" && pwd)/avatarmp-bisect
    baseline=${AVATARMP_BASELINE:-$repo/tests/baseline/summary.json}
    [[ -f $baseline ]] || { echo "no baseline at $baseline: scripts/test_session.sh --save-baseline on a good commit" >&2; exit 2; }
    mkdir -p "$dest"
    cp -f "$repo/scripts/bisect_step.sh" "$repo/scripts/test_session.sh" "$dest/"
    cp -f "$baseline" "$dest/summary.json"
    echo "Copied to $dest (baseline of commit $(python3 -I -c 'import json, sys; print(json.load(open(sys.argv[1])).get("commit", "?"))' "$baseline"))"
    echo "  git bisect start BAD GOOD"
    echo "  git bisect run $dest/bisect_step.sh spawn ride"
    exit 0
fi
case ${1:-} in -h|--help) sed -n 2,30p "$0"; exit 0 ;; esac
phases=("$@")

# deploy_game.sh deploys builds/build-prod-64, which only Release builds into: another configuration
# would test whatever Release build was there before, every step.
[[ $config == Release ]] || { echo "AVATARMP_BUILD_CONFIG=$config: only Release is deployed (scripts/deploy_game.sh)" >&2; exit 128; }

# The copy --prepare made wins over the checkout's, so every step runs the same test.
test_session=$here/test_session.sh
[[ -f $test_session ]] || test_session=$repo/scripts/test_session.sh
baseline=${AVATARMP_BASELINE:-}
[[ -z $baseline && -f $here/summary.json ]] && baseline=$here/summary.json
[[ -z $baseline && -f $repo/tests/baseline/summary.json ]] && baseline=$repo/tests/baseline/summary.json
[[ -n $baseline && -f $baseline ]] || { echo "no baseline: scripts/test_session.sh --save-baseline on a good commit, then scripts/bisect_step.sh --prepare" >&2; exit 128; }
grep -q -- --save-baseline "$test_session" 2>/dev/null || { echo "$test_session cannot compare with a baseline: scripts/bisect_step.sh --prepare from a recent checkout" >&2; exit 128; }
# A misspelt phase would run nothing and make every commit good: stop the bisect instead.
for phase in "${phases[@]}"; do
    grep -q "^phase_$phase()" "$test_session" || { echo "unknown phase '$phase' in $test_session" >&2; exit 128; }
done

commit=$(git -C "$repo" rev-parse --short HEAD)
logs=$repo/builds/bisect/$commit-$(date +%Y%m%d-%H%M%S)
mkdir -p "$logs"
say() { printf '%s [%s] %s\n' "$(date +%T)" "$commit" "$*"; }
skip() { say "SKIP: $*"; exit 125; }

# The game: as scripts/launch_second_instance.sh, but with the log in this step's folder.
umu_pid() { pgrep -f 'umu_run.py .*UbisoftConnect.exe' | head -1 || true; }
start_game() {
    if [[ -n ${AVATARMP_START_GAME:-} ]]; then
        setsid bash -c "$AVATARMP_START_GAME" > "$logs/game.log" 2>&1 < /dev/null &
        return
    fi
    local umu python script
    umu=$(umu_pid)
    [[ -n $umu ]] || return 1
    python=$(tr '\0' ' ' < "/proc/$umu/cmdline" | awk '{print $1}')
    script=$(tr '\0' ' ' < "/proc/$umu/cmdline" | awk '{print $2}')
    (
        while IFS= read -r -d '' entry; do
            case "$entry" in
                WINEPREFIX=* | PROTONPATH=* | STEAM_COMPAT_* | PROTON_* | WINE_* | SteamAppId=* | SteamGameId=* | GAMEID=* | UMU_* | STORE=* | DISPLAY=* | WAYLAND_DISPLAY=* | XDG_RUNTIME_DIR=* | PULSE_*)
                    export "${entry?}"
                    ;;
            esac
        done < "/proc/$umu/environ"
        export PROTON_VERB=runinprefix
        cd "$game_dir" && exec setsid "$python" "$script" "$game_dir/afop.exe"
    ) > "$logs/game.log" 2>&1 < /dev/null &
}
game_running() { pgrep -x afop.exe >/dev/null 2>&1 || pgrep -f 'AFOP/afop.exe' >/dev/null 2>&1; }
stop_game() {
    game_running || return 0
    pkill -x afop.exe 2>/dev/null; pkill -f 'AFOP/afop.exe' 2>/dev/null
    for _ in $(seq 20); do
        game_running || return 0
        sleep 1
    done
    pkill -KILL -x afop.exe 2>/dev/null; pkill -KILL -f 'AFOP/afop.exe' 2>/dev/null
    sleep 2
}

if [[ -z ${AVATARMP_START_GAME:-} && -z $(umu_pid) ]]; then
    echo "Ubisoft Connect is not running from Heroic (scripts/launch_second_instance.sh needs it too)" >&2
    exit 128
fi
say "testing $(git -C "$repo" log -1 --format='%h %s' | cut -c1-90); logs in $logs"
# The core (AvatarMPClient.dll) is only read at the game's start: a game left running would test the
# previous build.
stop_game
trap stop_game EXIT

# 1. The client.
say "building the client ($config)"
for target in AvatarMPClient AvatarMPProxy; do
    "$repo/scripts/build_windows_container.sh" "$target" "$config" >> "$logs/build.log" 2>&1 || skip "$target does not build (build.log)"
done
say "deploying"
"$repo/scripts/deploy_game.sh" > "$logs/deploy.log" 2>&1 || skip "deploy failed (deploy.log)"

# 2. The server: rebuilt and restarted when what it is built or run from changed since it was last
# built here (its resources are read from the checkout when it starts).
server_paths=(code/server code/shared code/CMakeLists.txt CMakeLists.txt cmake resources)
stamp_file=$repo/builds/linux/.bisect_server_stamp
stamp=$( { git -C "$repo" ls-tree HEAD -- "${server_paths[@]}"; git -C "$repo" diff HEAD -- "${server_paths[@]}"; } | sha256sum | cut -c1-64)
server_up() { curl -s --max-time 3 -o /dev/null "$api/"; }
if [[ ! -x $repo/builds/linux/bin/AvatarMPServer || $(cat "$stamp_file" 2>/dev/null) != "$stamp" ]]; then
    say "building the server (its sources changed)"
    rm -f "$stamp_file"
    "$repo/scripts/build_linux_server.sh" > "$logs/server_build.log" 2>&1 || skip "the server does not build (server_build.log)"
    echo "$stamp" > "$stamp_file"
    if pgrep -x AvatarMPServer >/dev/null; then
        say "stopping the running server"
        pkill -x AvatarMPServer
        for _ in $(seq 10); do pgrep -x AvatarMPServer >/dev/null || break; sleep 1; done
        pkill -KILL -x AvatarMPServer 2>/dev/null
    fi
fi
if ! pgrep -x AvatarMPServer >/dev/null; then
    say "starting the server (server.log)"
    # Detached: it outlives this step and serves the next ones while its sources stay the same.
    setsid "$repo/scripts/run_server.sh" > "$logs/server.log" 2>&1 < /dev/null &
fi
for _ in $(seq 30); do server_up && break; sleep 1; done
server_up || skip "the server does not answer at $api (server.log)"

# 3. The session: test_session.sh waits for a game start after the trace's end as it is now.
results=$logs/session
say "starting the game; test_session.sh ${phases[*]:-(all phases)}"
trace_from=$(stat -c %s "$game_dir/AvatarMP/trace.log" 2>/dev/null || echo 0)
AVATARMP_REPO=$repo AVATARMP_RESULTS=$results AVATARMP_TRACE_FROM=$trace_from \
    bash "$test_session" --timeout "$world_timeout" --baseline "$baseline" "${phases[@]}" &
session=$!
if ! start_game; then
    kill "$session" 2>/dev/null
    echo "the game could not be started" >&2
    exit 128
fi
status=0
wait "$session" || status=$?
game_running || say "the game was not running at the end of the session (crashed?)"
stop_game

# 4. The verdict: trust a regression only when the session wrote its summary.
regressions=$(python3 -I -c 'import json, sys; print(len(json.load(open(sys.argv[1]))["regressions"]))' "$results/summary.json" 2>/dev/null || echo none)
case "$status:$regressions" in
    0:0) say "GOOD"; exit 0 ;;
    1:none|1:0) skip "the session ended badly (exit 1) without a summary" ;;
    1:*) say "BAD: $regressions regressions"; exit 1 ;;
    3:*) skip "the game never reached the world in $world_timeout s (game.log, trace.log)" ;;
    4:*) skip "this commit cannot run the test (phases without checks, or test commands refused: $results)" ;;
    *) skip "the session ended with $status (results in $results)" ;;
esac
