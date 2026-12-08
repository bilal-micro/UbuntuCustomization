#!/usr/bin/env python3
"""
Sticky Desktop Widgets for theme-switcher:
  Single top-right vertical container (prevents overlap on Wayland & X11):
    1. Clock (HH:MM:SS, Day/Date), Machine Uptime, CPU, RAM, Disk, Network Traffic (RX/TX)
    2. Persistent Sticky Todo List
  Includes collapse/hide toggle button + SIGUSR1 toggle support.
  Reads active palette from ~/.config/theme-switcher/widget-theme.json and hot-reloads on change.
"""

import json
import os
import signal
import time
from datetime import datetime
from pathlib import Path

import gi

gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
from gi.repository import Gdk, GLib, Gtk, Pango  # noqa: E402

CONFIG_DIR = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config")) / "theme-switcher"
THEME_FILE = CONFIG_DIR / "widget-theme.json"
TODO_FILE = CONFIG_DIR / "todo.json"

DEFAULT_THEME = {
    "name": "Tokyo Night",
    "bg": "#1a1b26",
    "bg_alt": "#16161e",
    "bg_surface": "#292e42",
    "fg": "#c0caf5",
    "fg_muted": "#565f89",
    "border": "#3b4261",
    "accent": "#7aa2f7",
    "accent_alt": "#bb9af7",
    "success": "#9ece6a",
    "warning": "#e0af68",
    "error": "#f7768e",
    "info": "#7dcfff",
}


def load_theme() -> dict:
    if THEME_FILE.exists():
        try:
            return {**DEFAULT_THEME, **json.loads(THEME_FILE.read_text(encoding="utf-8"))}
        except Exception:
            pass
    return dict(DEFAULT_THEME)


def build_css(t: dict) -> bytes:
    css = f"""
    window.ts-widget {{
        background-color: transparent;
    }}
    .ts-card {{
        background-color: {t['bg_alt']};
        border: 1px solid {t['border']};
        border-radius: 14px;
        padding: 12px 15px;
        color: {t['fg']};
    }}
    .ts-pill {{
        background-color: {t['bg_alt']};
        border: 1px solid {t['accent']};
        border-radius: 99px;
        padding: 4px 12px;
        color: {t['accent']};
        font-weight: bold;
        font-size: 11px;
    }}
    .ts-header {{
        color: {t['accent']};
        font-weight: bold;
        font-size: 11px;
        letter-spacing: 1px;
    }}
    .ts-icon-btn {{
        background-color: {t['bg_surface']};
        color: {t['fg_muted']};
        border: none;
        border-radius: 6px;
        padding: 1px 7px;
        font-size: 11px;
        font-weight: bold;
        min-height: 20px;
    }}
    .ts-icon-btn:hover {{
        color: {t['fg']};
        background-color: {t['border']};
    }}
    .ts-clock {{
        color: {t['fg']};
        font-family: monospace;
        font-weight: bold;
        font-size: 26px;
    }}
    .ts-date {{
        color: {t['info']};
        font-size: 12px;
        font-weight: 600;
    }}
    .ts-uptime {{
        color: {t['fg_muted']};
        font-size: 11px;
    }}
    .ts-metric-label {{
        color: {t['fg']};
        font-size: 12px;
        font-weight: 600;
    }}
    .ts-metric-val {{
        color: {t['accent_alt']};
        font-family: monospace;
        font-size: 12px;
    }}
    .ts-net {{
        color: {t['success']};
        font-family: monospace;
        font-size: 12px;
    }}
    progressbar trough {{
        background-color: {t['bg_surface']};
        border-radius: 6px;
        min-height: 6px;
    }}
    progressbar progress {{
        background-color: {t['accent']};
        border-radius: 6px;
        min-height: 6px;
    }}
    .ts-todo-entry {{
        background-color: {t['bg_surface']};
        color: {t['fg']};
        border: 1px solid {t['border']};
        border-radius: 8px;
        padding: 4px 8px;
        font-size: 12px;
    }}
    .ts-btn {{
        background-color: {t['accent']};
        color: {t['bg']};
        border: none;
        border-radius: 8px;
        padding: 4px 10px;
        font-weight: bold;
        font-size: 12px;
    }}
    .ts-del-btn {{
        background-color: transparent;
        color: {t['error']};
        border: none;
        padding: 0 4px;
        font-weight: bold;
    }}
    .ts-todo-done {{
        color: {t['fg_muted']};
    }}
    """
    return css.encode("utf-8")


