#include "../../cpp-assistant/src/json_mini.hpp"
#include "../../cpp-assistant/src/single_instance.hpp"

#include <gdk/gdk.h>
#include <gtk/gtk.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

struct ThemeColors {
    std::string bg         = "#1a1b26";
    std::string bg_alt     = "#16161e";
    std::string bg_surface = "#292e42";
    std::string fg         = "#c0caf5";
    std::string fg_muted   = "#565f89";
    std::string border     = "#3b4261";
    std::string accent     = "#7aa2f7";
    std::string accent_alt = "#bb9af7";
    std::string success    = "#9ece6a";
    std::string warning    = "#e0af68";
    std::string error      = "#f7768e";
    std::string info       = "#7dcfff";
};

struct TodoItem {
    std::string text;
    bool done = false;
};

static std::string config_dir() {
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    std::string base = xdg ? std::string(xdg) : (std::string(std::getenv("HOME") ? std::getenv("HOME") : "/tmp") + "/.config");
    return base + "/theme-switcher";
}

static std::string read_file_str(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return {};
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

static void spawn_bg(const char* cmd) {
    GError* err = nullptr;
    g_spawn_command_line_async(cmd, &err);
    if (err) g_error_free(err);
}

struct WidgetsState {
    GtkWidget* right_win = nullptr;
    GtkWidget* left_win = nullptr;
    GtkWidget* right_cards = nullptr;
    GtkWidget* pill_btn = nullptr;
    GtkWidget* hide_btn = nullptr;

    // Monitor labels & bars
    GtkWidget* lbl_clock = nullptr;
    GtkWidget* lbl_date = nullptr;
    GtkWidget* lbl_uptime = nullptr;
    GtkWidget* lbl_cpu = nullptr;
    GtkWidget* bar_cpu = nullptr;
    GtkWidget* lbl_ram = nullptr;
    GtkWidget* bar_ram = nullptr;
    GtkWidget* lbl_disk = nullptr;
    GtkWidget* bar_disk = nullptr;
    GtkWidget* lbl_net = nullptr;

    // Todo
    GtkWidget* todo_entry = nullptr;
    GtkWidget* todo_add_btn = nullptr;
    GtkWidget* todo_list_box = nullptr;
    std::vector<TodoItem> todos;
    int edit_idx = -1;

    // Notifications
    GtkWidget* notif_list_box = nullptr;
    std::vector<std::pair<std::string, std::string>> notifs;

    // Stats state
    unsigned long long prev_cpu_tot = 0, prev_cpu_idle = 0;
    unsigned long long prev_rx = 0, prev_tx = 0;
    gint64 prev_net_us = 0;

    // Theme
    GtkCssProvider* css = nullptr;
    ThemeColors theme;
    time_t theme_mtime = 0;
    bool hidden_mode = false;
};

static WidgetsState g_w;

static void position_windows() {
    GdkDisplay* disp = gdk_display_get_default();
    GdkMonitor* mon = disp ? gdk_display_get_primary_monitor(disp) : nullptr;
    if (!mon && disp) mon = gdk_display_get_monitor(disp, 0);
    if (!mon) return;

    GdkRectangle area{};
    gdk_monitor_get_workarea(mon, &area);
    int top_y = area.y + 14;

    if (g_w.left_win) {
        gtk_window_move(GTK_WINDOW(g_w.left_win), area.x + 18, top_y);
    }
    if (g_w.right_win) {
        int rw = 0, rh = 0;
        gtk_window_get_size(GTK_WINDOW(g_w.right_win), &rw, &rh);
        if (rw < 50) rw = 310;
        gtk_window_move(GTK_WINDOW(g_w.right_win), std::max(area.x + 12, area.x + area.width - rw - 18), top_y);
    }
}

static void load_theme_colors() {
    std::string path = config_dir() + "/widget-theme.json";
    struct stat st{};
    if (stat(path.c_str(), &st) == 0) {
        if (st.st_mtime == g_w.theme_mtime) return;
        g_w.theme_mtime = st.st_mtime;
        auto m = json_mini::parse_flat_object(read_file_str(path));
        auto get = [&](const char* k, std::string& dst) {
            if (m.count(k) && !m[k].empty()) dst = m[k];
        };
        get("bg", g_w.theme.bg);
        get("bg_alt", g_w.theme.bg_alt);
        get("bg_surface", g_w.theme.bg_surface);
        get("fg", g_w.theme.fg);
        get("fg_muted", g_w.theme.fg_muted);
        get("border", g_w.theme.border);
        get("accent", g_w.theme.accent);
        get("accent_alt", g_w.theme.accent_alt);
        get("success", g_w.theme.success);
        get("warning", g_w.theme.warning);
        get("error", g_w.theme.error);
        get("info", g_w.theme.info);
    }

    const auto& t = g_w.theme;
    std::string css =
        "window.ts-w-win { background-color: transparent; }\n"
        ".ts-w-card { background-color: " + t.bg_alt + "; border: 1.5px solid " + t.border + "; border-radius: 16px; padding: 13px 15px; color: " + t.fg + "; box-shadow: 0 6px 20px rgba(0,0,0,0.4); }\n"
        ".ts-w-hdr { color: " + t.accent + "; font-weight: 800; font-size: 11px; letter-spacing: 1px; }\n"
        ".ts-w-clock { color: " + t.fg + "; font-family: monospace; font-weight: bold; font-size: 26px; }\n"
        ".ts-w-date { color: " + t.info + "; font-size: 12px; font-weight: bold; }\n"
        ".ts-w-muted { color: " + t.fg_muted + "; font-size: 11px; }\n"
        ".ts-w-lbl { color: " + t.fg + "; font-size: 12px; font-weight: bold; }\n"
        ".ts-w-val { color: " + t.accent_alt + "; font-family: monospace; font-size: 11px; }\n"
        ".ts-w-net { color: " + t.success + "; font-family: monospace; font-size: 12px; }\n"
        "progressbar trough { background-color: " + t.bg_surface + "; border-radius: 6px; min-height: 6px; }\n"
        "progressbar progress { background-color: " + t.accent + "; border-radius: 6px; min-height: 6px; }\n"
        ".ts-w-btn { background-image: none; background-color: " + t.bg_surface + "; color: " + t.fg + "; border: 1px solid " + t.border + "; border-radius: 9px; padding: 5px 10px; min-height: 26px; font-size: 11px; font-weight: bold; }\n"
        ".ts-w-btn:hover { background-color: " + t.border + "; border-color: " + t.accent + "; color: " + t.accent + "; }\n"
        ".ts-w-btn:active { background-color: " + t.accent + "; color: " + t.bg + "; }\n"
        ".ts-w-primary { background-image: none; background-color: " + t.accent + "; color: " + t.bg + "; border: none; border-radius: 9px; padding: 6px 12px; min-height: 28px; font-size: 12px; font-weight: bold; }\n"
        ".ts-w-primary:hover { background-color: " + t.accent_alt + "; }\n"
        ".ts-w-primary:active { opacity: 0.75; }\n"
        ".ts-w-danger { background-image: none; background-color: " + t.bg_surface + "; color: " + t.error + "; border: 1px solid " + t.error + "; border-radius: 9px; padding: 5px 10px; min-height: 26px; font-size: 11px; font-weight: bold; }\n"
        ".ts-w-danger:hover { background-color: " + t.error + "; color: " + t.bg + "; }\n"
        ".ts-w-danger:active { opacity: 0.75; }\n"
        ".ts-w-entry { background-image: none; background-color: " + t.bg_surface + "; color: " + t.fg + "; border: 1px solid " + t.border + "; border-radius: 9px; padding: 5px 9px; font-size: 12px; }\n"
        ".ts-w-entry:focus { border-color: " + t.accent + "; }\n"
        ".ts-w-pill { background-image: none; background-color: " + t.bg_alt + "; color: " + t.accent + "; border: 1.5px solid " + t.accent + "; border-radius: 99px; padding: 5px 14px; font-weight: bold; font-size: 11px; }\n"
        ".ts-w-pill:hover { background-color: " + t.accent + "; color: " + t.bg + "; }\n"
        ".ts-w-del { background-image: none; background-color: " + t.bg_surface + "; color: " + t.error + "; border: 1px solid " + t.border + "; border-radius: 7px; padding: 2px 7px; min-width: 24px; min-height: 24px; font-weight: bold; }\n"
        ".ts-w-del:hover { background-color: " + t.error + "; color: " + t.bg + "; }\n"
        ".ts-w-edit { background-image: none; background-color: " + t.bg_surface + "; color: " + t.info + "; border: 1px solid " + t.border + "; border-radius: 7px; padding: 2px 7px; min-width: 24px; min-height: 24px; }\n"
        ".ts-w-edit:hover { background-color: " + t.info + "; color: " + t.bg + "; }\n"
        ".ts-w-notif { background-color: " + t.bg_surface + "; border-radius: 9px; padding: 6px 8px; }\n"
        ".ts-w-done { color: " + t.fg_muted + "; }\n";

    if (g_w.css) {
        gtk_css_provider_load_from_data(g_w.css, css.c_str(), -1, nullptr);
    }
}

static void save_todos() {
    std::string dir = config_dir();
    g_mkdir_with_parents(dir.c_str(), 0755);
    std::ofstream ofs(dir + "/todo.json");
    ofs << "[\n";
    for (size_t i = 0; i < g_w.todos.size(); ++i) {
        ofs << "  {\"text\": \"" << json_mini::escape(g_w.todos[i].text)
            << "\", \"done\": " << (g_w.todos[i].done ? "true" : "false") << "}";
        if (i + 1 < g_w.todos.size()) ofs << ",";
        ofs << "\n";
    }
    ofs << "]\n";
}

static void load_todos() {
    g_w.todos.clear();
    std::string raw = read_file_str(config_dir() + "/todo.json");
    if (!raw.empty()) {
        size_t pos = 0;
        while ((pos = raw.find('{', pos)) != std::string::npos) {
            size_t end = raw.find('}', pos);
            if (end == std::string::npos) break;
            std::string obj = raw.substr(pos, end - pos + 1);
            std::string txt = json_mini::extract_string_field(obj, "text");
            bool done = (obj.find("\"done\": true") != std::string::npos || obj.find("\"done\":true") != std::string::npos);
            if (!txt.empty()) g_w.todos.push_back({txt, done});
            pos = end + 1;
        }
    }
    if (g_w.todos.empty()) {
        g_w.todos.push_back({"Customize system theme", true});
        g_w.todos.push_back({"Try Super+A (All Apps) & Super+1..9", false});
    }
}

static void render_todos();

static void on_todo_submit(GtkWidget*, gpointer) {
    const char* raw = gtk_entry_get_text(GTK_ENTRY(g_w.todo_entry));
    if (!raw) return;
    std::string txt(raw);
    while (!txt.empty() && txt.front() == ' ') txt.erase(txt.begin());
    while (!txt.empty() && txt.back() == ' ') txt.pop_back();
    if (txt.empty()) return;

    if (g_w.edit_idx >= 0 && g_w.edit_idx < static_cast<int>(g_w.todos.size())) {
        g_w.todos[g_w.edit_idx].text = txt;
        g_w.edit_idx = -1;
        gtk_button_set_label(GTK_BUTTON(g_w.todo_add_btn), "+");
    } else {
        g_w.todos.push_back({txt, false});
    }
    gtk_entry_set_text(GTK_ENTRY(g_w.todo_entry), "");
    save_todos();
    render_todos();
}

static void render_todos() {
    GList* children = gtk_container_get_children(GTK_CONTAINER(g_w.todo_list_box));
    for (GList* l = children; l != nullptr; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    for (size_t i = 0; i < g_w.todos.size(); ++i) {
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);

        GtkWidget* chk = gtk_check_button_new();
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(chk), g_w.todos[i].done);
        g_object_set_data(G_OBJECT(chk), "idx", GINT_TO_POINTER(static_cast<int>(i)));
        g_signal_connect(chk, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer) {
            int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "idx"));
            if (idx >= 0 && idx < static_cast<int>(g_w.todos.size())) {
                g_w.todos[idx].done = gtk_toggle_button_get_active(b);
                save_todos();
                render_todos();
            }
        }), nullptr);

        GtkWidget* lbl = gtk_label_new(g_w.todos[i].text.c_str());
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        if (g_w.todos[i].done) {
            gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "ts-w-done");
        }

        GtkWidget* edit_btn = gtk_button_new_with_label("✎");
        gtk_style_context_add_class(gtk_widget_get_style_context(edit_btn), "ts-w-edit");
        g_object_set_data(G_OBJECT(edit_btn), "idx", GINT_TO_POINTER(static_cast<int>(i)));
        g_signal_connect(edit_btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer) {
            int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "idx"));
            if (idx >= 0 && idx < static_cast<int>(g_w.todos.size())) {
                g_w.edit_idx = idx;
                gtk_entry_set_text(GTK_ENTRY(g_w.todo_entry), g_w.todos[idx].text.c_str());
                gtk_button_set_label(GTK_BUTTON(g_w.todo_add_btn), "Save");
                gtk_widget_grab_focus(g_w.todo_entry);
            }
        }), nullptr);

        GtkWidget* del_btn = gtk_button_new_with_label("×");
        gtk_style_context_add_class(gtk_widget_get_style_context(del_btn), "ts-w-del");
        g_object_set_data(G_OBJECT(del_btn), "idx", GINT_TO_POINTER(static_cast<int>(i)));
        g_signal_connect(del_btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer) {
            int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "idx"));
            if (idx >= 0 && idx < static_cast<int>(g_w.todos.size())) {
                if (g_w.edit_idx == idx) {
                    g_w.edit_idx = -1;
                    gtk_button_set_label(GTK_BUTTON(g_w.todo_add_btn), "+");
                    gtk_entry_set_text(GTK_ENTRY(g_w.todo_entry), "");
                }
                g_w.todos.erase(g_w.todos.begin() + idx);
                save_todos();
                render_todos();
            }
        }), nullptr);

        gtk_box_pack_start(GTK_BOX(row), chk, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(row), lbl, TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(row), del_btn, FALSE, FALSE, 0);
        gtk_box_pack_end(GTK_BOX(row), edit_btn, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(g_w.todo_list_box), row, FALSE, FALSE, 0);
    }
    gtk_widget_show_all(g_w.todo_list_box);
}

