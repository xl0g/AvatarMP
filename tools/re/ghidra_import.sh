#!/usr/bin/env bash
# Usage: ghidra_import.sh [--analyse] <afop.exe | afop_dump.exe>
# Imports the game executable or its dump into the Ghidra project _external/ghidra/avatar (log in
# _external/ghidra/import.log). Without auto-analysis by default: a few minutes, and decompile.sh
# creates the functions it is asked for. --analyse runs the full analysis, which takes hours and
# up to 16 GB on an image this size. GHIDRA_HOME defaults to /opt/ghidra.
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
analysis=(-noanalysis)
maxmem=4G
if [[ ${1:-} == --analyse ]]; then
    analysis=()
    maxmem=16G
    shift
fi
program=$(realpath "$1")
project="$repo/_external/ghidra"
mkdir -p "$project"
GHIDRA_HEADLESS_MAXMEM=${GHIDRA_HEADLESS_MAXMEM:-$maxmem} "${GHIDRA_HOME:-/opt/ghidra}/support/analyzeHeadless" "$project" avatar \
    -import "$program" -overwrite -loader PeLoader "${analysis[@]}" 2>&1 | tee "$project/import.log"
