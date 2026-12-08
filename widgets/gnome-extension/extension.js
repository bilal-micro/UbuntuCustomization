import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import GObject from 'gi://GObject';
import Meta from 'gi://Meta';
import St from 'gi://St';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';
import * as Util from 'resource:///org/gnome/shell/misc/util.js';

const CONFIG_DIR = GLib.build_filenamev([GLib.get_user_config_dir(), 'theme-switcher']);
const THEME_PATH = GLib.build_filenamev([CONFIG_DIR, 'widget-theme.json']);
const TODO_PATH = GLib.build_filenamev([CONFIG_DIR, 'todo.json']);
const RIGHT_WIDTH = 310;
const LEFT_WIDTH = 295;

const DEFAULT_THEME = {
    bg: '#1a1b26',
    bg_alt: '#16161e',
    bg_surface: '#292e42',
    fg: '#c0caf5',
    fg_muted: '#565f89',
    border: '#3b4261',
    accent: '#7aa2f7',
    accent_alt: '#bb9af7',
    success: '#9ece6a',
    warning: '#e0af68',
    error: '#f7768e',
    info: '#7dcfff',
};

function readText(path) {
    try {
        const [ok, bytes] = GLib.file_get_contents(path);
        if (!ok) return null;
        return new TextDecoder('utf-8').decode(bytes);
    } catch {
        return null;
    }
}

function writeText(path, text) {
    GLib.mkdir_with_parents(GLib.path_get_dirname(path), 0o755);
    GLib.file_set_contents(path, text);
}

function fmtRate(bps) {
    if (bps >= 1024 * 1024)
        return `${(bps / (1024 * 1024)).toFixed(1)} MB/s`;
    return `${(bps / 1024).toFixed(1)} KB/s`;
}

const WidgetsPanelToggle = GObject.registerClass(
class WidgetsPanelToggle extends PanelMenu.Button {
    _init(onToggle) {
        super._init(0.0, 'Theme Widgets Toggle', true);
        this._label = new St.Label({
            text: 'Widgets',
            y_align: Clutter.ActorAlign.CENTER,
        });
        this.add_child(this._label);
        this.connect('button-press-event', () => {
            onToggle();
            return Clutter.EVENT_STOP;
        });
    }
});

export default class ThemeWidgetsExtension extends Extension {
    enable() {
        this._theme = {...DEFAULT_THEME};
        this._themeMtime = 0;
        this._hidden = false;
        this._todos = [];
        this._editIdx = null;
        this._entryModal = null;
        this._prevCpu = this._readCpu();
        this._prevNet = this._readNet();
        this._prevNetTime = GLib.get_monotonic_time() / 1e6;

        // Move GNOME notification popups to top-left
        if (Main.messageTray?._bannerBin) {
            this._origBannerAlign = Main.messageTray._bannerBin.x_align;
            Main.messageTray._bannerBin.x_align = Clutter.ActorAlign.START;
        }

        // Top-Right Container (System & Clock + Scrollable Todo)
        this._rightBox = new St.BoxLayout({
            vertical: true,
            reactive: true,
            style: `width: ${RIGHT_WIDTH}px; spacing: 10px;`,
        });
        this._buildMonitorCard();
        this._buildTodoCard();
        this._rightBox.add_child(this._monCard);
        this._rightBox.add_child(this._todoCard);

        // Top-Left Container (System Monitor & Power Panel + Notifications List)
        this._leftBox = new St.BoxLayout({
            vertical: true,
            reactive: true,
            style: `width: ${LEFT_WIDTH}px; spacing: 10px;`,
        });
        this._buildPowerCard();
        this._buildNotifCard();
        this._leftBox.add_child(this._powerCard);
        this._leftBox.add_child(this._notifCard);

        // Place inside global.window_group so widgets stay UNDER all normal app windows,
        // while _trackActor keeps them clickable & scrollable above DING/wallpaper
        global.window_group.add_child(this._rightBox);
        global.window_group.add_child(this._leftBox);
        if (typeof Main.layoutManager._trackActor === 'function') {
            Main.layoutManager._trackActor(this._rightBox, {affectsInputRegion: true, trackFullscreen: true});
            Main.layoutManager._trackActor(this._leftBox, {affectsInputRegion: true, trackFullscreen: true});
        }

        this._positionContainers();
        this._restackUnderWindows();

        this._monitorsChangedId = Main.layoutManager.connect('monitors-changed', () => {
            this._positionContainers();
        });
        this._restackedId = global.display.connect('restacked', () => this._restackUnderWindows());
        this._winAddedId = global.window_group.connect('child-added', () => this._restackUnderWindows());

        this._traySourceAddedId = Main.messageTray.connect('source-added', () => this._renderNotifications());
        this._traySourceRemovedId = Main.messageTray.connect('source-removed', () => this._renderNotifications());

        this._panelBtn = new WidgetsPanelToggle(() => this._toggleVisible());
        Main.panel.addToStatusArea(this.uuid, this._panelBtn, 1, 'right');

        this._loadTodos();
        this._reloadTheme(true);
        this._tickStats();
        this._renderNotifications();

        this._statsTimerId = GLib.timeout_add_seconds(GLib.PRIORITY_DEFAULT, 1, () => {
            this._tickStats();
            return GLib.SOURCE_CONTINUE;
        });
        this._themeTimerId = GLib.timeout_add_seconds(GLib.PRIORITY_DEFAULT, 2, () => {
            this._reloadTheme(false);
            this._renderNotifications();
            return GLib.SOURCE_CONTINUE;
        });
    }

