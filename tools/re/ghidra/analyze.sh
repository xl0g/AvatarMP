#!/usr/bin/env bash
# Usage: tools/re/ghidra/analyze.sh
# Auto-analysis of afop_dump.exe in the Ghidra project _external/ghidra/avatar, headless: saved when
# it ends (a crash of the GUI's analysis loses everything not saved, 2026-11-26), on Java 21 (JDK 27
# crashed the JVM in the middle of it), without the analyzers that take hours
# (LeanAnalysisOptions.java), under a 10 GB memory cap: a 6 GB heap and 3 analysis threads. With
# all 24 cores the decompiler processes it starts took the rest and the run was OOM-killed at 10 GB
# after 50 min (2026-11-26).
# Log: _external/ghidra/analyze.log. Follow it with: tail -f _external/ghidra/analyze.log
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../../.." && pwd)
ghidra=${GHIDRA_INSTALL_DIR:-/opt/ghidra}
jdk=${AVATARMP_GHIDRA_JDK:-/usr/lib/jvm/java-21-openjdk}
project_dir=$repo/_external/ghidra
log=$project_dir/analyze.log

[[ -x $jdk/bin/java ]] || { echo "no Java 21 at $jdk: sudo pacman -S jdk21-openjdk" >&2; exit 2; }
if pgrep -f 'ghidra.Ghidra' >/dev/null; then
    echo "Ghidra is running: close it first (the project would be locked)" >&2
    exit 2
fi
# A lock left by a Ghidra that crashed (none is running: checked above).
rm -f "$project_dir/avatar.lock" "$project_dir/avatar.lock~"

# Ghidra picks the JDK it saved last (LaunchSupport): point it at Java 21 for this run and later ones.
version=$(sed -n 's/^application.version=//p' "$ghidra/Ghidra/application.properties")
release=$(sed -n 's/^application.release.name=//p' "$ghidra/Ghidra/application.properties")
settings="$HOME/.config/ghidra/ghidra_${version}_${release}"
mkdir -p "$settings"
printf '%s\n' "$jdk" > "$settings/java_home.save"
# Scripts compiled by another JDK (27: class file version 70) do not load on 21: the
# WindowsResourceReference analyzer aborted the whole run after 1h30 on them (2026-11-27).
rm -rf "$settings/osgi/compiled-bundles"

# Ghidra's working copy of the database goes to its temp directory: on disk, not /tmp. /tmp is a
# tmpfs here, its files count against the memory cap and never leave it (no swap): 2.5 GB after
# 35 min of analysis and growing (2026-11-27).
mkdir -p "$project_dir/tmp"
export JAVA_TOOL_OPTIONS="-Dapplication.tempdir=$project_dir/tmp"
export JAVA_HOME=$jdk PATH=$jdk/bin:$PATH GHIDRA_HEADLESS_MAXMEM=6G
exec systemd-run --user --scope -q -p MemoryMax=10G -p MemorySwapMax=0 \
    "$ghidra/support/analyzeHeadless" "$project_dir" avatar -process afop_dump.exe -max-cpu 3 \
    -scriptPath "$repo/tools/re/ghidra" -preScript LeanAnalysisOptions.java -log "$log"