class SystemStats:
    def __init__(self):
        self.prev_cpu = self._read_cpu()
        self.prev_net = self._read_net()
        self.prev_net_time = time.monotonic()

    @staticmethod
    def _read_cpu():
        with open("/proc/stat", "r", encoding="utf-8") as f:
            parts = f.readline().split()[1:]
        vals = [int(x) for x in parts[:8]]
        idle = vals[3] + vals[4]
        total = sum(vals)
        return total, idle

    def cpu_percent(self) -> float:
        total, idle = self._read_cpu()
        pt, pi = self.prev_cpu
        self.prev_cpu = (total, idle)
        dt = total - pt
        di = idle - pi
        if dt <= 0:
            return 0.0
        return max(0.0, min(100.0, 100.0 * (dt - di) / dt))

    @staticmethod
    def ram_usage():
        info = {}
        with open("/proc/meminfo", "r", encoding="utf-8") as f:
            for line in f:
                k, v = line.split(":", 1)
                info[k] = int(v.strip().split()[0])
        total_kb = info.get("MemTotal", 1)
        avail_kb = info.get("MemAvailable", 0)
        used_kb = total_kb - avail_kb
        pct = 100.0 * used_kb / total_kb
        return used_kb / 1048576.0, total_kb / 1048576.0, pct

    @staticmethod
    def disk_usage():
        st = os.statvfs("/")
        total = st.f_blocks * st.f_frsize
        free = st.f_bavail * st.f_frsize
        used = total - free
        pct = 100.0 * used / total if total else 0.0
        return used / (1024**3), total / (1024**3), pct

    @staticmethod
    def uptime_str() -> str:
        with open("/proc/uptime", "r", encoding="utf-8") as f:
            secs = int(float(f.readline().split()[0]))
        days, rem = divmod(secs, 86400)
        hours, rem = divmod(rem, 3600)
        mins, _ = divmod(rem, 60)
        if days > 0:
            return f"Up: {days}d {hours}h {mins}m"
        return f"Up: {hours}h {mins}m"

    @staticmethod
    def _read_net():
        rx_total = 0
        tx_total = 0
        iface_name = "net"
        with open("/proc/net/dev", "r", encoding="utf-8") as f:
            lines = f.readlines()[2:]
        for line in lines:
            if ":" not in line:
                continue
            iface, data = line.split(":", 1)
            iface = iface.strip()
            if iface == "lo":
                continue
            cols = data.split()
            rx = int(cols[0])
            tx = int(cols[8])
            if rx > 0 or tx > 0:
                iface_name = iface
            rx_total += rx
            tx_total += tx
        return iface_name, rx_total, tx_total

    def net_rates(self):
        now = time.monotonic()
        iface, rx, tx = self._read_net()
        _, prx, ptx = self.prev_net
        dt = max(0.1, now - self.prev_net_time)
        self.prev_net = (iface, rx, tx)
        self.prev_net_time = now
        return iface, (rx - prx) / dt, (tx - ptx) / dt


def fmt_rate(bps: float) -> str:
    if bps >= 1024 * 1024:
        return f"{bps / (1024 * 1024):.1f} MB/s"
    return f"{bps / 1024.0:.1f} KB/s"