    disable() {
        this._releaseEntryModal();
        if (this._origBannerAlign !== undefined && Main.messageTray?._bannerBin)
            Main.messageTray._bannerBin.x_align = this._origBannerAlign;

        if (this._statsTimerId) {
            GLib.source_remove(this._statsTimerId);
            this._statsTimerId = null;
        }
        if (this._themeTimerId) {
            GLib.source_remove(this._themeTimerId);
            this._themeTimerId = null;
        }
        if (this._monitorsChangedId) {
            Main.layoutManager.disconnect(this._monitorsChangedId);
            this._monitorsChangedId = null;
        }
        if (this._restackedId) {
            global.display.disconnect(this._restackedId);
            this._restackedId = null;
        }
        if (this._winAddedId) {
            global.window_group.disconnect(this._winAddedId);
            this._winAddedId = null;
        }
        if (this._traySourceAddedId) {
            Main.messageTray.disconnect(this._traySourceAddedId);
            this._traySourceAddedId = null;
        }
        if (this._traySourceRemovedId) {
            Main.messageTray.disconnect(this._traySourceRemovedId);
            this._traySourceRemovedId = null;
        }
        if (this._panelBtn) {
            this._panelBtn.destroy();
            this._panelBtn = null;
        }
        for (const box of [this._rightBox, this._leftBox]) {
            if (!box) continue;
            if (typeof Main.layoutManager._untrackActor === 'function')
                Main.layoutManager._untrackActor(box);
            box.destroy();
        }
        this._rightBox = null;
        this._leftBox = null;
    }

    _restackUnderWindows() {
        if (!this._rightBox || !this._leftBox) return;
        const children = global.window_group.get_children();
        const firstNormal = children.find(
            c => c !== this._rightBox &&
                 c !== this._leftBox &&
                 c.meta_window &&
                 c.meta_window.window_type !== Meta.WindowType.DESKTOP
        );
        if (firstNormal) {
            global.window_group.set_child_below_sibling(this._rightBox, firstNormal);
            global.window_group.set_child_below_sibling(this._leftBox, firstNormal);
        } else {
            global.window_group.set_child_above_sibling(this._rightBox, null);
            global.window_group.set_child_above_sibling(this._leftBox, null);
        }
    }

