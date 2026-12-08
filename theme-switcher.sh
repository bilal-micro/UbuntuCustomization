#!/usr/bin/env bash
# theme-switcher.sh — Interactive SSH & Local System Theme Customizer
set -euo pipefail

SOURCE="${BASH_SOURCE[0]}"
while [[ -L "$SOURCE" ]]; do
  DIR="$(cd -P "$(dirname "$SOURCE")" && pwd)"
  SOURCE="$(readlink "$SOURCE")"
  [[ "$SOURCE" != /* ]] && SOURCE="$DIR/$SOURCE"
done
SCRIPT_DIR="$(cd -P "$(dirname "$SOURCE")" && pwd)"

source "$SCRIPT_DIR/lib/ui.sh"
source "$SCRIPT_DIR/lib/backup.sh"
source "$SCRIPT_DIR/lib/appliers.sh"

DRY_RUN=0
THEMES_DIR="$SCRIPT_DIR/themes"

declare -a THEME_FILES=()
declare -a THEME_IDS=()

load_theme_index() {
  THEME_FILES=()
  THEME_IDS=()
  local f
  for f in "$THEMES_DIR"/*.sh; do
    [[ -f "$f" ]] || continue
    THEME_FILES+=("$f")
    THEME_IDS+=("$(basename "$f" .sh)")
  done
}

load_theme_by_id() {
  local id="$1"
  local f="$THEMES_DIR/$id.sh"
  if [[ ! -f "$f" ]]; then
    log_err "Theme '$id' not found in $THEMES_DIR"
    return 1
  fi
  # shellcheck disable=SC1090
  source "$f"
}

usage() {
  cat <<EOF
Usage: $(basename "$0") [OPTIONS]

Interactive mode (default when no action flags are passed):
  $(basename "$0")

Options:
  --list                     List available themes and system components
  --preview <theme-id>       Preview a theme's colors, prompt, and status bar
  --theme <theme-id>         Apply the specified theme non-interactively
  --components <list|all>    Comma-separated components (default: all)
                             Valid: ${COMPONENT_IDS[*]}
  --dry-run                  Show actions without modifying any files
  --install-extras           Install Ubuntu makeover packages (gnome-shell-extensions,
                             papirus-icon-theme, fonts-jetbrains-mono, tmux, fzf)
  --widgets-toggle           Toggle hide/show of the sticky desktop widgets
  --shortcuts                Show the catalog of desktop shortcuts & enhanced commands
  --reset-desktop            Reset GNOME wallpaper, dock, and theme to Ubuntu defaults
  --backups                  List available backup snapshots
  --restore [snapshot]       Restore the latest (or named) backup snapshot
  -h, --help                 Show this help message
EOF
}

cmd_list() {
  print_banner
  printf '%sAvailable Themes:%s\n' "$C_BOLD" "$C_RESET"
  local id
  for id in "${THEME_IDS[@]}"; do
    load_theme_by_id "$id"
    printf '  '
    swatch "$BG"
    swatch "$ACCENT"
    swatch "$ACCENT_ALT"
    swatch "$SUCCESS"
    swatch "$ERROR"
    printf '  %-18s %s(%s)%s — %s\n' "$THEME_ID" "$C_DIM" "$THEME_VARIANT" "$C_RESET" "$THEME_DESC"
  done

  printf '\n%sSystem Components:%s\n' "$C_BOLD" "$C_RESET"
  local c
  for c in "${COMPONENT_IDS[@]}"; do
    printf '  %-10s : %-58s [%s]\n' "$c" "$(component_label "$c")" "$(component_status "$c")"
  done
  printf '\n'
}

apply_selected() {
  local theme_id="$1"
  shift
  local components=("$@")

  load_theme_by_id "$theme_id"
  init_backup_session

  log_info "Applying theme: $THEME_NAME ($THEME_ID)"
  [[ "$DRY_RUN" -eq 1 ]] && log_warn "Dry-run mode enabled — no files will be modified"

  local c
  for c in "${components[@]}"; do
    apply_component "$c"
  done

  if [[ "$DRY_RUN" -eq 0 ]]; then
    printf '%s\n' "$THEME_ID" > "$CONFIG_STATE_DIR/current-theme"
    printf '\n'
    log_ok "Done! Backup saved to: $CURRENT_BACKUP_DIR"
    log_info "Run 'source ~/.bashrc' (or open a new SSH/terminal session) to activate shell/banner changes."
  fi
}

interactive_select_theme() {
  print_banner
  printf '%sSelect a Theme (or action):%s\n\n' "$C_BOLD" "$C_RESET"

  local i=1 id
  for id in "${THEME_IDS[@]}"; do
    load_theme_by_id "$id"
    printf '  %s%2d)%s ' "$C_BOLD" "$i" "$C_RESET"
    swatch "$BG"
    swatch "$ACCENT"
    swatch "$ACCENT_ALT"
    swatch "$SUCCESS"
    swatch "$WARNING"
    swatch "$ERROR"
    printf '  %-18s %s[%s]%s %s\n' "$THEME_NAME" "$C_DIM" "$THEME_VARIANT" "$C_RESET" "$THEME_DESC"
    ((i++))
  done

  printf '\n  %s m)%s Install makeover extras (Shell Themes, Papirus Icons, JetBrains Mono, tmux, fzf)\n' "$C_BOLD" "$C_RESET"
  printf '  %s d)%s Reset GNOME desktop & dock to Ubuntu defaults\n' "$C_BOLD" "$C_RESET"
  printf '  %s r)%s Restore config files from backup\n' "$C_BOLD" "$C_RESET"
  printf '  %s q)%s Quit\n\n' "$C_BOLD" "$C_RESET"

  local choice
  while true; do
    read -r -p "Enter choice [1-${#THEME_IDS[@]}, m, d, r, q]: " choice
    case "$choice" in
      q|Q) exit 0 ;;
      m|M)
        install_makeover_extras
        interactive_select_theme
        return 0
        ;;
      d|D)
        reset_desktop_defaults
        exit 0
        ;;
      r|R)
        printf '\nAvailable backups:\n'
        list_backups || return 1
        read -r -p "Enter snapshot name (or press Enter for latest): " snap
        restore_backup "$snap"
        exit 0
        ;;
      ''|*[!0-9]*)
        log_warn "Invalid selection. Enter a number 1-${#THEME_IDS[@]}, 'r', or 'q'."
        ;;
      *)
        if (( choice >= 1 && choice <= ${#THEME_IDS[@]} )); then
          SELECTED_THEME="${THEME_IDS[$((choice - 1))]}"
          return 0
        fi
        log_warn "Number out of range (1-${#THEME_IDS[@]})."
        ;;
    esac
  done
}

interactive_select_components() {
  local -A enabled=()
  local c
  for c in "${COMPONENT_IDS[@]}"; do
    enabled["$c"]=1
  done

  while true; do
    printf '\n%sSelect Components to Theme:%s\n\n' "$C_BOLD" "$C_RESET"
    local i=1 mark
    for c in "${COMPONENT_IDS[@]}"; do
      [[ "${enabled[$c]}" -eq 1 ]] && mark="${C_BOLD}[x]${C_RESET}" || mark="[ ]"
      printf '  %2d) %s %-10s — %s (%s%s%s)\n' \
        "$i" "$mark" "$c" "$(component_label "$c")" "$C_DIM" "$(component_status "$c")" "$C_RESET"
      ((i++))
    done

    printf '\n  Commands: [1-%d] toggle | [a] select all | [n] select none | [Enter] apply | [q] cancel\n' "${#COMPONENT_IDS[@]}"
    local input
    read -r -p "> " input

    case "$input" in
      "")
        SELECTED_COMPONENTS=()
        for c in "${COMPONENT_IDS[@]}"; do
          [[ "${enabled[$c]}" -eq 1 ]] && SELECTED_COMPONENTS+=("$c")
        done
        if [[ ${#SELECTED_COMPONENTS[@]} -eq 0 ]]; then
          log_warn "No components selected."
          continue
        fi
        return 0
        ;;
      q|Q) exit 0 ;;
      a|A)
        for c in "${COMPONENT_IDS[@]}"; do enabled["$c"]=1; done
        ;;
      n|N)
        for c in "${COMPONENT_IDS[@]}"; do enabled["$c"]=0; done
        ;;
      *[!0-9]*)
        log_warn "Invalid input."
        ;;
      *)
        if (( input >= 1 && input <= ${#COMPONENT_IDS[@]} )); then
          c="${COMPONENT_IDS[$((input - 1))]}"
          enabled["$c"]=$(( 1 - enabled["$c"] ))
        else
          log_warn "Number out of range."
        fi
        ;;
    esac
  done
}

main() {
  load_theme_index

  local action="interactive"
  local theme_arg=""
  local components_arg="all"
  local restore_arg=""

  while [[ $# -gt 0 ]]; do
    case "$1" in
      --list)
        action="list"
        shift
        ;;
      --preview)
        action="preview"
        theme_arg="${2:-}"
        shift 2
        ;;
      --theme)
        action="apply"
        theme_arg="${2:-}"
        shift 2
        ;;
      --components)
        components_arg="${2:-all}"
        shift 2
        ;;
      --dry-run)
        DRY_RUN=1
        shift
        ;;
      --install-extras)
        install_makeover_extras
        shift
        ;;
      --widgets-toggle)
        action="widgets_toggle"
        shift
        ;;
      --shortcuts)
        action="shortcuts"
        shift
        ;;
      --reset-desktop)
        action="reset_desktop"
        shift
        ;;
      --backups)
        action="backups"
        shift
        ;;
      --restore)
        action="restore"
        restore_arg="${2:-}"
        [[ -n "${2:-}" && "${2:-}" != --* ]] && shift 2 || shift 1
        ;;
      -h|--help)
        usage
        exit 0
        ;;
      *)
        log_err "Unknown option: $1"
        usage
        exit 1
        ;;
    esac
  done

  case "$action" in
    list)
      cmd_list
      ;;
    preview)
      [[ -n "$theme_arg" ]] || { log_err "--preview requires a theme id"; exit 1; }
      load_theme_by_id "$theme_arg"
      preview_loaded_theme
      ;;
    backups)
      list_backups
      ;;
    restore)
      restore_backup "$restore_arg"
      ;;
    reset_desktop)
      reset_desktop_defaults
      ;;
    shortcuts)
      print_shortcuts_catalog
      ;;
    widgets_toggle)
      if pgrep -f "desktop-widgets.py" >/dev/null 2>&1; then
        pkill -USR1 -f "desktop-widgets.py"
        log_ok "Toggled sticky desktop widgets visibility"
      else
        log_warn "Sticky desktop widgets are not running. Start them with: $0 --theme <id> --components widgets"
      fi
      ;;
    apply)
      [[ -n "$theme_arg" ]] || { log_err "--theme requires a theme id"; exit 1; }
      local -a comps=()
      if [[ "$components_arg" == "all" ]]; then
        comps=("${COMPONENT_IDS[@]}")
      else
        IFS=',' read -r -a comps <<< "$components_arg"
      fi
      apply_selected "$theme_arg" "${comps[@]}"
      ;;
    interactive)
      interactive_select_theme
      load_theme_by_id "$SELECTED_THEME"
      preview_loaded_theme
      interactive_select_components
      apply_selected "$SELECTED_THEME" "${SELECTED_COMPONENTS[@]}"
      ;;
  esac
}

main "$@"