static void render_notifs() {
    if (!g_w.notif_list_box) return;
    GList* children = gtk_container_get_children(GTK_CONTAINER(g_w.notif_list_box));
    for (GList* l = children; l != nullptr; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    if (g_w.notifs.empty()) {
        GtkWidget* empty = gtk_label_new("No active notifications");
        gtk_label_set_xalign(GTK_LABEL(empty), 0.0);
        gtk_style_context_add_class(gtk_widget_get_style_context(empty), "ts-w-muted");
        gtk_box_pack_start(GTK_BOX(g_w.notif_list_box), empty, FALSE, FALSE, 0);
    } else {
        for (auto it = g_w.notifs.rbegin(); it != g_w.notifs.rend(); ++it) {
            GtkWidget* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
            gtk_style_context_add_class(gtk_widget_get_style_context(card), "ts-w-notif");

            GtkWidget* app = gtk_label_new(it->first.c_str());
            gtk_label_set_xalign(GTK_LABEL(app), 0.0);
            gtk_label_set_ellipsize(GTK_LABEL(app), PANGO_ELLIPSIZE_END);
            gtk_style_context_add_class(gtk_widget_get_style_context(app), "ts-w-hdr");

            GtkWidget* msg = gtk_label_new(it->second.c_str());
            gtk_label_set_xalign(GTK_LABEL(msg), 0.0);
            gtk_label_set_line_wrap(GTK_LABEL(msg), TRUE);
            gtk_style_context_add_class(gtk_widget_get_style_context(msg), "ts-w-muted");

            gtk_box_pack_start(GTK_BOX(card), app, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(card), msg, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(g_w.notif_list_box), card, FALSE, FALSE, 0);
        }
    }
    gtk_widget_show_all(g_w.notif_list_box);
}

struct NotifMsg {
    std::string app;
    std::string body;
};

static gboolean on_notif_received(gpointer data) {
    auto* n = static_cast<NotifMsg*>(data);
    g_w.notifs.push_back({n->app, n->body});
    if (g_w.notifs.size() > 25) g_w.notifs.erase(g_w.notifs.begin());
    render_notifs();
    delete n;
    return G_SOURCE_REMOVE;
}

static void start_notif_listener() {
    std::thread([]() {
        FILE* fp = popen("dbus-monitor --session \"type='method_call',interface='org.freedesktop.Notifications',member='Notify'\" 2>/dev/null", "r");
        if (!fp) return;
        char buf[1024];
        std::vector<std::string> str_args;
        bool in_notify = false;
        while (fgets(buf, sizeof(buf), fp)) {
            std::string line(buf);
            if (line.find("member=Notify") != std::string::npos) {
                in_notify = true;
                str_args.clear();
            } else if (in_notify) {
                auto pos = line.find("string \"");
                if (pos != std::string::npos) {
                    pos += 8;
                    auto end = line.rfind('"');
                    if (end != std::string::npos && end >= pos) {
                        str_args.push_back(line.substr(pos, end - pos));
                    }
                    // Notify(app_name, replaces_id, app_icon, summary, body, ...)
                    if (str_args.size() >= 4) {
                        std::string app = str_args[0].empty() ? "System" : str_args[0];
                        std::string summary = str_args[2];
                        std::string body = str_args[3];
                        std::string full = summary + (body.empty() ? "" : ("\n" + body));
                        if (!full.empty()) {
                            g_idle_add(on_notif_received, new NotifMsg{app, full});
                        }
                        in_notify = false;
                    }
                }
            }
        }
        pclose(fp);
    }).detach();
}

static void toggle_hidden_mode(GtkWidget*, gpointer) {
    g_w.hidden_mode = !g_w.hidden_mode;
    if (g_w.hidden_mode) {
        gtk_widget_hide(g_w.right_cards);
        gtk_widget_hide(g_w.left_win);
        gtk_widget_show(g_w.pill_btn);
        gtk_window_resize(GTK_WINDOW(g_w.right_win), 1, 1);
    } else {
        gtk_widget_hide(g_w.pill_btn);
        gtk_widget_show_all(g_w.right_cards);
        gtk_widget_show_all(g_w.left_win);
        gtk_window_resize(GTK_WINDOW(g_w.right_win), 310, 1);
    }
    g_idle_add(+[](gpointer) -> gboolean { position_windows(); return G_SOURCE_REMOVE; }, nullptr);
}

static gboolean tick_stats(gpointer) {
    // Clock & Date
    time_t now_t = time(nullptr);
    struct tm tm_now{};
    localtime_r(&now_t, &tm_now);
    char tbuf[32], dbuf[64];
    strftime(tbuf, sizeof(tbuf), "%H:%M:%S", &tm_now);
    strftime(dbuf, sizeof(dbuf), "%A, %b %d, %Y", &tm_now);
    gtk_label_set_text(GTK_LABEL(g_w.lbl_clock), tbuf);
    gtk_label_set_text(GTK_LABEL(g_w.lbl_date), dbuf);

    // Uptime
    std::ifstream ufs("/proc/uptime");
    double up_sec = 0;
    if (ufs >> up_sec) {
        long s = static_cast<long>(up_sec);
        long d = s / 86400, h = (s % 86400) / 3600, m = (s % 3600) / 60;
        char ubuf[64];
        if (d > 0) snprintf(ubuf, sizeof(ubuf), "Up: %ldd %ldh %ldm", d, h, m);
        else snprintf(ubuf, sizeof(ubuf), "Up: %ldh %ldm", h, m);
        gtk_label_set_text(GTK_LABEL(g_w.lbl_uptime), ubuf);
    }

    // CPU %
    std::ifstream cfs("/proc/stat");
    std::string cpu_lbl;
    unsigned long long u = 0, n = 0, sy = 0, id = 0, iow = 0, irq = 0, sirq = 0, st = 0;
    if (cfs >> cpu_lbl >> u >> n >> sy >> id >> iow >> irq >> sirq >> st) {
        unsigned long long idle = id + iow;
        unsigned long long tot = u + n + sy + idle + irq + sirq + st;
        unsigned long long dt = tot - g_w.prev_cpu_tot;
        unsigned long long di = idle - g_w.prev_cpu_idle;
        g_w.prev_cpu_tot = tot;
        g_w.prev_cpu_idle = idle;
        double pct = (dt > 0) ? (100.0 * (dt - di) / dt) : 0.0;
        char cbuf[32];
        snprintf(cbuf, sizeof(cbuf), "%.0f%%", pct);
        gtk_label_set_text(GTK_LABEL(g_w.lbl_cpu), cbuf);
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(g_w.bar_cpu), std::min(1.0, pct / 100.0));
    }

    // RAM
    std::ifstream mfs("/proc/meminfo");
    std::string key;
    unsigned long long val = 0, mem_tot = 1, mem_avail = 0;
    std::string unit;
    while (mfs >> key >> val >> unit) {
        if (key == "MemTotal:") mem_tot = val;
        else if (key == "MemAvailable:") mem_avail = val;
    }
    unsigned long long mem_used = (mem_tot > mem_avail) ? (mem_tot - mem_avail) : 0;
    double r_pct = 100.0 * mem_used / mem_tot;
    char rbuf[64];
    snprintf(rbuf, sizeof(rbuf), "%.1f/%.1f GB (%.0f%%)", mem_used / 1048576.0, mem_tot / 1048576.0, r_pct);
    gtk_label_set_text(GTK_LABEL(g_w.lbl_ram), rbuf);
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(g_w.bar_ram), std::min(1.0, r_pct / 100.0));

    // Disk /
    struct statvfs vfs{};
    if (statvfs("/", &vfs) == 0 && vfs.f_blocks > 0) {
        double tot_gb = (vfs.f_blocks * static_cast<double>(vfs.f_frsize)) / (1024.0 * 1024.0 * 1024.0);
        double free_gb = (vfs.f_bavail * static_cast<double>(vfs.f_frsize)) / (1024.0 * 1024.0 * 1024.0);
        double used_gb = tot_gb - free_gb;
        double d_pct = 100.0 * used_gb / tot_gb;
        char dbuf2[64];
        snprintf(dbuf2, sizeof(dbuf2), "%.0f/%.0f GB (%.0f%%)", used_gb, tot_gb, d_pct);
        gtk_label_set_text(GTK_LABEL(g_w.lbl_disk), dbuf2);
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(g_w.bar_disk), std::min(1.0, d_pct / 100.0));
    }

    // Network
    std::ifstream nfs("/proc/net/dev");
    std::string line, active_iface = "net";
    unsigned long long rx_tot = 0, tx_tot = 0;
    std::getline(nfs, line);
    std::getline(nfs, line);
    while (std::getline(nfs, line)) {
        auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string iface = line.substr(0, colon);
        iface.erase(0, iface.find_first_not_of(" \t"));
        if (iface == "lo") continue;
        std::istringstream iss(line.substr(colon + 1));
        unsigned long long rx = 0, tx = 0, dummy = 0;
        iss >> rx;
        for (int k = 0; k < 7; ++k) iss >> dummy;
        iss >> tx;
        if (rx > 0 || tx > 0) active_iface = iface;
        rx_tot += rx;
        tx_tot += tx;
    }
    gint64 now_us = g_get_monotonic_time();
    if (g_w.prev_net_us > 0 && now_us > g_w.prev_net_us) {
        double dt = (now_us - g_w.prev_net_us) / 1000000.0;
        double rx_bps = (rx_tot >= g_w.prev_rx) ? (rx_tot - g_w.prev_rx) / dt : 0.0;
        double tx_bps = (tx_tot >= g_w.prev_tx) ? (tx_tot - g_w.prev_tx) / dt : 0.0;
        auto fmt = [](double b) {
            char buf[32];
            if (b >= 1048576.0) snprintf(buf, sizeof(buf), "%.1f MB/s", b / 1048576.0);
            else snprintf(buf, sizeof(buf), "%.1f KB/s", b / 1024.0);
            return std::string(buf);
        };
        std::string nstr = active_iface + "  ↓ " + fmt(rx_bps) + "  ↑ " + fmt(tx_bps);
        gtk_label_set_text(GTK_LABEL(g_w.lbl_net), nstr.c_str());
    }
    g_w.prev_rx = rx_tot;
    g_w.prev_tx = tx_tot;
    g_w.prev_net_us = now_us;

    return G_SOURCE_CONTINUE;
}