    _positionContainers() {
        const mon = Main.layoutManager.primaryMonitor;
        if (!mon) return;
        const panelH = Main.panel.height || 32;
        const topY = mon.y + panelH + 14;
        if (this._rightBox)
            this._rightBox.set_position(Math.max(12, mon.x + mon.width - RIGHT_WIDTH - 20), topY);
        if (this._leftBox)
            this._leftBox.set_position(mon.x + 20, topY);
    }

    _toggleVisible() {
        this._hidden = !this._hidden;
        if (this._rightBox) this._rightBox.visible = !this._hidden;
        if (this._leftBox) this._leftBox.visible = !this._hidden;
        if (this._panelBtn?._label)
            this._panelBtn._label.text = this._hidden ? 'Widgets (Off)' : 'Widgets';
    }

    _acquireEntryModal() {
        if (!this._entryModal) {
            try {
                this._entryModal = Main.pushModal(this._todoEntry);
            } catch {
                this._entryModal = null;
            }
        }
        global.stage.set_key_focus(this._todoEntry.clutter_text);
    }

    _releaseEntryModal() {
        if (this._entryModal) {
            try {
                Main.popModal(this._entryModal);
            } catch {}
            this._entryModal = null;
        }
    }

    _buildPowerCard() {
        this._powerCard = new St.BoxLayout({vertical: true, reactive: true});
        this._powerHdr = new St.Label({text: 'SYSTEM & POWER'});
        this._powerCard.add_child(this._powerHdr);

        this._sysMonBtn = new St.Button({
            label: 'Open System Monitor',
            can_focus: true,
            reactive: true,
        });
        this._sysMonBtn.connect('clicked', () => {
            Util.spawnCommandLine('gnome-system-monitor');
        });
        this._powerCard.add_child(this._sysMonBtn);

        const pwrRow = new St.BoxLayout({vertical: false, style: 'spacing: 6px; margin-top: 4px;'});
        this._suspendBtn = new St.Button({label: 'Suspend', can_focus: true, reactive: true, x_expand: true});
        this._restartBtn = new St.Button({label: 'Restart', can_focus: true, reactive: true, x_expand: true});
        this._shutdownBtn = new St.Button({label: 'Shutdown', can_focus: true, reactive: true, x_expand: true});

        this._suspendBtn.connect('clicked', () => Util.spawnCommandLine('systemctl suspend'));
        this._restartBtn.connect('clicked', () => Util.spawnCommandLine('gnome-session-quit --reboot'));
        this._shutdownBtn.connect('clicked', () => Util.spawnCommandLine('gnome-session-quit --power-off'));

        pwrRow.add_child(this._suspendBtn);
        pwrRow.add_child(this._restartBtn);
        pwrRow.add_child(this._shutdownBtn);
        this._powerCard.add_child(pwrRow);
    }

    _buildNotifCard() {
        this._notifCard = new St.BoxLayout({vertical: true, reactive: true});
        const topRow = new St.BoxLayout({vertical: false});
        this._notifHdr = new St.Label({
            text: 'NOTIFICATIONS',
            x_expand: true,
            y_align: Clutter.ActorAlign.CENTER,
        });
        this._clearNotifBtn = new St.Button({label: 'Clear', can_focus: true, reactive: true});
        this._clearNotifBtn.connect('clicked', () => {
            for (const src of Main.messageTray.getSources())
                src.destroy();
            this._renderNotifications();
        });
        topRow.add_child(this._notifHdr);
        topRow.add_child(this._clearNotifBtn);
        this._notifCard.add_child(topRow);

        this._notifScroll = new St.ScrollView({
            hscrollbar_policy: St.PolicyType.NEVER,
            vscrollbar_policy: St.PolicyType.AUTOMATIC,
            overlay_scrollbars: true,
            enable_mouse_scrolling: true,
            reactive: true,
            style: 'max-height: 170px; height: 170px;',
        });
        this._notifListBox = new St.BoxLayout({vertical: true, style: 'spacing: 4px;'});
        this._notifScroll.set_child(this._notifListBox);
        this._notifCard.add_child(this._notifScroll);
    }

