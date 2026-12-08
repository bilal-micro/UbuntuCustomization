#!/usr/bin/env bash
# verity-browser-cdp.sh — launch the default Chromium-family browser with CDP enabled on the
# Verity agent profile, so the agent attaches live to the same window/tabs/cookies/sessions.
#
# Chromium 136+ refuses --remote-debugging-port on the *default* user-data-dir, so this uses
# the agent profile (which the agent keeps in sync with your main profile's cookies/sessions).
set -euo pipefail

PORT="${VERITY_CDP_PORT:-9222}"
PROFILE="${VERITY_BROWSER_PROFILE:-$HOME/snap/brave/common/verity-agent-profile}"
EXE="${VERITY_BROWSER_EXE:-}"

if [[ -z "$EXE" ]]; then
  desktop_name="$(xdg-settings get default-web-browser 2>/dev/null | sed 's/\.desktop$//' || true)"
  for candidate in "$desktop_name" brave brave-browser google-chrome google-chrome-stable chromium chromium-browser microsoft-edge; do
    [[ -z "$candidate" ]] && continue
    if found="$(command -v "$candidate" 2>/dev/null)"; then
      EXE="$found"
      break
    fi
  done
fi

if [[ -z "$EXE" ]]; then
  echo "[verity-browser-cdp] no Chromium-family default browser found" >&2
  exit 1
fi

mkdir -p "$PROFILE"

if curl -sf --max-time 1 "http://127.0.0.1:${PORT}/json/version" >/dev/null 2>&1; then
  echo "[verity-browser-cdp] already running on :$PORT"
  exit 0
fi

LOCK="${XDG_RUNTIME_DIR:-/tmp}/verity-browser-cdp-${PORT}.lock"
exec 9>"$LOCK"
if ! flock -n 9; then
  echo "[verity-browser-cdp] launch already in progress on :$PORT"
  exit 0
fi

echo "[verity-browser-cdp] launching $EXE (CDP :$PORT, profile $PROFILE)"
exec "$EXE" \
  --remote-debugging-port="$PORT" \
  --user-data-dir="$PROFILE" \
  --no-first-run \
  --no-default-browser-check \
  --disable-features=Translate \
  about:blank
