#!/usr/bin/env bash
# Usage: ghidra_import.sh <afop.exe | afop_dump.exe> — imports the game executable or its dump into the Ghidra project
# _external/ghidra/avatar and runs the full auto-analysis. Hours on an image this size: run it in
# the background (log in _external/ghidra/import.log). GHIDRA_HOME defaults to /opt/ghidra.
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
dump=$(realpath "$1")
project="$repo/_external/ghidra"
mkdir -p "$project"
GHIDRA_HEADLESS_MAXMEM=${GHIDRA_HEADLESS_MAXMEM:-16G} "${GHIDRA_HOME:-/opt/ghidra}/support/analyzeHeadless" "$project" avatar \
    -import "$dump" -overwrite -loader PeLoader -max-cpu "$(nproc)" 2>&1 | tee "$project/import.log"