    _renderNotifications() {
        if (!this._notifListBox) return;
        this._notifListBox.destroy_all_children();
        const t = this._theme;
        const items = [];
        for (const src of Main.messageTray.getSources()) {
            for (const n of src.notifications) {
                items.push({
                    app: src.title || 'System',
                    title: n.title || '',
                    body: n.bannerBodyText || '',
                });
            }
        }
        if (items.length === 0) {
            this._notifListBox.add_child(new St.Label({
                text: 'No active notifications',
                style: `color: ${t.fg_muted}; font-size: 11px; padding: 4px 0;`,
            }));
            return;
        }
        for (const item of items.slice(-20).reverse()) {
            const box = new St.BoxLayout({
                vertical: true,
                style: `background-color: ${t.bg_surface}; border-radius: 8px; padding: 6px 8px;`,
            });
            const titleLbl = new St.Label({
                text: `${item.app}: ${item.title}`,
                style: `color: ${t.accent_alt}; font-weight: bold; font-size: 11px;`,
            });
            titleLbl.clutter_text.line_wrap = true;
            box.add_child(titleLbl);
            if (item.body) {
                const bodyLbl = new St.Label({
                    text: item.body,
                    style: `color: ${t.fg}; font-size: 11px;`,
                });
                bodyLbl.clutter_text.line_wrap = true;
                box.add_child(bodyLbl);
            }
            this._notifListBox.add_child(box);
        }
    }

    _buildMonitorCard() {
        this._monCard = new St.BoxLayout({vertical: true, reactive: true});
        const topRow = new St.BoxLayout({vertical: false});

        this._monHdr = new St.Label({
            text: 'SYSTEM & CLOCK',
            x_expand: true,
            y_align: Clutter.ActorAlign.CENTER,
        });
        this._hideBtn = new St.Button({label: 'Hide', can_focus: true, reactive: true});
        this._hideBtn.connect('clicked', () => this._toggleVisible());

        topRow.add_child(this._monHdr);
        topRow.add_child(this._hideBtn);
        this._monCard.add_child(topRow);

        this._lblClock = new St.Label({text: '00:00:00'});
        this._lblDate = new St.Label({text: ''});
        this._lblUptime = new St.Label({text: ''});
        this._lblCpu = new St.Label({text: 'CPU: 0%'});
        this._lblRam = new St.Label({text: 'RAM: 0%'});
        this._lblDisk = new St.Label({text: 'DISK (/): 0%'});
        this._lblNet = new St.Label({text: 'NET: ↓ 0.0 KB/s  ↑ 0.0 KB/s'});

        for (const w of [
            this._lblClock, this._lblDate, this._lblUptime,
            this._lblCpu, this._lblRam, this._lblDisk, this._lblNet,
        ])
            this._monCard.add_child(w);
    }