static GtkWidget* make_desktop_window(const char* title, int width, GdkGravity grav) {
    GtkWidget* win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(win), title);
    gtk_window_set_decorated(GTK_WINDOW(win), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(win), FALSE);
    gtk_window_set_default_size(GTK_WINDOW(win), width, -1);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(win), TRUE);
    gtk_window_set_skip_pager_hint(GTK_WINDOW(win), TRUE);
    gtk_window_set_gravity(GTK_WINDOW(win), grav);
    gtk_window_stick(GTK_WINDOW(win));
    gtk_style_context_add_class(gtk_widget_get_style_context(win), "ts-w-win");

    GdkScreen* scr = gtk_widget_get_screen(win);
    GdkVisual* vis = gdk_screen_get_rgba_visual(scr);
    if (vis && gdk_screen_is_composited(scr)) {
        gtk_widget_set_visual(win, vis);
        gtk_widget_set_app_paintable(win, TRUE);
    }
    return win;
}

static void add_metric_row(GtkWidget* parent, const char* title, GtkWidget*& val_lbl, GtkWidget*& bar) {
    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* lbl = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "ts-w-lbl");

    val_lbl = gtk_label_new("0%");
    gtk_label_set_xalign(GTK_LABEL(val_lbl), 1.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(val_lbl), "ts-w-val");

    gtk_box_pack_start(GTK_BOX(row), lbl, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(row), val_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(parent), row, FALSE, FALSE, 0);

    bar = gtk_progress_bar_new();
    gtk_box_pack_start(GTK_BOX(parent), bar, FALSE, FALSE, 0);
}

