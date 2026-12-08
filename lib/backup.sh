#!/usr/bin/env bash
# lib/backup.sh — Safe backup, restore, and managed-block file editing

CONFIG_STATE_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/theme-switcher"
BACKUP_ROOT="$CONFIG_STATE_DIR/backups"

# Initialize a backup session directory for this run
init_backup_session() {
  if [[ "${DRY_RUN:-0}" -eq 1 ]]; then
    CURRENT_BACKUP_DIR="$BACKUP_ROOT/dry-run"
    return 0
  fi
  local ts
  ts="$(date +%Y%m%d-%H%M%S)"
  CURRENT_BACKUP_DIR="$BACKUP_ROOT/$ts"
  mkdir -p "$CURRENT_BACKUP_DIR"
  : > "$CURRENT_BACKUP_DIR/manifest.tsv"
}

# Backup an existing file before modifying it
backup_file() {
  local target="$1"
  [[ -e "$target" ]] || return 0
  if [[ "${DRY_RUN:-0}" -eq 1 ]]; then
    log_dry "Would backup $target"
    return 0
  fi
  [[ -n "${CURRENT_BACKUP_DIR:-}" ]] || init_backup_session

  local rel="${target#/}"
  local dest="$CURRENT_BACKUP_DIR/files/$rel"
  mkdir -p "$(dirname "$dest")"
  cp -a "$target" "$dest"
  printf '%s\t%s\n' "$target" "$dest" >> "$CURRENT_BACKUP_DIR/manifest.tsv"
}

# Write content to a target file safely (creates parent dirs, backs up existing)
write_managed_file() {
  local target="$1"
  local content="$2"
  if [[ "${DRY_RUN:-0}" -eq 1 ]]; then
    log_dry "Would write $target"
    return 0
  fi
  mkdir -p "$(dirname "$target")"
  if [[ -e "$target" ]]; then
    backup_file "$target"
  fi
  printf '%s\n' "$content" > "$target"
}

# Insert or replace a marked block inside an existing config file
# Usage: upsert_managed_block <file> <start_marker> <end_marker> <block_content>
upsert_managed_block() {
  local target="$1"
  local start_marker="$2"
  local end_marker="$3"
  local block_content="$4"

  if [[ "${DRY_RUN:-0}" -eq 1 ]]; then
    log_dry "Would update managed block in $target"
    return 0
  fi

  mkdir -p "$(dirname "$target")"
  if [[ -e "$target" ]]; then
    backup_file "$target"
  else
    : > "$target"
  fi

  local tmp
  tmp="$(mktemp)"
  awk -v start="$start_marker" -v end="$end_marker" '
    $0 == start { skipping = 1; next }
    $0 == end   { skipping = 0; next }
    !skipping   { print }
  ' "$target" > "$tmp"

  {
    cat "$tmp"
    # Ensure trailing newline before appending block if file non-empty
    if [[ -s "$tmp" ]] && [[ -n "$(tail -c 1 "$tmp")" ]]; then
      printf '\n'
    fi
    printf '%s\n%s\n%s\n' "$start_marker" "$block_content" "$end_marker"
  } > "$target"

  rm -f "$tmp"
}

# List available backup snapshots
list_backups() {
  if [[ ! -d "$BACKUP_ROOT" ]]; then
    log_warn "No backups found in $BACKUP_ROOT"
    return 1
  fi
  local found=0
  for dir in "$BACKUP_ROOT"/*/; do
    [[ -d "$dir" ]] || continue
    local name count=0
    name="$(basename "$dir")"
    if [[ -f "$dir/manifest.tsv" ]]; then
      count="$(wc -l < "$dir/manifest.tsv")"
    fi
    printf '  %s (%s files)\n' "$name" "$count"
    found=1
  done
  [[ "$found" -eq 1 ]] || log_warn "No backups found in $BACKUP_ROOT"
}

# Restore the latest (or specified) backup snapshot
restore_backup() {
  local snapshot="${1:-}"
  if [[ ! -d "$BACKUP_ROOT" ]]; then
    log_err "No backup directory found at $BACKUP_ROOT"
    return 1
  fi

  if [[ -z "$snapshot" ]]; then
    snapshot="$(ls -1 "$BACKUP_ROOT" 2>/dev/null | sort -r | head -n 1)"
  fi

  if [[ -z "$snapshot" ]] || [[ ! -f "$BACKUP_ROOT/$snapshot/manifest.tsv" ]]; then
    log_err "Backup snapshot not found: ${snapshot:-<none>}"
    return 1
  fi

  log_info "Restoring backup snapshot: $snapshot"
  while IFS=$'\t' read -r orig saved; do
    [[ -n "$orig" && -n "$saved" ]] || continue
    if [[ -e "$saved" ]]; then
      if [[ "${DRY_RUN:-0}" -eq 1 ]]; then
        log_dry "Would restore $orig from $saved"
      else
        mkdir -p "$(dirname "$orig")"
        cp -a "$saved" "$orig"
        log_ok "Restored $orig"
      fi
    fi
  done < "$BACKUP_ROOT/$snapshot/manifest.tsv"
}
