#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

if ! pkg-config --exists gtk+-3.0 libcurl; then
  echo "[INFO] Installing C++ build dependencies (libgtk-3-dev, libcurl4-openssl-dev)..."
  sudo apt-get update && sudo apt-get install -y libgtk-3-dev libcurl4-openssl-dev pkg-config
fi

make -j"$(nproc)"
mkdir -p "$HOME/.local/bin"
cp -f "$SCRIPT_DIR/theme-companion" "$HOME/.local/bin/theme-companion"
chmod +x "$HOME/.local/bin/theme-companion"
echo "[ OK ] Built and installed: $HOME/.local/bin/theme-companion"
