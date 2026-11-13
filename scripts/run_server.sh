#!/usr/bin/env bash
# Run the native Linux AvatarMPServer (build it with scripts/build_linux_server.sh).
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$repo/builds/linux/bin"
ln -sfn ../../../resources resources
exec ./AvatarMPServer "$@"
