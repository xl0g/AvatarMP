#!/usr/bin/env bash
# Build AvatarMPServer for Linux in an Ubuntu 24.04 (GCC 13) container matching the Framework SDK.
# Output: builds/linux/bin/AvatarMPServer
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
image=avatarmp-linux-server:ubuntu24.04
config=${1:-Release}
docker build -q -t "$image" "$repo/scripts/linux-server-container" >/dev/null
exec docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp \
    --mount "type=bind,src=$repo,dst=/workspace" "$image" bash -c "
        cmake -S . -B builds/linux -G Ninja -DCMAKE_BUILD_TYPE=$config &&
        cmake --build builds/linux --target AvatarMPServer -j\$(nproc)"
