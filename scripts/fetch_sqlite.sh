#!/usr/bin/env bash
# Fetches the SQLite amalgamation (sqlite3.c, sqlite3.h; public domain) the server builds its player
# database with into _external/sqlite, from sqlite.org, checked against a known hash.
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
version=3500400
sha256=1d3049dd0f830a025a53105fc79fd2ab9431aea99e137809d064d8ee8356b032
out=$repo/_external/sqlite
[[ -f "$out/sqlite3.c" && -f "$out/sqlite3.h" ]] && { echo "SQLite already in $out"; exit 0; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
curl -fsSL -o "$work/sqlite.zip" "https://www.sqlite.org/2025/sqlite-amalgamation-$version.zip"
echo "$sha256  $work/sqlite.zip" | sha256sum -c --quiet
unzip -q "$work/sqlite.zip" -d "$work"
mkdir -p "$out"
cp "$work/sqlite-amalgamation-$version/sqlite3.c" "$work/sqlite-amalgamation-$version/sqlite3.h" "$out/"
echo "SQLite $version in $out"
