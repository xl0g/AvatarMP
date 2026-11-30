#!/usr/bin/env bash
# Run the native Linux AvatarMPServer (build it with scripts/build_linux_server.sh).
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$repo/builds/linux/bin"
ln -sfn ../../../resources resources
# Development: resources hot-reload when their files change (main.cpp).
export AVATARMP_DEV_RESOURCES=${AVATARMP_DEV_RESOURCES-1}
exec ./AvatarMPServer "$@"
