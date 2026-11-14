#!/usr/bin/env bash
# Starts another afop.exe in the Wine prefix Ubisoft Connect is running in (Heroic), with the same
# Proton runtime and environment, without going through Ubisoft Connect's Play button. For trying
# two clients on one machine. Ubisoft Connect must already be running from Heroic.
# Log: _external/second_instance.log
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
game=${AVATARMP_GAME_DIR:-$HOME/Games/Heroic/Prefixes/default/Title/drive_c/Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games/AFOP}
umu=$(pgrep -f 'umu_run.py .*UbisoftConnect.exe' | head -1 || true)
[[ -n "$umu" ]] || { echo "Ubisoft Connect is not running from Heroic" >&2; exit 1; }

# Heroic's environment for the prefix, read from its umu launcher process.
while IFS= read -r -d '' entry; do
    case "$entry" in
        WINEPREFIX=* | PROTONPATH=* | STEAM_COMPAT_* | PROTON_* | WINE_* | SteamAppId=* | SteamGameId=* | GAMEID=* | UMU_* | STORE=* | DISPLAY=* | WAYLAND_DISPLAY=* | XDG_RUNTIME_DIR=* | PULSE_*)
            export "${entry?}"
            ;;
    esac
done < "/proc/$umu/environ"
# Run inside the prefix that is already up, rather than waiting for it to exit.
export PROTON_VERB=runinprefix
python=$(tr '\0' ' ' < "/proc/$umu/cmdline" | awk '{print $1}')
script=$(tr '\0' ' ' < "/proc/$umu/cmdline" | awk '{print $2}')
cd "$game"
exec "$python" "$script" "$game/afop.exe" > "$repo/_external/second_instance.log" 2>&1