int main(int argc, char** argv) {
    SingleInstanceLock instance_lock("theme-widgets");
    if (!instance_lock.acquired()) {
        const std::string& pid = instance_lock.running_pid();
        if (pid.empty()) {
            std::fprintf(stderr, "theme-widgets is already running; exiting.\n");
        } else {
            std::fprintf(stderr,
                         "theme-widgets is already running (pid %s); exiting.\n",
                         pid.c_str());
        }
        return 0;
    }

    gtk_init(&argc, &argv);

    g_w.css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(g_w.css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION
    );
    load_theme_colors();

    // 1. TOP-RIGHT WINDOW (Clock + System Monitor + Scrollable Todo)
    g_w.right_win = make_desktop_window("Desktop Widgets", 310, GDK_GRAVITY_NORTH_EAST);
    GtkWidget* right_root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);

    g_w.pill_btn = gtk_button_new_with_label("☰ Widgets ▾");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_w.pill_btn), "ts-w-pill");
    g_signal_connect(g_w.pill_btn, "clicked", G_CALLBACK(toggle_hidden_mode), nullptr);
    gtk_box_pack_start(GTK_BOX(right_root), g_w.pill_btn, FALSE, FALSE, 0);

    g_w.right_cards = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);

    // Monitor Card
    GtkWidget* mon_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(mon_card), "ts-w-card");

    GtkWidget* mon_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* mon_hdr = gtk_label_new("SYSTEM & CLOCK");
    gtk_label_set_xalign(GTK_LABEL(mon_hdr), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(mon_hdr), "ts-w-hdr");
    g_w.hide_btn = gtk_button_new_with_label("Hide");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_w.hide_btn), "ts-w-btn");
    g_signal_connect(g_w.hide_btn, "clicked", G_CALLBACK(toggle_hidden_mode), nullptr);
    gtk_box_pack_start(GTK_BOX(mon_top), mon_hdr, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(mon_top), g_w.hide_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(mon_card), mon_top, FALSE, FALSE, 0);

    g_w.lbl_clock = gtk_label_new("00:00:00");
    gtk_label_set_xalign(GTK_LABEL(g_w.lbl_clock), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_w.lbl_clock), "ts-w-clock");
    gtk_box_pack_start(GTK_BOX(mon_card), g_w.lbl_clock, FALSE, FALSE, 0);

    g_w.lbl_date = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_w.lbl_date), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_w.lbl_date), "ts-w-date");
    gtk_box_pack_start(GTK_BOX(mon_card), g_w.lbl_date, FALSE, FALSE, 0);

    g_w.lbl_uptime = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_w.lbl_uptime), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_w.lbl_uptime), "ts-w-muted");
    gtk_box_pack_start(GTK_BOX(mon_card), g_w.lbl_uptime, FALSE, FALSE, 2);

    add_metric_row(mon_card, "CPU", g_w.lbl_cpu, g_w.bar_cpu);
    add_metric_row(mon_card, "RAM", g_w.lbl_ram, g_w.bar_ram);
    add_metric_row(mon_card, "DISK (/)", g_w.lbl_disk, g_w.bar_disk);

    g_w.lbl_net = gtk_label_new("NET ↓ 0.0 KB/s  ↑ 0.0 KB/s");
    gtk_label_set_xalign(GTK_LABEL(g_w.lbl_net), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_w.lbl_net), "ts-w-net");
    gtk_box_pack_start(GTK_BOX(mon_card), g_w.lbl_net, FALSE, FALSE, 2);

    // Todo Card
    GtkWidget* todo_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 7);
    gtk_style_context_add_class(gtk_widget_get_style_context(todo_card), "ts-w-card");

    GtkWidget* todo_hdr = gtk_label_new("STICKY TODO LIST");
    gtk_label_set_xalign(GTK_LABEL(todo_hdr), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(todo_hdr), "ts-w-hdr");
    gtk_box_pack_start(GTK_BOX(todo_card), todo_hdr, FALSE, FALSE, 0);

    GtkWidget* add_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    g_w.todo_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(g_w.todo_entry), "Add task & press Enter...");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_w.todo_entry), "ts-w-entry");
    g_signal_connect(g_w.todo_entry, "activate", G_CALLBACK(on_todo_submit), nullptr);

    g_w.todo_add_btn = gtk_button_new_with_label("+");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_w.todo_add_btn), "ts-w-primary");
    g_signal_connect(g_w.todo_add_btn, "clicked", G_CALLBACK(on_todo_submit), nullptr);

    gtk_box_pack_start(GTK_BOX(add_row), g_w.todo_entry, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(add_row), g_w.todo_add_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(todo_card), add_row, FALSE, FALSE, 0);

    GtkWidget* todo_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(todo_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(todo_scroll), 120);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(todo_scroll), 185);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(todo_scroll), TRUE);

    g_w.todo_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_container_add(GTK_CONTAINER(todo_scroll), g_w.todo_list_box);
    gtk_box_pack_start(GTK_BOX(todo_card), todo_scroll, TRUE, TRUE, 0);

    gtk_box_pack_start(GTK_BOX(g_w.right_cards), mon_card, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_w.right_cards), todo_card, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right_root), g_w.right_cards, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(g_w.right_win), right_root);

    load_todos();
    render_todos();

    // 2. TOP-LEFT WINDOW (System Monitor & Power Controls + Scrollable Notifications)
    g_w.left_win = make_desktop_window("System & Power Panel", 290, GDK_GRAVITY_NORTH_WEST);
    GtkWidget* left_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);

    GtkWidget* pwr_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(pwr_card), "ts-w-card");

    GtkWidget* pwr_hdr = gtk_label_new("SYSTEM & POWER");
    gtk_label_set_xalign(GTK_LABEL(pwr_hdr), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(pwr_hdr), "ts-w-hdr");
    gtk_box_pack_start(GTK_BOX(pwr_card), pwr_hdr, FALSE, FALSE, 0);

    GtkWidget* sysmon_btn = gtk_button_new_with_label("Open System Monitor");
    gtk_style_context_add_class(gtk_widget_get_style_context(sysmon_btn), "ts-w-primary");
    g_signal_connect(sysmon_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        spawn_bg("gnome-system-monitor");
    }), nullptr);
    gtk_box_pack_start(GTK_BOX(pwr_card), sysmon_btn, FALSE, FALSE, 0);

    GtkWidget* pwr_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* sus_btn = gtk_button_new_with_label("Suspend");
    GtkWidget* rst_btn = gtk_button_new_with_label("Restart");
    GtkWidget* off_btn = gtk_button_new_with_label("Shutdown");
    gtk_style_context_add_class(gtk_widget_get_style_context(sus_btn), "ts-w-btn");
    gtk_style_context_add_class(gtk_widget_get_style_context(rst_btn), "ts-w-btn");
    gtk_style_context_add_class(gtk_widget_get_style_context(off_btn), "ts-w-danger");
    g_signal_connect(sus_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) { spawn_bg("systemctl suspend"); }), nullptr);
    g_signal_connect(rst_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) { spawn_bg("gnome-session-quit --reboot"); }), nullptr);
    g_signal_connect(off_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) { spawn_bg("gnome-session-quit --power-off"); }), nullptr);
    gtk_box_pack_start(GTK_BOX(pwr_row), sus_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(pwr_row), rst_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(pwr_row), off_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(pwr_card), pwr_row, FALSE, FALSE, 0);

    // Notifications Card
    GtkWidget* notif_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 7);
    gtk_style_context_add_class(gtk_widget_get_style_context(notif_card), "ts-w-card");

    GtkWidget* notif_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* notif_hdr = gtk_label_new("NOTIFICATIONS");
    gtk_label_set_xalign(GTK_LABEL(notif_hdr), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(notif_hdr), "ts-w-hdr");
    GtkWidget* clear_btn = gtk_button_new_with_label("Clear");
    gtk_style_context_add_class(gtk_widget_get_style_context(clear_btn), "ts-w-btn");
    g_signal_connect(clear_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        g_w.notifs.clear();
        render_notifs();
    }), nullptr);
    gtk_box_pack_start(GTK_BOX(notif_top), notif_hdr, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(notif_top), clear_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(notif_card), notif_top, FALSE, FALSE, 0);

    GtkWidget* notif_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(notif_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(notif_scroll), 80);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(notif_scroll), 170);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(notif_scroll), TRUE);

    g_w.notif_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_container_add(GTK_CONTAINER(notif_scroll), g_w.notif_list_box);
    gtk_box_pack_start(GTK_BOX(notif_card), notif_scroll, TRUE, TRUE, 0);

    gtk_box_pack_start(GTK_BOX(left_box), pwr_card, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(left_box), notif_card, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(g_w.left_win), left_box);

    render_notifs();
    start_notif_listener();

    gtk_widget_show_all(g_w.right_win);
    gtk_widget_hide(g_w.pill_btn);
    gtk_widget_show_all(g_w.left_win);
    position_windows();

    tick_stats(nullptr);
    g_timeout_add_seconds(1, tick_stats, nullptr);
    g_timeout_add_seconds(2, +[](gpointer) -> gboolean { load_theme_colors(); return G_SOURCE_CONTINUE; }, nullptr);

    g_signal_connect(g_w.right_win, "destroy", G_CALLBACK(gtk_main_quit), nullptr);
    gtk_main();
    return 0;
}
