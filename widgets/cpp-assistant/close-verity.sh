#!/usr/bin/env bash
# close-verity.sh — close the Verity stack and turn OFF its login auto-start.
#
# What it does:
#   1. stops the C++ Verity GUI companion (theme-companion)
#   2. disables its GNOME autostart entry (~/.config/autostart/theme-companion.desktop)
#   3. disables + stops the verity-agent.service (systemd --user), else kills uvicorn
#
# This script is meant to be run MANUALLY. It never registers itself to run
# automatically; instead it REMOVES Verity's own auto-start.
#
# Usage:
#   ./close-verity.sh                 # close GUI + stop & disable the agent service
#   ./close-verity.sh --keep-agent    # close GUI only; keep the agent service running
#   ./close-verity.sh --dry-run       # show actions without changing anything
set -euo pipefail

AUTOSTART_DESKTOP="${XDG_CONFIG_HOME:-$HOME/.config}/autostart/theme-companion.desktop"
UNIT_FILE="${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user/verity-agent.service"

KEEP_AGENT=0
DRY_RUN=0

usage() { sed -n '2,15p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

for arg in "$@"; do
  case "$arg" in
    --keep-agent) KEEP_AGENT=1 ;;
    --dry-run)    DRY_RUN=1 ;;
    -h|--help)    usage; exit 0 ;;
    *) echo "[close-verity][ERROR] unknown option: $arg" >&2; exit 2 ;;
  esac
done

log() { echo "[close-verity] $*"; }

wait_gone() {
  local name="$1" tries="${2:-40}"
  [[ "$DRY_RUN" -eq 1 ]] && return 0
  for _ in $(seq 1 "$tries"); do
    pgrep -x "$name" >/dev/null 2>&1 || return 0
    sleep 0.1
  done
  return 0
}

close_gui() {
  log "Closing Verity GUI companion (theme-companion) ..."
  if [[ "$DRY_RUN" -eq 1 ]]; then
    log "(dry-run) pkill -x theme-companion"
    return 0
  fi
  pkill -x "theme-companion" 2>/dev/null || true
  wait_gone theme-companion
  local count
  count="$(pgrep -x theme-companion 2>/dev/null | wc -l | tr -d ' ')"
  log "Companion running instances: ${count:-0}"
}

disable_gui_autostart() {
  local f="$AUTOSTART_DESKTOP"
  if [[ ! -f "$f" ]]; then
    log "No autostart entry at $f (GUI auto-start already off)."
    return 0
  fi
  if [[ "$DRY_RUN" -eq 1 ]]; then
    log "(dry-run) disable autostart entry: $f"
    return 0
  fi
  if grep -qi '^X-GNOME-Autostart-enabled=' "$f"; then
    sed -i 's/^X-GNOME-Autostart-enabled=.*/X-GNOME-Autostart-enabled=false/I' "$f"
  else
    printf '\nX-GNOME-Autostart-enabled=false\n' >> "$f"
  fi
  if grep -qi '^Hidden=' "$f"; then
    sed -i 's/^Hidden=.*/Hidden=true/I' "$f"
  else
    printf 'Hidden=true\n' >> "$f"
  fi
  log "Disabled GUI auto-start: $f"
}

stop_agent() {
  log "Stopping and disabling verity-agent service ..."
  if [[ "$DRY_RUN" -eq 1 ]]; then
    if [[ -f "$UNIT_FILE" ]]; then
      log "(dry-run) systemctl --user disable --now verity-agent.service"
    else
      log "(dry-run) pkill -f 'uvicorn server:app'"
    fi
    return 0
  fi

  if [[ -f "$UNIT_FILE" ]] && command -v systemctl >/dev/null 2>&1; then
    systemctl --user disable --now verity-agent.service 2>/dev/null || \
      log "systemctl could not disable the unit (it may already be off)."
    return 0
  fi

  pkill -f "uvicorn server:app" 2>/dev/null || true
  for _ in $(seq 1 30); do
    pgrep -f "uvicorn server:app" >/dev/null 2>&1 || break
    sleep 0.1
  done
  log "Stopped agent process (no systemd unit present)."
}

close_gui
disable_gui_autostart

if [[ "$KEEP_AGENT" -eq 1 ]]; then
  log "Keeping the agent service running (--keep-agent)."
else
  stop_agent
fi

if [[ "$DRY_RUN" -eq 1 ]]; then
  log "(dry-run) no changes applied."
else
  log "Done. Verity is closed and will not auto-start on next login."
  log "To re-enable later: set X-GNOME-Autostart-enabled=true / remove Hidden in"
  log "  $AUTOSTART_DESKTOP  (use install-verity.sh or restart-verity.sh)."
fi
exit 0
