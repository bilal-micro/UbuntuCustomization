#!/usr/bin/env bash
# lib/ui.sh — Terminal UI helpers, color conversion, palette preview, and interactive menus

# Reset & basic styles
C_RESET=$'\033[0m'
C_BOLD=$'\033[1m'
C_DIM=$'\033[2m'
C_ITALIC=$'\033[3m'
C_UNDERLINE=$'\033[4m'

# Convert #RRGGBB to "R;G;B"
hex_to_rgb() {
  local hex="${1#\#}"
  printf "%d;%d;%d" "0x${hex:0:2}" "0x${hex:2:2}" "0x${hex:4:2}"
}

# Truecolor foreground / background escape sequences
fg_hex() {
  local rgb
  rgb="$(hex_to_rgb "$1")"
  printf '\033[38;2;%sm' "$rgb"
}

bg_hex() {
  local rgb
  rgb="$(hex_to_rgb "$1")"
  printf '\033[48;2;%sm' "$rgb"
}

# Print a colored swatch block
swatch() {
  local hex="$1"
  local label="${2:-}"
  printf '%s  %s' "$(bg_hex "$hex")" "$C_RESET"
  if [[ -n "$label" ]]; then
    printf ' %s' "$label"
  fi
}

log_info() {
  printf '%s[INFO]%s %s\n' $'\033[1;34m' "$C_RESET" "$*"
}

log_ok() {
  printf '%s[ OK ]%s %s\n' $'\033[1;32m' "$C_RESET" "$*"
}

log_warn() {
  printf '%s[WARN]%s %s\n' $'\033[1;33m' "$C_RESET" "$*"
}

log_err() {
  printf '%s[ERR ]%s %s\n' $'\033[1;31m' "$C_RESET" "$*" >&2
}

log_dry() {
  printf '%s[DRY ]%s %s\n' $'\033[1;35m' "$C_RESET" "$*"
}

print_banner() {
  printf '\n%s' "$C_BOLD"
  printf '╔══════════════════════════════════════════════════════════════╗\n'
  printf '║           SYSTEM & TERMINAL THEME CUSTOMIZER (SSH)           ║\n'
  printf '╚══════════════════════════════════════════════════════════════╝\n'
  printf '%s\n' "$C_RESET"
}

# Preview a loaded theme's palette, prompt, and status bar in the terminal
preview_loaded_theme() {
  local bg_seq fg_seq acc_seq acc2_seq ok_seq warn_seq err_seq info_seq surf_seq muted_seq
  bg_seq="$(bg_hex "$BG")"
  surf_seq="$(bg_hex "$BG_SURFACE")"
  fg_seq="$(fg_hex "$FG")"
  muted_seq="$(fg_hex "$FG_MUTED")"
  acc_seq="$(fg_hex "$ACCENT")"
  acc2_seq="$(fg_hex "$ACCENT_ALT")"
  ok_seq="$(fg_hex "$SUCCESS")"
  warn_seq="$(fg_hex "$WARNING")"
  err_seq="$(fg_hex "$ERROR")"
  info_seq="$(fg_hex "$INFO")"

  printf '\n%s%s Theme Preview: %s (%s) %s\n' "$C_BOLD" "$acc_seq" "$THEME_NAME" "$THEME_VARIANT" "$C_RESET"
  printf '%s%s%s\n\n' "$muted_seq" "$THEME_DESC" "$C_RESET"

  # Swatch strip
  printf '  Palette: '
  swatch "$BG"
  swatch "$BG_SURFACE"
  swatch "$FG"
  swatch "$ACCENT"
  swatch "$ACCENT_ALT"
  swatch "$SUCCESS"
  swatch "$WARNING"
  swatch "$ERROR"
  swatch "$INFO"
  printf '\n\n'

  # Simulated terminal card
  printf '  %s%s  user@host %s%s ~/projects/app %s%s main* %s\n' \
    "$bg_seq" "$acc_seq$C_BOLD" "$surf_seq" "$fg_seq" "$bg_seq" "$ok_seq" "$C_RESET"
  printf '  %s%s  ❯ %s%sgit status %s# clean themed prompt%s\n' \
    "$bg_seq" "$acc2_seq$C_BOLD" "$fg_seq" "$muted_seq" "$C_RESET"

  # Simulated tmux / waybar status bar
  printf '\n  Status Bar:\n'
  printf '  %s%s %s %s%s 1:zsh*  2:vim %s%s  MEM 42%%  CPU 8%%  %s %s\n\n' \
    "$(bg_hex "$ACCENT")" "$(fg_hex "$BG")$C_BOLD" "$THEME_ID" \
    "$surf_seq" "$fg_seq" \
    "$(bg_hex "$BG_ALT")" "$info_seq" "$(date +%H:%M)" "$C_RESET"
}

print_shortcuts_catalog() {
  printf '\n%s╔══════════════════════════════════════════════════════════════╗%s\n' "$C_BOLD" "$C_RESET"
  printf '%s║               SHORTCUTS & COMMANDS CATALOG                   ║%s\n' "$C_BOLD" "$C_RESET"
  printf '%s╚══════════════════════════════════════════════════════════════╝%s\n' "$C_BOLD" "$C_RESET"
  printf '  %sDesktop & App Navigation:%s\n' "$C_BOLD" "$C_RESET"
  printf '    %-24s %s\n' "Super + 1..9" "Switch to / launch pinned dock app 1..9"
  printf '    %-24s %s\n' "Super + A" "Open All Apps grid"
  printf '    %-24s %s\n' "Super + S" "Open Overview & Workspaces"
  printf '    %-24s %s\n' "Super + Tab / Alt + Tab" "Switch between open applications"
  printf '    %-24s %s\n' "Alt + ~ (grave)" "Switch windows of the current application"
  printf '    %-24s %s\n' "Ctrl+Alt+Left / Right" "Move between workspaces (or Super+PgUp/PgDn)"
  printf '    %-24s %s\n' "Top Bar -> Widgets" "Hide / show top-right desktop widgets"
  printf '\n  %sEnhanced Shell Commands:%s\n' "$C_BOLD" "$C_RESET"
  printf '    %-24s %s\n' "ls / ll / la" "Colorized listing with dirs first & file types"
  printf '    %-24s %s\n' "ff <name> [dir]" "Themed recursive file finder (find wrapper)"
  printf '    %-24s %s\n' "psg <query>" "Colorized running process search (ps + grep)"
  printf '\n'
}
