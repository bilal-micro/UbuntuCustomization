#!/usr/bin/env bash
# restart-verity.sh — restart the full Verity stack.
#
# What it does:
#   1. (optional) rebuild + reinstall the C++ companion with --build
#   2. restart the verity-agent service (systemd --user, else venv uvicorn)
#   3. wait for 127.0.0.1:8765/health to come back
#   4. kill ALL theme-companion instances (clears duplicates) and relaunch ONE
#
# Usage:
#   ./restart-verity.sh              # restart agent + companion
#   ./restart-verity.sh --build      # rebuild companion first, then restart
#   ./restart-verity.sh --no-app     # restart only the agent service
#   ./restart-verity.sh --dry-run    # show actions without changing anything
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AGENT_DIR="$SCRIPT_DIR/agent"
INSTALL_DIR="$HOME/.local/share/verity-agent"
VENV_DIR="$INSTALL_DIR/.venv"
UNIT_FILE="${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user/verity-agent.service"
BIN="$HOME/.local/bin/theme-companion"
HEALTH_URL="http://127.0.0.1:8765/health"

BUILD=0
START_APP=1
DRY_RUN=0

usage() { sed -n '2,12p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

for arg in "$@"; do
  case "$arg" in
    --build)    BUILD=1 ;;
    --no-app)   START_APP=0 ;;
    --dry-run)  DRY_RUN=1 ;;
    -h|--help)  usage; exit 0 ;;
    *) echo "[restart-verity][ERROR] unknown option: $arg" >&2; exit 2 ;;
  esac
done

log() { echo "[restart-verity] $*"; }

wait_gone() {
  local name="$1" tries="${2:-40}"
  [[ "$DRY_RUN" -eq 1 ]] && return 0
  for _ in $(seq 1 "$tries"); do
    pgrep -x "$name" >/dev/null 2>&1 || return 0
    sleep 0.1
  done
  return 0
}

wait_health() {
  local tries="${1:-60}"
  if [[ "$DRY_RUN" -eq 1 ]]; then log "(dry-run) wait for $HEALTH_URL"; return 0; fi
  for _ in $(seq 1 "$tries"); do
    if curl -sf --max-time 1 "$HEALTH_URL" >/dev/null 2>&1; then
      log "Agent is healthy at $HEALTH_URL"
      return 0
    fi
    sleep 0.25
  done
  log "Agent did not become healthy in time; check: systemctl --user status verity-agent"
  return 1
}

restart_agent() {
  if [[ -f "$UNIT_FILE" ]] && command -v systemctl >/dev/null 2>&1; then
    log "Restarting verity-agent.service ..."
    if [[ "$DRY_RUN" -eq 1 ]]; then
      log "(dry-run) systemctl --user restart verity-agent.service"
      return 0
    fi
    systemctl --user daemon-reload 2>/dev/null || true
    systemctl --user restart verity-agent.service
    return 0
  fi

  log "No systemd unit found; restarting the agent process manually ..."
  if [[ "$DRY_RUN" -eq 1 ]]; then
    log "(dry-run) pkill -f 'uvicorn server:app' && relaunch from $VENV_DIR"
    return 0
  fi
  if [[ ! -x "$VENV_DIR/bin/python" || ! -f "$AGENT_DIR/server.py" ]]; then
    log "Agent venv/source missing — run $SCRIPT_DIR/install-verity.sh first."
    return 1
  fi
  pkill -f "uvicorn server:app" 2>/dev/null || true
  for _ in $(seq 1 30); do
    pgrep -f "uvicorn server:app" >/dev/null 2>&1 || break
    sleep 0.1
  done
  ( cd "$AGENT_DIR" && GDK_BACKEND=x11 nohup "$VENV_DIR/bin/python" \
      -m uvicorn server:app --host 127.0.0.1 --port 8765 >/dev/null 2>&1 & )
  return 0
}

restart_app() {
  if [[ -z "${DISPLAY:-}" && -z "${WAYLAND_DISPLAY:-}" ]]; then
    log "No graphical session (DISPLAY/WAYLAND_DISPLAY unset); skipping companion launch."
    return 0
  fi

  log "Stopping all theme-companion instances (clears duplicates) ..."
  if [[ "$DRY_RUN" -eq 1 ]]; then
    log "(dry-run) pkill -x theme-companion"
  else
    pkill -x "theme-companion" 2>/dev/null || true
  fi
  wait_gone theme-companion

  if [[ ! -x "$BIN" ]]; then
    log "Companion binary missing at $BIN — run: $SCRIPT_DIR/build.sh"
    return 1
  fi

  log "Launching companion: $BIN"
  if [[ "$DRY_RUN" -eq 1 ]]; then
    log "(dry-run) GDK_BACKEND=x11 nohup $BIN &"
    return 0
  fi
  GDK_BACKEND=x11 nohup "$BIN" >/dev/null 2>&1 &
  disown 2>/dev/null || true
  sleep 0.4
  local count
  count="$(pgrep -x theme-companion 2>/dev/null | wc -l | tr -d ' ')"
  log "Companion running instances: ${count:-0}"
}

if [[ "$BUILD" -eq 1 ]]; then
  log "Rebuilding companion ..."
  if [[ "$DRY_RUN" -eq 1 ]]; then
    log "(dry-run) $SCRIPT_DIR/build.sh"
  else
    chmod +x "$SCRIPT_DIR/build.sh"
    "$SCRIPT_DIR/build.sh"
  fi
fi

restart_agent
wait_health || true

if [[ "$START_APP" -eq 1 ]]; then
  restart_app || true
fi

[[ "$DRY_RUN" -eq 0 ]] && log "Done. Agent: $HEALTH_URL  |  App: $BIN"
exit 0
