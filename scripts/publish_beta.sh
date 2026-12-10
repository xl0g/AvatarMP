#!/usr/bin/env bash
# Usage: scripts/publish_beta.sh [--no-build]
# Builds the client, the proxy and the launcher, then publishes the build for the testers' launcher:
# each file once under files/<sha256> (only those not already there are uploaded), then
# manifest.txt, which names them, the launcher (testers' launchers replace themselves with it), the
# server to connect to and the notes of scripts/beta_notes.txt (one line each, shown as "What's new").
# The launcher also goes up as AvatarMPLauncher.exe: the link handed out once, for the first install.
#
# AVATARMP_R2_REMOTE      rclone destination, e.g. r2:avatarmp-beta (see docs/BETA.md)
# AVATARMP_UPDATE_URL     public URL of that bucket, e.g. https://pub-xxxx.r2.dev (baked into the launcher)
# AVATARMP_PUBLIC_SERVER  "host port" the testers connect to, e.g. "abc.ply.gg 12345"
# AVATARMP_SIGNING_KEY    the update signing key (ECDSA P-256, PEM), default
#                         ~/.config/avatarmp/update_signing.pem: manifest.txt is signed into manifest.sig,
#                         which launchers check against the public key in code/launcher/src/update_key.h
# AVATARMP_REPORT_URL     where launchers send session traces (opt-in), e.g.
#                         https://reports.example/avatarmp/report (baked into the launcher; default: the
#                         update host's game API on port 27015 when the update URL is http, else none)
#
# A local folder as AVATARMP_R2_REMOTE (a path starting with /) publishes there without rclone, e.g.
# for a LAN test served by `python3 -m http.server` (see docs/BETA.md, "Testing on the LAN").
# AVATARMP_SERVERS_FILE overrides scripts/servers.txt.
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
remote=${AVATARMP_R2_REMOTE:?set AVATARMP_R2_REMOTE (rclone remote:bucket, or a local folder)}
url=${AVATARMP_UPDATE_URL:?set AVATARMP_UPDATE_URL (public bucket URL)}
server=${AVATARMP_PUBLIC_SERVER:?set AVATARMP_PUBLIC_SERVER (\"host port\")}
servers_file=${AVATARMP_SERVERS_FILE:-$repo/scripts/servers.txt}
signing_key=${AVATARMP_SIGNING_KEY:-$HOME/.config/avatarmp/update_signing.pem}
[[ -r $signing_key ]] || { echo "no update signing key at $signing_key (docs/BETA.md, \"The update signing key\")" >&2; exit 1; }
# The key must be the one the launcher checks: its public half, as the hex in update_key.h.
key_hex=$(openssl ec -in "$signing_key" -pubout -outform DER 2>/dev/null | tail -c 64 | od -An -v -tx1 | tr -d ' \n')
launcher_hex=$(grep -o '0x[0-9a-f][0-9a-f]' "$repo/code/launcher/src/update_key.h" | sed 's/^0x//' | tr -d '\n')
[[ -n $key_hex && $key_hex == "$launcher_hex" ]] || { echo "$signing_key is not the key in code/launcher/src/update_key.h" >&2; exit 1; }
if [[ $remote == /* ]]; then
    mkdir -p "$remote/files"
    put()      { cp "$1" "$2"; }
    list_put() { ls "$remote/files/" 2>/dev/null || true; }
else
    command -v rclone >/dev/null || { echo "rclone is needed (sudo pacman -S rclone)" >&2; exit 1; }
    put()      { rclone copyto "$1" "$2" --s3-no-check-bucket "${@:3}"; }
    list_put() { rclone lsf "$remote/files/" 2>/dev/null || true; }
fi
bin=$repo/builds/build-prod-64/bin
runtime=(msvcp140 msvcp140_1 msvcp140_2 msvcp140_atomic_wait msvcp140_codecvt_ids vcruntime140 vcruntime140_1 concrt140)

if [[ ${1:-} != --no-build ]]; then
    # Without the developer surfaces (console file pickup, raw memory verbs, reload.flag): builds/build.bat
    # passes it to CMake; the next build without it is a developer build again.
    export AVATARMP_DEV=OFF
    for target in AvatarMPClient AvatarMPProxy; do
        "$repo/scripts/build_windows_container.sh" "$target" Release
    done
    "$repo/scripts/fetch_webview2.sh"
    printf '%s\n' "$url" > "$repo/code/launcher/update_url.txt"
    printf '%s\n' "${AVATARMP_REPORT_URL:-}" > "$repo/code/launcher/report_url.txt"
    "$repo/scripts/build_windows_container.sh" AvatarMPLauncher Release
fi
[[ -f "$repo/_external/redist/msvcp140.dll" ]] || { echo "Run scripts/deploy_game.sh once first (it fetches the C++ runtime)" >&2; exit 1; }

# What goes in the game folder: as scripts/deploy_game.sh lays it out.
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/AvatarMP"
rsync -a --exclude dinput8.dll --exclude AvatarMPLauncher.exe --exclude afop_dump.exe --exclude '*.flag' --exclude logs --exclude trace.log \
    --exclude 'vulkan-1.dll' --exclude 'vk_swiftshader*' --exclude item_catalog.txt --exclude npc_configs.txt --exclude server.txt --exclude imgui.ini \
    --exclude '*.pdb' --exclude '*.ilk' --exclude '*.lib' --exclude '*.exp' "$bin/" "$stage/AvatarMP/"
cp "$bin/dinput8.dll" "$stage/"
cp "$repo/data/baseline.save" "$stage/AvatarMP/baseline.save"
for dll in "${runtime[@]}"; do
    cp "$repo/_external/redist/$dll.dll" "$stage/"
done

version="$(git -C "$repo" describe --always --dirty) $(date -u +%Y-%m-%dT%H:%MZ)"
manifest=$stage.manifest
{
    # Launchers never accept a manifest with a lower serial than one they already took.
    echo "serial $(date -u +%s)"
    echo "version $version"
    echo "server $server"
    echo "launcher $(sha256sum "$bin/AvatarMPLauncher.exe" | cut -d' ' -f1) $(stat -c %s "$bin/AvatarMPLauncher.exe")"
    if [[ -f "$repo/scripts/beta_notes.txt" ]]; then
        grep -v '^[[:space:]]*\(#\|$\)' "$repo/scripts/beta_notes.txt" | sed 's/^/note /'
    fi
    (cd "$stage" && find . -type f -printf '%P\n' | sort) | while read -r path; do
        sum=$(sha256sum "$stage/$path" | cut -d' ' -f1)
        size=$(stat -c %s "$stage/$path")
        echo "file $sum $size $path"
    done
} > "$manifest"

# Content-addressed: a file is uploaded only when its hash is new.
existing=$(list_put)
uploaded=0
# The launcher goes up content-addressed too (testers' launchers fetch files/<its hash>).
launcherSum=$(sha256sum "$bin/AvatarMPLauncher.exe" | cut -d' ' -f1)
if ! grep -qx "$launcherSum" <<<"$existing"; then
    put "$bin/AvatarMPLauncher.exe" "$remote/files/$launcherSum"
    existing+=$'\n'"$launcherSum"
    uploaded=$((uploaded + 1))
    echo "uploaded AvatarMPLauncher.exe"
fi
while read -r kind sum size path; do
    [[ $kind == file ]] || continue
    if ! grep -qx "$sum" <<<"$existing"; then
        put "$stage/$path" "$remote/files/$sum"
        existing+=$'\n'"$sum"
        uploaded=$((uploaded + 1))
        echo "uploaded $path"
    fi
done < "$manifest"
put "$bin/AvatarMPLauncher.exe" "$remote/AvatarMPLauncher.exe"
# The launcher's server list (scripts/servers.txt); without one it shows the manifest's server.
if [[ -f "$servers_file" ]]; then
    grep -v '^[[:space:]]*\(#\|$\)' "$servers_file" > "$stage.servers" || true
    put "$stage.servers" "$remote/servers.txt" --header-upload "Cache-Control: no-cache"
    rm -f "$stage.servers"
fi
# The signature goes up first: a launcher that fetches the pair in between retries a moment later.
openssl dgst -sha256 -sign "$signing_key" -out "$manifest.sig" "$manifest"
openssl dgst -sha256 -verify <(openssl ec -in "$signing_key" -pubout 2>/dev/null) -signature "$manifest.sig" "$manifest" >/dev/null
put "$manifest.sig" "$remote/manifest.sig" --header-upload "Cache-Control: no-cache"
put "$manifest" "$remote/manifest.txt" --header-upload "Cache-Control: no-cache"
rm -f "$manifest" "$manifest.sig"
echo "Published $version: $uploaded new file(s). Launcher: $url/AvatarMPLauncher.exe"
