#!/usr/bin/env bash
# Starts the local Cast viewer server and opens it in its own window.
# Usage: tools/viewer/run_viewer.sh [--no-window] [extra query, e.g. "model=models/...cast&anim=..."]
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
ASSETS="${VIEWER_ASSETS:-$REPO/_external/viewer-out}"
PROFILE="$REPO/_external/viewer-profile"
PORT="${VIEWER_PORT:-8765}"

OPEN_WINDOW=1
QUERY=""
for arg in "$@"; do
  case "$arg" in
    --no-window) OPEN_WINDOW=0 ;;
    *) QUERY="$arg" ;;
  esac
done

# Pick a free port.
while (exec 3<>"/dev/tcp/127.0.0.1/$PORT") 2>/dev/null; do PORT=$((PORT + 1)); done

mkdir -p "$ASSETS" "$PROFILE"
python3 -I "$HERE/server.py" --port "$PORT" --assets "$ASSETS" &
SERVER=$!
trap 'kill $SERVER 2>/dev/null || true' EXIT INT TERM

for _ in $(seq 50); do
  (exec 3<>"/dev/tcp/127.0.0.1/$PORT") 2>/dev/null && break
  sleep 0.1
done

URL="http://127.0.0.1:$PORT/${QUERY:+?$QUERY}"
echo "Viewer at $URL (Ctrl+C to stop)"

if [ "$OPEN_WINDOW" = 1 ]; then
  BROWSER=""
  for b in chromium chromium-browser google-chrome-stable google-chrome brave; do
    command -v "$b" >/dev/null && { BROWSER="$b"; break; }
  done
  if [ -n "$BROWSER" ]; then
    # Dedicated profile = separate window that closes the viewer when closed.
    "$BROWSER" --user-data-dir="$PROFILE" --app="$URL" --class=avatarmp-viewer \
      --ozone-platform-hint=auto --no-first-run --no-default-browser-check \
      --window-size=1600,950 >/dev/null 2>&1 || true
    exit 0
  elif command -v firefox >/dev/null; then
    firefox --new-window "$URL" >/dev/null 2>&1 &
  else
    xdg-open "$URL" >/dev/null 2>&1 || true
  fi
fi
wait "$SERVER"
