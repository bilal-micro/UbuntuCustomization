# System & Terminal Theme Customizer (`theme-switcher.sh`)

An interactive Bash script designed for **SSH sessions and local Linux systems** to uniformly theme your shell, prompt, status bars, terminal emulators, editors, desktop/GTK environment, and SSH login banner from a single menu.

## Features

- **8 Built-in Color Palettes**:
  - `catppuccin-mocha` (Dark)
  - `catppuccin-latte` (Light)
  - `tokyo-night` (Dark)
  - `dracula` (Dark)
  - `nord` (Dark)
  - `gruvbox-dark` (Dark)
  - `one-dark` (Dark)
  - `rose-pine` (Dark)
- **Live Terminal Preview**: Renders truecolor swatches, a simulated prompt, and a simulated status bar before applying.
- **Selective Component Toggling**:
  - `shell` — Bash/Zsh `PS1`/`PROMPT` with Git branch & exit-code badge, `LS_COLORS`, `GREP_COLORS`, `FZF_DEFAULT_OPTS`, and colored man pages (`LESS_TERMCAP_*`)
  - `tmux` — Styled `tmux` status bar, window tabs, and pane borders (auto-reloads active tmux sessions)
  - `starship` — `~/.config/starship.toml` palette & modules
  - `terminal` — Kitty, Alacritty, GNOME Terminal (`gsettings`), and `.Xresources`
  - `editors` — Vim & Neovim color configurations
  - `bars` — Waybar (`theme-switcher.css`), Polybar (`theme-switcher.ini`), and Rofi (`theme-switcher.rasi`)
  - `desktop` — GNOME `color-scheme` & `accent-color`, GTK3/GTK4 CSS variables, and XFCE
  - `motd` — Sleek themed SSH system status banner (hostname, uptime, load, IP, RAM, disk)
- **Safe Backups & Rollback**: Automatically snapshots every modified file into `~/.config/theme-switcher/backups/<timestamp>/` and edits existing RC files only inside `# >>> theme-switcher >>>` blocks.

## Usage

```bash
chmod +x /home/micro/customization/theme-switcher.sh

# Interactive menu (recommended)
./theme-switcher.sh

# List all themes and detected system components
./theme-switcher.sh --list

# Preview a theme in the terminal
./theme-switcher.sh --preview tokyo-night

# Non-interactive apply (with optional dry-run)
./theme-switcher.sh --theme catppuccin-mocha --components shell,tmux,motd --dry-run
./theme-switcher.sh --theme catppuccin-mocha --components all

# Restore the latest backup
./theme-switcher.sh --restore
```

## Verity Assistant

The `widgets/cpp-assistant/` Verity stack (C++ `theme-companion` GUI + `verity-agent` systemd --user service) ships with a manual shutdown script that also turns off login auto-start:

```bash
cd widgets/cpp-assistant

# Close the GUI and stop + disable the agent service (no auto-start next login)
./close-verity.sh

# Close the GUI only, keep the agent service running
./close-verity.sh --keep-agent

# Show actions without changing anything
./close-verity.sh --dry-run
```
