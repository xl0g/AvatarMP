#!/usr/bin/env bash
# Fetches the Microsoft WebView2 SDK the launcher builds against into _external/webview2 (header and
# static loader, x64), from NuGet, checked against a known hash.
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
version=1.0.2903.40
sha256=ef128016dd1e51c59178c827ed5b8aa3322c57afa8675d930f8109505542ad74
out=$repo/_external/webview2
[[ -f "$out/WebView2.h" && -f "$out/WebView2LoaderStatic.lib" ]] && { echo "WebView2 SDK already in $out"; exit 0; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
curl -fsSL -o "$work/sdk.zip" "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/$version"
echo "$sha256  $work/sdk.zip" | sha256sum -c --quiet
mkdir -p "$work/sdk" "$out"
unzip -q "$work/sdk.zip" -d "$work/sdk"
cp "$work/sdk/build/native/include/WebView2.h" "$work/sdk/build/native/include/WebView2EnvironmentOptions.h" "$work/sdk/build/native/x64/WebView2LoaderStatic.lib" "$work/sdk/LICENSE.txt" "$out/"
echo "WebView2 SDK $version in $out"