    _buildTodoCard() {
        this._todoCard = new St.BoxLayout({vertical: true, reactive: true});
        this._todoHdr = new St.Label({text: 'STICKY TODO LIST'});
        this._todoCard.add_child(this._todoHdr);

        const inputRow = new St.BoxLayout({vertical: false, style: 'spacing: 6px; margin: 6px 0;'});
        this._todoEntry = new St.Entry({
            hint_text: 'Add task & press Enter...',
            can_focus: true,
            reactive: true,
            x_expand: true,
        });
        this._todoEntry.connect('button-press-event', () => {
            this._acquireEntryModal();
            return Clutter.EVENT_STOP;
        });
        this._todoEntry.clutter_text.connect('key-press-event', (_actor, event) => {
            if (event.get_key_symbol() === Clutter.KEY_Escape) {
                this._editIdx = null;
                this._addBtn.label = '+';
                this._todoEntry.set_text('');
                this._releaseEntryModal();
                return Clutter.EVENT_STOP;
            }
            return Clutter.EVENT_PROPAGATE;
        });
        this._todoEntry.clutter_text.connect('activate', () => {
            this._saveEntryTodo();
            this._releaseEntryModal();
        });

        this._addBtn = new St.Button({label: '+', can_focus: true, reactive: true});
        this._addBtn.connect('clicked', () => {
            this._saveEntryTodo();
            this._releaseEntryModal();
        });

        inputRow.add_child(this._todoEntry);
        inputRow.add_child(this._addBtn);
        this._todoCard.add_child(inputRow);

        this._todoScroll = new St.ScrollView({
            hscrollbar_policy: St.PolicyType.NEVER,
            vscrollbar_policy: St.PolicyType.AUTOMATIC,
            overlay_scrollbars: true,
            enable_mouse_scrolling: true,
            reactive: true,
            style: 'max-height: 175px; height: 175px;',
        });
        this._todoListBox = new St.BoxLayout({vertical: true, style: 'spacing: 4px;'});
        this._todoScroll.set_child(this._todoListBox);
        this._todoCard.add_child(this._todoScroll);
    }

    _reloadTheme(force) {
        const file = Gio.File.new_for_path(THEME_PATH);
        let mtime = 0;
        if (file.query_exists(null)) {
            const info = file.query_info('time::modified', Gio.FileQueryInfoFlags.NONE, null);
            mtime = info.get_attribute_uint64('time::modified');
        }
        if (!force && mtime === this._themeMtime) return;
        this._themeMtime = mtime;

        const raw = readText(THEME_PATH);
        if (raw) {
            try {
                this._theme = {...DEFAULT_THEME, ...JSON.parse(raw)};
            } catch {
                this._theme = {...DEFAULT_THEME};
            }
        }
        this._applyThemeStyles();
    }

    _applyThemeStyles() {
        const t = this._theme;
        const cardStyle = `background-color: ${t.bg_alt}; border: 1px solid ${t.border}; border-radius: 14px; padding: 12px 14px; spacing: 5px;`;
        this._monCard.set_style(cardStyle);
        this._todoCard.set_style(cardStyle);
        this._powerCard.set_style(cardStyle);
        this._notifCard.set_style(cardStyle);

        const hdrStyle = `color: ${t.accent}; font-weight: bold; font-size: 11px;`;
        this._monHdr.set_style(hdrStyle);
        this._todoHdr.set_style(hdrStyle);
        this._powerHdr.set_style(hdrStyle);
        this._notifHdr.set_style(hdrStyle);

        const subBtnStyle = `background-color: ${t.bg_surface}; color: ${t.fg}; border: 1px solid ${t.border}; border-radius: 8px; padding: 5px 8px; font-size: 11px; font-weight: bold;`;
        this._sysMonBtn.set_style(`background-color: ${t.accent}; color: ${t.bg}; border-radius: 8px; padding: 6px 10px; font-size: 12px; font-weight: bold;`);
        this._suspendBtn.set_style(subBtnStyle);
        this._restartBtn.set_style(subBtnStyle);
        this._shutdownBtn.set_style(`background-color: ${t.bg_surface}; color: ${t.error}; border: 1px solid ${t.error}; border-radius: 8px; padding: 5px 8px; font-size: 11px; font-weight: bold;`);

        this._hideBtn.set_style(`background-color: ${t.bg_surface}; color: ${t.fg_muted}; border-radius: 6px; padding: 2px 8px; font-size: 11px;`);
        this._clearNotifBtn.set_style(`background-color: ${t.bg_surface}; color: ${t.fg_muted}; border-radius: 6px; padding: 2px 8px; font-size: 11px;`);
        this._lblClock.set_style(`color: ${t.fg}; font-family: monospace; font-weight: bold; font-size: 26px;`);
        this._lblDate.set_style(`color: ${t.info}; font-size: 12px; font-weight: bold;`);
        this._lblUptime.set_style(`color: ${t.fg_muted}; font-size: 11px; margin-bottom: 4px;`);

        const metricStyle = `color: ${t.fg}; font-family: monospace; font-size: 12px;`;
        this._lblCpu.set_style(metricStyle);
        this._lblRam.set_style(metricStyle);
        this._lblDisk.set_style(metricStyle);
        this._lblNet.set_style(`color: ${t.success}; font-family: monospace; font-size: 12px; margin-top: 2px;`);

        this._todoEntry.set_style(`background-color: ${t.bg_surface}; color: ${t.fg}; border: 1px solid ${t.border}; border-radius: 8px; padding: 4px 8px; font-size: 12px;`);
        this._addBtn.set_style(`background-color: ${t.accent}; color: ${t.bg}; border-radius: 8px; padding: 4px 10px; font-weight: bold;`);
        this._renderTodos();
        this._renderNotifications();
    }

