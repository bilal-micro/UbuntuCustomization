#!/usr/bin/env bash
# install-verity.sh — One-command installer for the local Verity screen-aware device assistant.
#
# Installs: C++ Verity companion, offline Piper voice, the Python "verity-agent" service,
# and a systemd --user unit. Idempotent; safe to re-run.
#
# Usage:
#   ./install-verity.sh                 # full install
#   ./install-verity.sh --skip-apt      # skip system package install (no sudo)
#   ./install-verity.sh --with-vision   # also pull an offline Ollama vision model
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AGENT_DIR="$SCRIPT_DIR/agent"
INSTALL_DIR="$HOME/.local/share/verity-agent"
VENV_DIR="$INSTALL_DIR/.venv"
UNIT_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user"
UNIT_FILE="$UNIT_DIR/verity-agent.service"
BIN_DIR="$HOME/.local/bin"

SKIP_APT=0
WITH_VISION=0
for arg in "$@"; do
  case "$arg" in
    --skip-apt) SKIP_APT=1 ;;
    --with-vision) WITH_VISION=1 ;;
    -h|--help) grep '^#' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
  esac
done

log()  { echo "[verity] $*"; }
fail() { echo "[verity][ERROR] $*" >&2; exit 1; }

# 1. System dependencies -----------------------------------------------------
if [[ "$SKIP_APT" -eq 0 ]]; then
  if sudo -n true 2>/dev/null || [[ -t 0 ]]; then
    log "Installing system dependencies (sudo apt)..."
    sudo apt-get update
    sudo apt-get install -y \
      libgtk-3-dev libcurl4-openssl-dev pkg-config \
      tesseract-ocr gnome-screenshot \
      python3-venv python3-dev \
      grim slurp ydotool 2>/dev/null || \
      log "Some optional capture/input packages could not be installed; continuing."
  else
    log "sudo requires a password; skipping apt. Re-run with a terminal or --skip-apt."
  fi
else
  log "Skipping apt install (--skip-apt)."
fi

# 2. Build & install the C++ companion --------------------------------------
log "Building Verity companion (C++)..."
chmod +x "$SCRIPT_DIR/build.sh"
if "$SCRIPT_DIR/build.sh"; then
  log "Companion installed at $BIN_DIR/theme-companion"
else
  log "C++ build failed (missing dev headers?). The Python agent will still be installed."
fi

# 3. Offline local neural voice (Piper) --------------------------------------
log "Installing offline Piper voice..."
if [[ -x "$SCRIPT_DIR/install-local-voice.sh" || -f "$SCRIPT_DIR/install-local-voice.sh" ]]; then
  chmod +x "$SCRIPT_DIR/install-local-voice.sh"
  "$SCRIPT_DIR/install-local-voice.sh" || log "Piper voice install failed; TTS will fall back to spd-say."
fi

# 3b. Live-CDP browser launcher ---------------------------------------------
mkdir -p "$BIN_DIR"
if [[ -f "$SCRIPT_DIR/verity-browser-cdp.sh" ]]; then
  install -m 0755 "$SCRIPT_DIR/verity-browser-cdp.sh" "$BIN_DIR/verity-browser-cdp"
  log "Installed live-CDP browser launcher at $BIN_DIR/verity-browser-cdp"
fi

# 4. Python agent venv -------------------------------------------------------
log "Creating Python venv at $VENV_DIR ..."
mkdir -p "$INSTALL_DIR"
python3 -m venv "$VENV_DIR"
"$VENV_DIR/bin/pip" install --upgrade pip >/dev/null
log "Installing agent requirements..."
"$VENV_DIR/bin/pip" install -r "$AGENT_DIR/requirements.txt"
log "Installing Playwright Chromium (best-effort)..."
"$VENV_DIR/bin/playwright" install chromium || log "Playwright Chromium install skipped/failed."

# 5. systemd --user service -------------------------------------------------
log "Installing systemd user service..."
mkdir -p "$UNIT_DIR"
cat > "$UNIT_FILE" <<EOF
[Unit]
Description=Verity Agent (local screen/device assistant)
After=network.target

[Service]
Type=simple
WorkingDirectory=$AGENT_DIR
ExecStart=$VENV_DIR/bin/python -m uvicorn server:app --host 127.0.0.1 --port 8765
Restart=on-failure
RestartSec=2
Environment=PYTHONUNBUFFERED=1
PassEnvironment=DISPLAY WAYLAND_DISPLAY XDG_RUNTIME_DIR XAUTHORITY XDG_SESSION_TYPE

[Install]
WantedBy=default.target
EOF

if command -v systemctl >/dev/null 2>&1; then
  systemctl --user daemon-reload 2>/dev/null || true
  systemctl --user enable --now verity-agent.service 2>/dev/null || \
    log "Could not enable service automatically; run: systemctl --user enable --now verity-agent.service"
fi

# 6. Optional offline vision model -----------------------------------------
if [[ "$WITH_VISION" -eq 1 ]]; then
  if command -v ollama >/dev/null 2>&1; then
    log "Pulling offline vision model qwen2.5vl:3b ..."
    ollama pull qwen2.5vl:3b || log "Vision model pull failed."
  else
    log "Ollama not found; skipping vision model pull."
  fi
fi

log "Done."
log "- Agent service: 127.0.0.1:8765 (systemctl --user status verity-agent)"
log "- Auth token:    ${XDG_CONFIG_HOME:-$HOME/.config}/theme-switcher/agent-token"
log "- Launch app:    $BIN_DIR/theme-companion"
log "Set your vision model to a multimodal one (e.g. deepseek-v4.1-flash via OpenCode) in the Keys panel."
