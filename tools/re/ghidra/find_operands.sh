#!/usr/bin/env bash
# Usage: tools/re/ghidra/find_operands.sh <out file> <text>...   (functions whose instructions contain every text)
# Searches the analyzed project, read-only, under a 4 GB memory cap. Ghidra must be closed.
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../../.." && pwd)
project_dir=$repo/_external/ghidra
out=$(realpath -m -- "$1"); shift
mkdir -p "$project_dir/tmp"
export JAVA_HOME=${AVATARMP_GHIDRA_JDK:-/usr/lib/jvm/java-21-openjdk} GHIDRA_HEADLESS_MAXMEM=3G
export JAVA_TOOL_OPTIONS="-Dapplication.tempdir=$project_dir/tmp"
systemd-run --user --scope -q -p MemoryMax=4G -p MemorySwapMax=0 \
    "${GHIDRA_INSTALL_DIR:-/opt/ghidra}/support/analyzeHeadless" "$project_dir" avatar \
    -process afop_dump.exe -noanalysis -readOnly -scriptPath "$repo/tools/re/ghidra" \
    -postScript FindOperands.java "$out" "$@" 2>&1 | grep -E 'ERROR|Exception' || true
