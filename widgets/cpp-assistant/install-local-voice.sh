#!/usr/bin/env bash
# install-local-voice.sh — Install offline local neural TTS (Piper + ONNX voice model)
set -euo pipefail

VOICE_DIR="$HOME/.local/share/piper-voices"
BIN_DIR="$HOME/.local/bin"
mkdir -p "$VOICE_DIR" "$BIN_DIR"

echo "[INFO] Installing local offline neural TTS (piper-tts)..."
if command -v pip3 >/dev/null 2>&1; then
  pip3 install --user --break-system-packages piper-tts 2>/dev/null || pip3 install --user piper-tts
fi

if ! command -v piper >/dev/null 2>&1 && [[ ! -x "$HOME/.local/bin/piper" ]]; then
  echo "[INFO] Downloading standalone Piper binary..."
  curl -fsSL "https://github.com/rhasspy/piper/releases/latest/download/piper_linux_x86_64.tar.gz" -o /tmp/piper.tar.gz
  tar -xzf /tmp/piper.tar.gz -C "$HOME/.local/share/"
  ln -sf "$HOME/.local/share/piper/piper" "$BIN_DIR/piper"
  rm -f /tmp/piper.tar.gz
fi

MODEL_URL="https://huggingface.co/rhasspy/piper-voices/resolve/v1.0.0/en/en_US/lessac/medium/en_US-lessac-medium.onnx"
CFG_URL="https://huggingface.co/rhasspy/piper-voices/resolve/v1.0.0/en/en_US/lessac/medium/en_US-lessac-medium.onnx.json"

if [[ ! -f "$VOICE_DIR/en_US-lessac-medium.onnx" ]]; then
  echo "[INFO] Downloading local neural voice model (en_US-lessac-medium)..."
  curl -fsSL "$MODEL_URL" -o "$VOICE_DIR/en_US-lessac-medium.onnx"
  curl -fsSL "$CFG_URL" -o "$VOICE_DIR/en_US-lessac-medium.onnx.json"
fi

echo "[ OK ] Local offline neural voice ready at: $VOICE_DIR/en_US-lessac-medium.onnx"
echo "[INFO] Test it with: echo 'Hello, I am Verity!' | $BIN_DIR/piper --model $VOICE_DIR/en_US-lessac-medium.onnx --output_file /tmp/test.wav && aplay /tmp/test.wav"