    _readCpu() {
        const raw = readText('/proc/stat');
        if (!raw) return [1, 1];
        const parts = raw.split('\n')[0].trim().split(/\s+/).slice(1, 9).map(Number);
        const idle = (parts[3] || 0) + (parts[4] || 0);
        const total = parts.reduce((a, b) => a + (b || 0), 0);
        return [total, idle];
    }

    _cpuPercent() {
        const [tot, idle] = this._readCpu();
        const [pt, pi] = this._prevCpu;
        this._prevCpu = [tot, idle];
        const dt = tot - pt;
        const di = idle - pi;
        if (dt <= 0) return 0;
        return Math.max(0, Math.min(100, Math.round((100 * (dt - di)) / dt)));
    }

    _ramText() {
        const raw = readText('/proc/meminfo');
        if (!raw) return 'RAM: n/a';
        let tot = 1, avail = 0;
        for (const line of raw.split('\n')) {
            if (line.startsWith('MemTotal:')) tot = parseInt(line.split(/\s+/)[1], 10);
            else if (line.startsWith('MemAvailable:')) avail = parseInt(line.split(/\s+/)[1], 10);
        }
        const used = tot - avail;
        const pct = Math.round((100 * used) / tot);
        return `RAM: ${(used / 1048576).toFixed(1)}/${(tot / 1048576).toFixed(1)} GB (${pct}%)`;
    }

    _diskText() {
        try {
            const info = Gio.File.new_for_path('/').query_filesystem_info(
                'filesystem::size,filesystem::free',
                null
            );
            const tot = info.get_attribute_uint64('filesystem::size');
            const free = info.get_attribute_uint64('filesystem::free');
            const used = tot - free;
            const pct = tot > 0 ? Math.round((100 * used) / tot) : 0;
            return `DISK: ${Math.round(used / (1024 ** 3))}/${Math.round(tot / (1024 ** 3))} GB (${pct}%)`;
        } catch {
            return 'DISK: n/a';
        }
    }

    _uptimeText() {
        const raw = readText('/proc/uptime');
        if (!raw) return 'Up: n/a';
        const secs = Math.floor(parseFloat(raw.split(/\s+/)[0]));
        const d = Math.floor(secs / 86400);
        const h = Math.floor((secs % 86400) / 3600);
        const m = Math.floor((secs % 3600) / 60);
        return d > 0 ? `Up: ${d}d ${h}h ${m}m` : `Up: ${h}h ${m}m`;
    }

    _readNet() {
        const raw = readText('/proc/net/dev');
        if (!raw) return ['net', 0, 0];
        let rxTot = 0, txTot = 0, name = 'net';
        for (const line of raw.split('\n').slice(2)) {
            if (!line.includes(':')) continue;
            const [ifaceRaw, data] = line.split(':', 2);
            const iface = ifaceRaw.trim();
            if (iface === 'lo') continue;
            const cols = data.trim().split(/\s+/);
            const rx = parseInt(cols[0], 10) || 0;
            const tx = parseInt(cols[8], 10) || 0;
            if (rx > 0 || tx > 0) name = iface;
            rxTot += rx;
            txTot += tx;
        }
        return [name, rxTot, txTot];
    }

