#!/usr/bin/env bash
# Usage: decompile.sh <addr>... — decompile functions from the analysed Ghidra project (ghidra_import.sh).
# AVATARMP_PROGRAM picks the program in it: afop.exe (default) or afop_dump.exe.
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
GHIDRA_HEADLESS_MAXMEM=${GHIDRA_HEADLESS_MAXMEM:-8G} "${GHIDRA_HOME:-/opt/ghidra}/support/analyzeHeadless" "$repo/_external/ghidra" avatar -process "${AVATARMP_PROGRAM:-afop.exe}" -noanalysis -readOnly \
  -scriptPath "$(dirname "$0")/ghidra_scripts" -postScript Decompile.java "$@" 2>&1 \
  | awk '/Decompile.java> === /{p=1} p' | sed -E 's/^INFO  Decompile.java> //; s/ \(GhidraScript\) *$//' | grep -vE "^(INFO|WARN)  "
