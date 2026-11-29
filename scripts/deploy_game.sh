#!/usr/bin/env bash
# Usage: scripts/deploy_game.sh [--registry]
# Copies the built client into the game folder: dinput8.dll and the Microsoft C++ runtime beside
# afop.exe, the rest of builds/build-prod-64/bin in AvatarMP/ beside it. --registry also sets the
# prefix's DLL overrides for afop.exe (the C++ runtime and dinput8 native first, as Proton's
# MSVCP140 is Wine's reimplementation); it needs the Proton build in AVATARMP_PROTON.
#
# AVATARMP_GAME_DIR   the folder holding afop.exe
# AVATARMP_PREFIX     the Wine prefix the game runs in
# AVATARMP_PROTON     the Proton folder (with files/bin/wine)
# The Microsoft C++ runtime is taken from _external/redist (copied out of the MSVC builder image).
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
prefix=${AVATARMP_PREFIX:-$HOME/Games/Heroic/Prefixes/default/Title}
game=${AVATARMP_GAME_DIR:-$prefix/drive_c/Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games/AFOP}
proton=${AVATARMP_PROTON:-$HOME/.config/heroic/tools/proton/GE-Proton-latest}
bin=$repo/builds/build-prod-64/bin
runtime=(msvcp140 msvcp140_1 msvcp140_2 msvcp140_atomic_wait msvcp140_codecvt_ids vcruntime140 vcruntime140_1 concrt140)

[[ -f "$game/afop.exe" ]] || { echo "afop.exe not found in $game" >&2; exit 1; }
[[ -f "$bin/AvatarMPClient.dll" && -f "$bin/dinput8.dll" ]] || { echo "Build AvatarMPClient and AvatarMPProxy first" >&2; exit 1; }
if [[ ! -f "$repo/_external/redist/msvcp140.dll" ]]; then
    mkdir -p "$repo/_external/redist"
    docker run --rm --user "$(id -u):$(id -g)" --mount "type=bind,src=$repo/_external/redist,dst=/out" --entrypoint /bin/bash \
        "${FW_WINDOWS_IMAGE:-localhost/mafiahub-msvc-wine:vs2022}" -c 'cp /opt/msvc/VC/Redist/MSVC/*/x64/Microsoft.VC14*.CRT/*.dll /out/'
fi

mkdir -p "$game/AvatarMP"
core_before=$(sha256sum "$game/AvatarMP/AvatarMPClient.dll" 2>/dev/null | cut -c1-64 || true)
# rsync replaces files instead of writing into them, so a game still running keeps its copies.
# CEF's software Vulkan would take the place of the one vkd3d-proton needs.
rsync -a --exclude dinput8.dll --exclude afop_dump.exe --exclude '*.flag' --exclude logs --exclude trace.log --exclude 'vulkan-1.dll' --exclude 'vk_swiftshader*' "$bin/" "$game/AvatarMP/"
rsync -a "$bin/dinput8.dll" "$game/"
for dll in "${runtime[@]}"; do
    rsync -a "$repo/_external/redist/$dll.dll" "$game/"
done
cp "$repo/data/baseline.save" "$game/AvatarMP/baseline.save"
# Call trace sets (core/call_trace.h): AvatarMP/trace_sets/<set>.txt
mkdir -p "$game/AvatarMP/trace_sets"
rsync -a "$repo/tools/re/trace_sets/" "$game/AvatarMP/trace_sets/"
echo "Deployed to $game"

# A game running loads the new game module at once (code/client/src/core/game_module.h): the flag
# asks for the reload. The core (AvatarMPClient.dll) is only read at start.
# AVATARMP_NO_RELOAD=1: no reload (a module made for a newer core, kCoreServicesVersion: both at the
# next start).
if [[ -n ${AVATARMP_NO_RELOAD:-} ]]; then
    echo "No reload asked: the new build takes effect on the next game start"
elif pgrep -x afop.exe >/dev/null 2>&1 || pgrep -f 'AFOP/afop.exe' >/dev/null 2>&1; then
    touch "$game/AvatarMP/reload.flag"
    echo "Game running: game module reload requested"
    if [[ -n $core_before && $core_before != $(sha256sum "$bin/AvatarMPClient.dll" | cut -c1-64) ]]; then
        echo "The core (AvatarMPClient.dll) changed too: it takes effect on the next game start"
    fi
else
    rm -f "$game/AvatarMP/reload.flag"
fi

if [[ ${1:-} == --registry ]]; then
    key='HKCU\Software\Wine\AppDefaults\afop.exe\DllOverrides'
    # d3dcompiler_47: the game ships Microsoft's; Wine's builtin (vkd3d-shader) hit an assertion compiling
    # the Framework's web view shader (F6 crashed on its first frame, exception 0x80000101).
    for dll in dinput8 d3dcompiler_47 "${runtime[@]}"; do
        WINEPREFIX=$prefix "$proton/files/bin/wine" reg add "$key" /v "$dll" /d native,builtin /f >/dev/null 2>&1
    done
    echo "DLL overrides set for afop.exe"
fi
