#!/usr/bin/env bash
# install-local-voice.sh — Install offline local neural TTS (Piper + ONNX voice model)
set -euo pipefail

VOICE_DIR="$HOME/.local/share/piper-voices"
PIPER_HOME="$HOME/.local/share/piper"
BIN_DIR="$HOME/.local/bin"
mkdir -p "$VOICE_DIR" "$BIN_DIR"

log() { echo "[voice] $*"; }

# 1. Install a standalone Piper binary (preferred: self-contained + libs bundled).
if [[ ! -x "$PIPER_HOME/piper" && ! -x "$BIN_DIR/piper" ]]; then
  log "Downloading standalone Piper binary..."
  if curl -fsSL "https://github.com/rhasspy/piper/releases/latest/download/piper_linux_x86_64.tar.gz" -o /tmp/piper.tar.gz; then
    mkdir -p "$HOME/.local/share"
    tar -xzf /tmp/piper.tar.gz -C "$HOME/.local/share/"
    rm -f /tmp/piper.tar.gz
  else
    log "Standalone download failed; trying pip (piper-tts)..."
    pip3 install --user --break-system-packages piper-tts 2>/dev/null || pip3 install --user piper-tts
  fi
fi

if [[ -x "$PIPER_HOME/piper" ]]; then
  ln -sf "$PIPER_HOME/piper" "$BIN_DIR/piper"
fi

# 2. Download the local voice model (en_US-lessac-medium).
MODEL_URL="https://huggingface.co/rhasspy/piper-voices/resolve/v1.0.0/en/en_US/lessac/medium/en_US-lessac-medium.onnx"
CFG_URL="${MODEL_URL}.json"
if [[ ! -f "$VOICE_DIR/en_US-lessac-medium.onnx" ]]; then
  log "Downloading local neural voice model (en_US-lessac-medium)..."
  curl -fsSL "$MODEL_URL" -o "$VOICE_DIR/en_US-lessac-medium.onnx"
  curl -fsSL "$CFG_URL" -o "$VOICE_DIR/en_US-lessac-medium.onnx.json"
fi

# 3. Smoke-test synthesis + playback (PipeWire/PulseAudio via aplay/paplay).
PIPER_BIN="$BIN_DIR/piper"
[[ -x "$PIPER_BIN" ]] || PIPER_BIN="piper"
if command -v "$PIPER_BIN" >/dev/null 2>&1 || [[ -x "$PIPER_BIN" ]]; then
  if echo 'Hello, I am Verity!' | "$PIPER_BIN" --model "$VOICE_DIR/en_US-lessac-medium.onnx" --output_file /tmp/verity_voice_test.wav >/dev/null 2>&1; then
    if command -v paplay >/dev/null 2>&1; then
      paplay /tmp/verity_voice_test.wav >/dev/null 2>&1 || true
    elif command -v aplay >/dev/null 2>&1; then
      aplay -q /tmp/verity_voice_test.wav >/dev/null 2>&1 || true
    fi
    log "Voice synthesis verified (/tmp/verity_voice_test.wav)."
  else
    log "Piper installed but synthesis test failed; check the binary/model paths."
  fi
fi

log "Local offline neural voice ready at: $VOICE_DIR/en_US-lessac-medium.onnx"
log "Test it with: echo 'Hello, I am Verity!' | $BIN_DIR/piper --model $VOICE_DIR/en_US-lessac-medium.onnx --output_file /tmp/test.wav && aplay /tmp/test.wav"
