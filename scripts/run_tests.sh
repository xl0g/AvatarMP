#!/usr/bin/env bash
# Build AvatarMPTests in the Linux server container (build_linux_server.sh's image and build tree,
# builds/linux) and run it there. Exits non-zero when the build or any test fails.
#   scripts/run_tests.sh                       # all modules
#   scripts/run_tests.sh population protocol   # only the modules whose name contains one of these
# Memory capped and serialized with the other Linux builds (docs/design/regression_testing.md).
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
image=avatarmp-linux-server:ubuntu24.04
config=${AVATARMP_BUILD_CONFIG:-Release}
filter=$(IFS=,; echo "$*")
mkdir -p /tmp/claude-1000
docker build -q -t "$image" "$repo/scripts/linux-server-container" >/dev/null
exec systemd-run --user --scope -q -p MemoryMax=8G -p MemorySwapMax=0 \
    flock /tmp/claude-1000/linuxbuild.lock \
    docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -e NO_COLOR=1 -e "FW_TEST_FILTER=$filter" \
    --mount "type=bind,src=$repo,dst=/workspace" "$image" bash -c "
        cmake -S . -B builds/linux -G Ninja -DCMAKE_BUILD_TYPE=$config >/dev/null &&
        cmake --build builds/linux --target AvatarMPTests -j\$(nproc) &&
        builds/linux/bin/AvatarMPTests"