    _tickStats() {
        const now = GLib.DateTime.new_now_local();
        this._lblClock.text = now.format('%H:%M:%S');
        this._lblDate.text = now.format('%A, %b %d, %Y');
        this._lblUptime.text = this._uptimeText();
        this._lblCpu.text = `CPU: ${this._cpuPercent()}%`;
        this._lblRam.text = this._ramText();
        this._lblDisk.text = this._diskText();

        const tNow = GLib.get_monotonic_time() / 1e6;
        const [iface, rx, tx] = this._readNet();
        const [, prx, ptx] = this._prevNet;
        const dt = Math.max(0.1, tNow - this._prevNetTime);
        this._prevNet = [iface, rx, tx];
        this._prevNetTime = tNow;
        this._lblNet.text = `${iface}  ↓ ${fmtRate((rx - prx) / dt)}  ↑ ${fmtRate((tx - ptx) / dt)}`;
    }

    _loadTodos() {
        const raw = readText(TODO_PATH);
        if (raw) {
            try {
                this._todos = JSON.parse(raw);
                return;
            } catch {}
        }
        this._todos = [
            {text: 'Customize system theme', done: true},
            {text: 'Try Super+A (All Apps) & Super+1..9', done: false},
        ];
    }

    _saveTodos() {
        writeText(TODO_PATH, JSON.stringify(this._todos, null, 2));
    }

    _saveEntryTodo() {
        const txt = this._todoEntry.get_text().trim();
        if (!txt) return;
        if (this._editIdx !== null && this._todos[this._editIdx]) {
            this._todos[this._editIdx].text = txt;
            this._editIdx = null;
            this._addBtn.label = '+';
        } else {
            this._todos.push({text: txt, done: false});
        }
        this._todoEntry.set_text('');
        this._saveTodos();
        this._renderTodos();
    }

    _renderTodos() {
        if (!this._todoListBox) return;
        this._todoListBox.destroy_all_children();
        const t = this._theme;

        this._todos.forEach((item, idx) => {
            const row = new St.BoxLayout({vertical: false, style: 'spacing: 5px; padding: 2px 0;'});
            const chk = new St.Button({
                label: item.done ? '☑' : '☐',
                can_focus: true,
                reactive: true,
                style: `color: ${item.done ? t.success : t.accent}; font-size: 13px; padding: 0 2px;`,
            });
            chk.connect('clicked', () => {
                this._todos[idx].done = !this._todos[idx].done;
                this._saveTodos();
                this._renderTodos();
            });

            const lbl = new St.Label({
                text: item.text || '',
                x_expand: true,
                y_align: Clutter.ActorAlign.CENTER,
                style: `color: ${item.done ? t.fg_muted : t.fg}; font-size: 12px;`,
            });

            const editBtn = new St.Button({
                label: '✎',
                can_focus: true,
                reactive: true,
                style: `color: ${t.info}; font-size: 12px; padding: 0 3px;`,
            });
            editBtn.connect('clicked', () => {
                this._editIdx = idx;
                this._todoEntry.set_text(item.text || '');
                this._addBtn.label = 'Save';
                this._acquireEntryModal();
            });

            const del = new St.Button({
                label: '×',
                can_focus: true,
                reactive: true,
                style: `color: ${t.error}; font-weight: bold; font-size: 13px; padding: 0 4px;`,
            });
            del.connect('clicked', () => {
                if (this._editIdx === idx) {
                    this._editIdx = null;
                    this._addBtn.label = '+';
                    this._todoEntry.set_text('');
                }
                this._todos.splice(idx, 1);
                this._saveTodos();
                this._renderTodos();
            });

            row.add_child(chk);
            row.add_child(lbl);
            row.add_child(editBtn);
            row.add_child(del);
            this._todoListBox.add_child(row);
        });
    }
}
