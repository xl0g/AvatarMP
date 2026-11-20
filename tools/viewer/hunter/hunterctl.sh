#!/usr/bin/env bash
# Drives Hunter (dtzxporter's asset extractor, run under Wine) for batch exports.
#
# Hunter is GUI-only. This wraps a small Win32 helper (winput.exe, built from winput.c with zig)
# that runs inside Hunter's Wine prefix and injects clicks/keys with SendInput, so the real mouse
# is never touched. Coordinates are Hunter client-area pixels for a 1892x1002 client area
# (window 1900x1036 placed by the Hyprland rule that `start` installs).
#
# Usage:
#   hunterctl.sh start                 start Hunter on a hidden headless output
#   hunterctl.sh load                  load the game's sdf.sdftoc (takes ~30 s)
#   hunterctl.sh search TERM           type TERM in the search box
#   hunterctl.sh export TERM [A [B]]   search TERM, select rows A..B (1-based, default 1), Export Selected
#   hunterctl.sh dumplist OUT          copy every asset name in the (unfiltered) list to OUT
#   hunterctl.sh shot NAME             screenshot the headless output to $SHOTS/NAME.png
#   hunterctl.sh wi ARGS...            raw helper call (sclick X Y, stype TEXT, skey VK, dialog PATH, ...)
#   hunterctl.sh stop                  close Hunter and remove the headless output
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../../.." && pwd)"
H="${HUNTER_DIR:-$REPO/_external/hunter}"
EXE="$H/app/hunter.exe"
HELPER="$H/winput/winput.exe"
SHOTS="${SHOTS:-$H/shots}"
OUTPUT=HUNTER
AFOP="${AFOP_DIR:-$HOME/Games/Heroic/Prefixes/default/Title/drive_c/Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games/AFOP}"
export WINEPREFIX="$H/prefix" WINEDEBUG=-all

winpath() { printf 'Z:%s' "$(realpath "$1" | sed 's#/#\\#g')"; }

ensure_helper() {
  [ -x "$HELPER" ] && return
  mkdir -p "$(dirname "$HELPER")"
  zig cc -target x86_64-windows-gnu -municode -O2 "$HERE/winput.c" -o "$HELPER" -luser32
}

wi() { ensure_helper; wine "$HELPER" "$@" 2>/dev/null; }

search() {
  wi sclick 392 72; sleep 0.4     # Clear button
  wi sclick 182 72; sleep 0.3
  wi utype "$1"                   # key-down-only unicode input; down+up types every char twice
  wi skey 0x0D
  sleep 2.5
}

case "${1:-}" in
  start)
    [ -f "$EXE" ] || { echo "Put hunter.exe in $H/app first (see README)"; exit 1; }
    if [ ! -d "$WINEPREFIX" ]; then
      WINEDLLOVERRIDES="mscoree,mshtml=" wineboot -i
      # Native Wayland driver: SendInput then cannot warp the real cursor.
      wine reg add 'HKCU\Software\Wine\Drivers' /v Graphics /d wayland /f
      # Hunter (iced) draws text with system fonts; a fresh prefix has none.
      cp /usr/share/fonts/liberation/LiberationSans-Regular.ttf "$WINEPREFIX/drive_c/windows/Fonts/segoeui.ttf" 2>/dev/null || true
      cp /usr/share/fonts/liberation/LiberationSans-Regular.ttf "$WINEPREFIX/drive_c/windows/Fonts/arial.ttf" 2>/dev/null || true
    fi
    hyprctl monitors -j | grep -q "\"$OUTPUT\"" || hyprctl output create headless "$OUTPUT" >/dev/null
    hyprctl keyword monitor "$OUTPUT,1920x1080@60,auto-right,1" >/dev/null
    WS=$(hyprctl monitors -j | python3 -c "import json,sys;print([m['activeWorkspace']['id'] for m in json.load(sys.stdin) if m['name']=='$OUTPUT'][0])")
    hyprctl keyword windowrule "match:class ^(hunter.exe)$, workspace $WS silent, float on, size 1900 1036, move 10 40" >/dev/null
    cd "$H/app"
    setsid -f systemd-run --user --scope -q -p MemoryMax=8G -p MemorySwapMax=0 wine "$EXE" >"$H/hunter.log" 2>&1
    echo "Hunter starting on output $OUTPUT (workspace $WS)"
    ;;
  load)
    wi sclick 50 975; sleep 3
    wi dialog "$(winpath "$AFOP/rogue/sdf/pc/data/sdf.sdftoc")"
    echo "Loading; wait ~30 s, then check with: $0 shot load"
    ;;
  search) search "$2" ;;
  export)
    search "$2"
    a=${3:-1}; b=${4:-$a}
    wi sclick 300 $((140 + (a - 1) * 28)); sleep 0.3
    [ "$b" -gt "$a" ] && { wi sshiftclick 300 $((140 + (b - 1) * 28)); sleep 0.3; }
    wi sclick 167 975
    ;;
  dumplist)
    search ""
    wi sclick 400 140; sleep 0.4               # select first row
    wi sdrag 1877 127 1877 1000; sleep 1.5     # scrollbar to the bottom
    wi sshiftclick 400 934; sleep 2            # extend to the last row
    wi sctrlkey 0x43; sleep 8                  # Ctrl+C copies the selected names
    mkdir -p "$(dirname "$2")"; touch "$2"
    wi clip "$(winpath "$2")"
    wc -l "$2"
    ;;
  shot) mkdir -p "$SHOTS"; grim -o "$OUTPUT" "$SHOTS/$2.png"; echo "$SHOTS/$2.png" ;;
  wi) shift; wi "$@" ;;
  stop)
    pkill -f 'hunter.exe' || true
    hyprctl output remove "$OUTPUT" >/dev/null || true
    ;;
  *) sed -n '2,22p' "$0"; exit 1 ;;
esac