class DesktopWidgetsApp:
    def __init__(self):
        CONFIG_DIR.mkdir(parents=True, exist_ok=True)
        self.stats = SystemStats()
        self.css_provider = Gtk.CssProvider()
        self.theme_mtime = 0.0
        self.hidden_mode = False
        self.apply_theme_if_needed(force=True)

        Gtk.StyleContext.add_provider_for_screen(
            Gdk.Screen.get_default(),
            self.css_provider,
            Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION,
        )

        # Single top-right window so cards stack cleanly and never cover each other
        display = Gdk.Display.get_default()
        mon = display.get_primary_monitor() or display.get_monitor(0)
        area = mon.get_workarea()
        self.widget_width = 308
        self.top_right_x = max(12, area.x + area.width - self.widget_width - 16)
        self.top_right_y = area.y + 12

        self.win = Gtk.Window(title="Theme Switcher Desktop Widgets")
        self.win.get_style_context().add_class("ts-widget")
        self.win.set_decorated(False)
        self.win.set_resizable(False)
        self.win.set_default_size(self.widget_width, -1)
        self.win.set_skip_taskbar_hint(True)
        self.win.set_skip_pager_hint(True)
        self.win.set_keep_below(True)
        self.win.set_type_hint(Gdk.WindowTypeHint.DESKTOP)
        self.win.set_gravity(Gdk.Gravity.NORTH_EAST)
        self.win.stick()

        screen = self.win.get_screen()
        visual = screen.get_rgba_visual()
        if visual and screen.is_composited():
            self.win.set_visual(visual)
            self.win.set_app_paintable(True)

        self.root_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        self.win.add(self.root_box)

        # Compact pill shown only when hidden
        self.pill_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=0)
        self.show_pill_btn = Gtk.Button(label="☰ Widgets ▾")
        self.show_pill_btn.get_style_context().add_class("ts-pill")
        self.show_pill_btn.connect("clicked", self.on_toggle_hide)
        self.pill_row.pack_end(self.show_pill_btn, False, False, 0)
        self.root_box.pack_start(self.pill_row, False, False, 0)

        # Main stack holding both cards vertically (never overlap)
        self.cards_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        self.cards_box.pack_start(self.build_monitor_card(), False, False, 0)
        self.cards_box.pack_start(self.build_todo_card(), False, False, 0)
        self.root_box.pack_start(self.cards_box, False, False, 0)

        self.win.move(self.top_right_x, self.top_right_y)
        self.win.show_all()
        self.pill_row.hide()

        GLib.timeout_add_seconds(1, self.tick_stats)
        GLib.timeout_add_seconds(2, self.check_theme_reload)
        GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, signal.SIGUSR1, self.on_sigusr1)

    def on_sigusr1(self):
        self.on_toggle_hide(None)
        return True

    def on_toggle_hide(self, _widget):
        self.hidden_mode = not self.hidden_mode
        if self.hidden_mode:
            self.cards_box.hide()
            self.pill_row.show_all()
            self.win.resize(1, 1)
        else:
            self.pill_row.hide()
            self.cards_box.show_all()
            self.win.resize(self.widget_width, 1)
        self.win.move(self.top_right_x, self.top_right_y)

    def _enable_drag(self, widget: Gtk.Widget):
        def on_press(_w, event):
            if event.button == 1:
                self.win.begin_move_drag(event.button, int(event.x_root), int(event.y_root), event.time)
            return False

        widget.add_events(Gdk.EventMask.BUTTON_PRESS_MASK)
        widget.connect("button-press-event", on_press)

    def apply_theme_if_needed(self, force: bool = False):
        mtime = THEME_FILE.stat().st_mtime if THEME_FILE.exists() else 0.0
        if force or mtime != self.theme_mtime:
            self.theme_mtime = mtime
            self.css_provider.load_from_data(build_css(load_theme()))

    def check_theme_reload(self):
        self.apply_theme_if_needed()
        return True

    def build_monitor_card(self) -> Gtk.Box:
        card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=7)
        card.get_style_context().add_class("ts-card")

        top_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
        hdr = Gtk.Label(label="SYSTEM & CLOCK")
        hdr.set_xalign(0)
        hdr.get_style_context().add_class("ts-header")
        self._enable_drag(hdr)

        hide_btn = Gtk.Button(label="Hide")
        hide_btn.get_style_context().add_class("ts-icon-btn")
        hide_btn.set_tooltip_text("Hide desktop widgets")
        hide_btn.connect("clicked", self.on_toggle_hide)

        top_row.pack_start(hdr, True, True, 0)
        top_row.pack_end(hide_btn, False, False, 0)
        card.pack_start(top_row, False, False, 0)

        self.lbl_clock = Gtk.Label(label="00:00:00")
        self.lbl_clock.set_xalign(0)
        self.lbl_clock.get_style_context().add_class("ts-clock")
        card.pack_start(self.lbl_clock, False, False, 0)

        self.lbl_date = Gtk.Label(label="")
        self.lbl_date.set_xalign(0)
        self.lbl_date.get_style_context().add_class("ts-date")
        card.pack_start(self.lbl_date, False, False, 0)

        self.lbl_uptime = Gtk.Label(label="")
        self.lbl_uptime.set_xalign(0)
        self.lbl_uptime.get_style_context().add_class("ts-uptime")
        card.pack_start(self.lbl_uptime, False, False, 2)

        self.cpu_val, self.cpu_bar = self._add_metric_row(card, "CPU")
        self.ram_val, self.ram_bar = self._add_metric_row(card, "RAM")
        self.disk_val, self.disk_bar = self._add_metric_row(card, "DISK (/)")

        self.lbl_net = Gtk.Label(label="NET ↓ 0.0 KB/s  ↑ 0.0 KB/s")
        self.lbl_net.set_xalign(0)
        self.lbl_net.get_style_context().add_class("ts-net")
        card.pack_start(self.lbl_net, False, False, 2)
        return card

    @staticmethod
    def _add_metric_row(parent: Gtk.Box, title: str):
        row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
        lbl = Gtk.Label(label=title)
        lbl.set_xalign(0)
        lbl.get_style_context().add_class("ts-metric-label")
        val = Gtk.Label(label="0%")
        val.set_xalign(1)
        val.get_style_context().add_class("ts-metric-val")
        row.pack_start(lbl, True, True, 0)
        row.pack_end(val, False, False, 0)
        parent.pack_start(row, False, False, 0)

        bar = Gtk.ProgressBar()
        parent.pack_start(bar, False, False, 0)
        return val, bar

    def tick_stats(self):
        now = datetime.now()
        self.lbl_clock.set_text(now.strftime("%H:%M:%S"))
        self.lbl_date.set_text(now.strftime("%A, %b %d, %Y"))
        self.lbl_uptime.set_text(self.stats.uptime_str())

        cpu = self.stats.cpu_percent()
        self.cpu_val.set_text(f"{cpu:.0f}%")
        self.cpu_bar.set_fraction(cpu / 100.0)

        r_used, r_tot, r_pct = self.stats.ram_usage()
        self.ram_val.set_text(f"{r_used:.1f}/{r_tot:.1f} GB ({r_pct:.0f}%)")
        self.ram_bar.set_fraction(r_pct / 100.0)

        d_used, d_tot, d_pct = self.stats.disk_usage()
        self.disk_val.set_text(f"{d_used:.0f}/{d_tot:.0f} GB ({d_pct:.0f}%)")
        self.disk_bar.set_fraction(d_pct / 100.0)

        iface, rx, tx = self.stats.net_rates()
        self.lbl_net.set_text(f"{iface}  ↓ {fmt_rate(rx)}  ↑ {fmt_rate(tx)}")
        return True

    def build_todo_card(self) -> Gtk.Box:
        card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=7)
        card.get_style_context().add_class("ts-card")

        hdr = Gtk.Label(label="STICKY TODO LIST")
        hdr.set_xalign(0)
        hdr.get_style_context().add_class("ts-header")
        self._enable_drag(hdr)
        card.pack_start(hdr, False, False, 0)

        add_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
        self.todo_entry = Gtk.Entry()
        self.todo_entry.set_placeholder_text("Add task & press Enter...")
        self.todo_entry.get_style_context().add_class("ts-todo-entry")
        self.todo_entry.connect("activate", self.on_add_todo)

        add_btn = Gtk.Button(label="+")
        add_btn.get_style_context().add_class("ts-btn")
        add_btn.connect("clicked", self.on_add_todo)

        add_row.pack_start(self.todo_entry, True, True, 0)
        add_row.pack_end(add_btn, False, False, 0)
        card.pack_start(add_row, False, False, 0)

        self.todo_list_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
        scroll = Gtk.ScrolledWindow()
        scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        scroll.set_propagate_natural_height(True)
        scroll.set_max_content_height(190)
        scroll.add(self.todo_list_box)
        card.pack_start(scroll, False, False, 0)

        self.todos = self.load_todos()
        self.render_todos()
        return card

    @staticmethod
    def load_todos():
        if TODO_FILE.exists():
            try:
                return json.loads(TODO_FILE.read_text(encoding="utf-8"))
            except Exception:
                pass
        return [
            {"text": "Customize system theme", "done": True},
            {"text": "Try Super+A (All Apps) & Super+1..9", "done": False},
        ]

    def save_todos(self):
        TODO_FILE.write_text(json.dumps(self.todos, indent=2), encoding="utf-8")

    def render_todos(self):
        for child in self.todo_list_box.get_children():
            self.todo_list_box.remove(child)

        for idx, item in enumerate(self.todos):
            row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=4)
            chk = Gtk.CheckButton()
            chk.set_active(bool(item.get("done", False)))
            chk.connect("toggled", self.on_toggle_todo, idx)

            lbl = Gtk.Label(label=item.get("text", ""))
            lbl.set_xalign(0)
            lbl.set_ellipsize(Pango.EllipsizeMode.END)
            if item.get("done"):
                lbl.get_style_context().add_class("ts-todo-done")

            del_btn = Gtk.Button(label="×")
            del_btn.get_style_context().add_class("ts-del-btn")
            del_btn.connect("clicked", self.on_delete_todo, idx)

            row.pack_start(chk, False, False, 0)
            row.pack_start(lbl, True, True, 0)
            row.pack_end(del_btn, False, False, 0)
            self.todo_list_box.pack_start(row, False, False, 0)

        self.todo_list_box.show_all()

    def on_add_todo(self, _widget):
        txt = self.todo_entry.get_text().strip()
        if not txt:
            return
        self.todos.append({"text": txt, "done": False})
        self.todo_entry.set_text("")
        self.save_todos()
        self.render_todos()

    def on_toggle_todo(self, btn, idx: int):
        if 0 <= idx < len(self.todos):
            self.todos[idx]["done"] = btn.get_active()
            self.save_todos()
            self.render_todos()

    def on_delete_todo(self, _btn, idx: int):
        if 0 <= idx < len(self.todos):
            self.todos.pop(idx)
            self.save_todos()
            self.render_todos()


def main():
    signal.signal(signal.SIGINT, signal.SIG_DFL)
    DesktopWidgetsApp()
    Gtk.main()


if __name__ == "__main__":
    main()
