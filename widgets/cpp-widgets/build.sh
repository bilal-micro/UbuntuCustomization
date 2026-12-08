#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

make -j"$(nproc)"
mkdir -p "$HOME/.local/bin"
cp -f "$SCRIPT_DIR/theme-widgets" "$HOME/.local/bin/theme-widgets"
chmod +x "$HOME/.local/bin/theme-widgets"
echo "[ OK ] Built and installed: $HOME/.local/bin/theme-widgets"
