#include "agent_client.hpp"
#include "ai_client.hpp"
#include "json_mini.hpp"
#include "single_instance.hpp"

#include <cairo.h>
#include <gdk/gdk.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gtk/gtk.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <atomic>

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

static void hex_to_rgba(const std::string& hex, double& r, double& g, double& b) {
    std::string h = (!hex.empty() && hex[0] == '#') ? hex.substr(1) : hex;
    if (h.size() < 6) { r = 0.5; g = 0.7; b = 1.0; return; }
    r = std::stoul(h.substr(0, 2), nullptr, 16) / 255.0;
    g = std::stoul(h.substr(2, 2), nullptr, 16) / 255.0;
    b = std::stoul(h.substr(4, 2), nullptr, 16) / 255.0;
}

struct AppState {
    GtkWidget* win = nullptr;
    GtkWidget* face_area = nullptr;
    GtkWidget* body_box = nullptr;
    GtkWidget* settings_box = nullptr;
    GtkWidget* hide_btn = nullptr;
    GtkWidget* keys_btn = nullptr;
    GtkWidget* mode_btn = nullptr;
    GtkWidget* shutup_btn = nullptr;
    GtkWidget* mic_btn = nullptr;
    GtkWidget* chat_view = nullptr;
    GtkTextBuffer* chat_buf = nullptr;
    GtkWidget* prompt_entry = nullptr;
    GtkWidget* send_btn = nullptr;
    GtkWidget* status_lbl = nullptr;

    // Busy indicator / Stop / New-Session controls
    GtkWidget* stop_btn = nullptr;
    GtkWidget* new_session_btn = nullptr;
    guint status_poll_id = 0;
    std::string current_phase = "idle";
    std::string current_tool;

    // Screen capture / vision preview strip
    GtkWidget* screen_btn = nullptr;
    GtkWidget* preview_box = nullptr;
    GtkWidget* preview_img = nullptr;
    GtkWidget* explain_btn = nullptr;
    GtkWidget* ocr_btn = nullptr;
    GtkWidget* solve_btn = nullptr;

    // Docked tool-approval bar
    GtkWidget* approval_box = nullptr;
    GtkWidget* approval_lbl = nullptr;
    GtkWidget* approve_btn = nullptr;
    GtkWidget* deny_btn = nullptr;
    std::string pending_action_id;
    bool screen_busy = false;

    // Provider/Key & Voice controls
    GtkWidget* prov_combo = nullptr;
    GtkWidget* model_entry = nullptr;
    GtkWidget* endpoint_entry = nullptr;
    GtkWidget* stt_entry = nullptr;
    GtkWidget* key_entry = nullptr;

    GtkWidget* tts_engine_combo = nullptr;
    GtkWidget* voice_combo = nullptr;
    GtkWidget* rate_scale = nullptr;
    GtkWidget* pitch_scale = nullptr;

    // Privileges / browser controls
    GtkWidget* full_access_chk = nullptr;
    GtkWidget* outside_home_chk = nullptr;
    GtkWidget* default_browser_chk = nullptr;
    bool full_access = true;
    bool allow_outside_home = true;
    bool browser_auto_approve = true;
    std::string browser_mode = "default";

    std::string tts_engine = "piper"; // piper (local neural) | spd-say
    std::string tts_voice  = "female1";
    int tts_rate  = -10;
    int tts_pitch = 10;

    GtkCssProvider* css = nullptr;
    ThemeColors theme;
    AiConfig ai;
    time_t theme_mtime = 0;
    bool body_visible = true;
    bool settings_visible = false;
    bool thinking = false;
    bool voice_mode = true; // true = Talk (TTS), false = Text-only
    bool speaking = false;
    bool recording = false;
    bool user_moved = false;
    int talk_frame = 0;
    pid_t rec_pid = -1;
};

static AppState g_app;
static const char* MIC_WAV_PATH = "/tmp/verity_mic.wav";
static std::atomic<uint64_t> g_speak_gen{0};
static std::atomic<bool> g_cancel_flag{false};
static std::atomic<bool> g_status_poll_inflight{false};

static void save_window_pos(int x, int y) {
    std::string dir = config_dir();
    g_mkdir_with_parents(dir.c_str(), 0700);
    std::ofstream ofs(dir + "/companion-pos.json");
    ofs << "{\"x\":\"" << x << "\",\"y\":\"" << y << "\"}\n";
}

static bool load_window_pos(int& x, int& y) {
    auto m = json_mini::parse_flat_object(read_file_str(config_dir() + "/companion-pos.json"));
    if (m.count("x") && m.count("y")) {
        try {
            x = std::stoi(m["x"]);
            y = std::stoi(m["y"]);
            return true;
        } catch (...) {}
    }
    return false;
}

// A saved position is only usable if a meaningful slice of the window lands on a
// monitor. Monitor layouts change (unplugged/rotated screens), which can leave a
// restored window fully off-screen and make the app look dead.
static bool rect_visible_on_any_monitor(int x, int y, int w, int h) {
    GdkDisplay* disp = gdk_display_get_default();
    if (!disp) return true;
    if (w <= 0 || h <= 0) return false;
    int n = gdk_display_get_n_monitors(disp);
    for (int i = 0; i < n; ++i) {
        GdkMonitor* mon = gdk_display_get_monitor(disp, i);
        if (!mon) continue;
        GdkRectangle area{};
        gdk_monitor_get_workarea(mon, &area);
        int ix = std::max(x, area.x);
        int iy = std::max(y, area.y);
        int ax = std::min(x + w, area.x + area.width);
        int ay = std::min(y + h, area.y + area.height);
        if (ax - ix >= 48 && ay - iy >= 48) return true;
    }
    return false;
}

static void anchor_bottom_left() {
    if (!g_app.win || g_app.user_moved) return;
    GdkDisplay* disp = gdk_display_get_default();
    GdkMonitor* mon = disp ? gdk_display_get_primary_monitor(disp) : nullptr;
    if (!mon && disp) mon = gdk_display_get_monitor(disp, 0);
    if (!mon) return;

    GdkRectangle area{};
    gdk_monitor_get_workarea(mon, &area);
    int w = 0, h = 0;
    gtk_window_get_size(GTK_WINDOW(g_app.win), &w, &h);
    int x = area.x + 18;
    int y = std::max(area.y + 12, area.y + area.height - h - 18);
    gtk_window_move(GTK_WINDOW(g_app.win), x, y);
}

static gboolean on_drag_press(GtkWidget*, GdkEventButton* ev, gpointer) {
    if (ev->button == 1) {
        g_app.user_moved = true;
        gtk_window_begin_move_drag(
            GTK_WINDOW(g_app.win),
            ev->button,
            static_cast<int>(ev->x_root),
            static_cast<int>(ev->y_root),
            ev->time
        );
        return TRUE;
    }
    return FALSE;
}

static gboolean on_win_configure(GtkWidget* widget, GdkEventConfigure* ev, gpointer) {
    if (g_app.user_moved && gtk_widget_get_visible(widget)) {
        save_window_pos(ev->x, ev->y);
    }
    return FALSE;
}

static void load_theme_colors() {
    std::string path = config_dir() + "/widget-theme.json";
    struct stat st{};
    if (stat(path.c_str(), &st) == 0) {
        if (st.st_mtime == g_app.theme_mtime) return;
        g_app.theme_mtime = st.st_mtime;
        auto m = json_mini::parse_flat_object(read_file_str(path));
        auto get = [&](const char* k, std::string& dst) {
            if (m.count(k) && !m[k].empty()) dst = m[k];
        };
        get("bg", g_app.theme.bg);
        get("bg_alt", g_app.theme.bg_alt);
        get("bg_surface", g_app.theme.bg_surface);
        get("fg", g_app.theme.fg);
        get("fg_muted", g_app.theme.fg_muted);
        get("border", g_app.theme.border);
        get("accent", g_app.theme.accent);
        get("accent_alt", g_app.theme.accent_alt);
        get("success", g_app.theme.success);
        get("warning", g_app.theme.warning);
        get("error", g_app.theme.error);
        get("info", g_app.theme.info);
    }

    const auto& t = g_app.theme;
    std::string css_str =
        "window.ts-ai-win { background-color: transparent; }\n"
        ".ts-ai-card { background-color: " + t.bg_alt + "; border: 1.5px solid " + t.border + "; border-radius: 18px; padding: 14px 16px; color: " + t.fg + "; box-shadow: 0 8px 24px rgba(0,0,0,0.45); }\n"
        ".ts-ai-title { color: " + t.accent + "; font-weight: 800; font-size: 13px; letter-spacing: 0.8px; }\n"
        ".ts-ai-status { color: " + t.fg_muted + "; font-size: 11px; }\n"
        ".ts-ai-status-busy { color: " + t.accent + "; font-size: 11px; font-weight: 600; }\n"
        ".ts-ai-status-warn { color: " + t.warning + "; font-size: 11px; font-weight: 600; }\n"
        ".ts-ai-label { color: " + t.fg + "; font-size: 13px; }\n"
        ".ts-ai-btn { background-image: none; background-color: " + t.bg_surface + "; color: " + t.fg + "; border: 1px solid " + t.border + "; border-radius: 10px; padding: 5px 9px; min-width: 30px; min-height: 28px; font-size: 13px; transition: all 120ms ease; }\n"
        ".ts-ai-btn:hover { background-color: " + t.border + "; border-color: " + t.accent + "; color: " + t.accent + "; }\n"
        ".ts-ai-btn:active { background-color: " + t.accent + "; color: " + t.bg + "; border-color: " + t.accent + "; }\n"
        ".ts-ai-btn:disabled { opacity: 0.35; }\n"
        ".ts-ai-btn-on { background-image: none; background-color: " + t.accent + "; color: " + t.bg + "; border: 1px solid " + t.accent + "; border-radius: 10px; padding: 5px 9px; min-width: 30px; min-height: 28px; font-size: 13px; }\n"
        ".ts-ai-btn-on:hover { opacity: 0.9; }\n"
        ".ts-ai-btn-on:active { background-color: " + t.accent_alt + "; }\n"
        ".ts-ai-rec { background-image: none; background-color: " + t.error + "; color: " + t.bg + "; border: 1px solid " + t.error + "; border-radius: 10px; padding: 5px 9px; min-width: 30px; min-height: 28px; font-size: 13px; }\n"
        ".ts-ai-rec:hover { opacity: 0.9; }\n"
        ".ts-ai-rec:active { background-color: " + t.fg + "; color: " + t.error + "; }\n"
        ".ts-ai-rec:disabled { background-color: " + t.bg_surface + "; color: " + t.fg_muted + "; border-color: " + t.border + "; opacity: 0.35; }\n"
        ".ts-ai-send { background-image: none; background-color: " + t.accent + "; color: " + t.bg + "; border: none; border-radius: 10px; padding: 6px 13px; min-height: 30px; font-weight: bold; font-size: 13px; }\n"
        ".ts-ai-send:hover { background-color: " + t.accent_alt + "; }\n"
        ".ts-ai-send:active { opacity: 0.75; }\n"
        ".ts-ai-send:disabled { opacity: 0.4; }\n"
        ".ts-ai-entry { background-image: none; background-color: " + t.bg_surface + "; color: " + t.fg + "; border: 1px solid " + t.border + "; border-radius: 10px; padding: 6px 10px; font-size: 12px; }\n"
        ".ts-ai-entry:focus { border-color: " + t.accent + "; }\n"
        ".ts-ai-scroll { background-color: " + t.bg + "; border: 1px solid " + t.border + "; border-radius: 12px; padding: 4px; }\n"
        ".ts-ai-chat, .ts-ai-chat text { background-color: " + t.bg + "; color: " + t.fg + "; font-size: 12.5px; }\n"
        ".ts-ai-panel { background-color: " + t.bg_surface + "; border: 1px solid " + t.border + "; border-radius: 12px; padding: 10px; }\n";

    if (g_app.css) {
        gtk_css_provider_load_from_data(g_app.css, css_str.c_str(), -1, nullptr);
    }
    if (g_app.face_area) {
        gtk_widget_queue_draw(g_app.face_area);
    }
}

static void load_ai_config() {
    std::string path = config_dir() + "/ai-config.json";
    auto m = json_mini::parse_flat_object(read_file_str(path));
    if (m.count("provider") && !m["provider"].empty())         g_app.ai.provider = m["provider"];
    if (m.count("model") && !m["model"].empty())               g_app.ai.model = m["model"];
    if (m.count("endpoint") && !m["endpoint"].empty())         g_app.ai.endpoint = m["endpoint"];
    if (m.count("stt_endpoint") && !m["stt_endpoint"].empty()) g_app.ai.stt_endpoint = m["stt_endpoint"];
    if (m.count("api_key"))                                    g_app.ai.api_key = m["api_key"];
    if (m.count("tts_engine") && !m["tts_engine"].empty())     g_app.tts_engine = m["tts_engine"];
    if (m.count("tts_voice") && !m["tts_voice"].empty())       g_app.tts_voice = m["tts_voice"];
    if (m.count("tts_rate") && !m["tts_rate"].empty()) {
        try { g_app.tts_rate = std::stoi(m["tts_rate"]); } catch (...) {}
    }
    if (m.count("tts_pitch") && !m["tts_pitch"].empty()) {
        try { g_app.tts_pitch = std::stoi(m["tts_pitch"]); } catch (...) {}
    }

    auto boolv = [&](const char* k, bool def) -> bool {
        if (!m.count(k)) return def;
        const std::string& v = m[k];
        return (v == "1" || v == "true" || v == "yes" || v == "on");
    };
    if (m.count("full_access"))        g_app.full_access = boolv("full_access", g_app.full_access);
    if (m.count("allow_outside_home")) g_app.allow_outside_home = boolv("allow_outside_home", g_app.allow_outside_home);
    if (m.count("browser_auto_approve")) g_app.browser_auto_approve = boolv("browser_auto_approve", g_app.browser_auto_approve);
    if (m.count("browser_mode") && !m["browser_mode"].empty()) g_app.browser_mode = m["browser_mode"];

    // Migrate old placeholder opencode URL / typo model
    if (g_app.ai.provider == "opencode") {
        if (g_app.ai.endpoint == "https://api.opencode.ai/v1/chat/completions") {
            g_app.ai.endpoint = "https://opencode.ai/zen/v1/chat/completions";
        }
        if (g_app.ai.model == "gpt-4o-mini" || g_app.ai.model == "deepseak-v41-flash") {
            g_app.ai.model = "deepseek-v4.1-flash-free";
        }
    }
}

static void save_ai_config() {
    std::string dir = config_dir();
    g_mkdir_with_parents(dir.c_str(), 0700);
    std::string path = dir + "/ai-config.json";
    std::ofstream ofs(path);
    ofs << "{\n"
        << "  \"provider\": \"" << json_mini::escape(g_app.ai.provider) << "\",\n"
        << "  \"model\": \"" << json_mini::escape(g_app.ai.model) << "\",\n"
        << "  \"endpoint\": \"" << json_mini::escape(g_app.ai.endpoint) << "\",\n"
        << "  \"stt_endpoint\": \"" << json_mini::escape(g_app.ai.stt_endpoint) << "\",\n"
        << "  \"api_key\": \"" << json_mini::escape(g_app.ai.api_key) << "\",\n"
        << "  \"tts_engine\": \"" << json_mini::escape(g_app.tts_engine) << "\",\n"
        << "  \"tts_voice\": \"" << json_mini::escape(g_app.tts_voice) << "\",\n"
        << "  \"tts_rate\": \"" << g_app.tts_rate << "\",\n"
        << "  \"tts_pitch\": \"" << g_app.tts_pitch << "\",\n"
        << "  \"full_access\": \"" << (g_app.full_access ? "true" : "false") << "\",\n"
        << "  \"require_approval\": \"" << (g_app.full_access ? "false" : "true") << "\",\n"
        << "  \"allow_outside_home\": \"" << ((g_app.full_access || g_app.allow_outside_home) ? "true" : "false") << "\",\n"
        << "  \"browser_auto_approve\": \"" << (g_app.full_access ? "true" : "false") << "\",\n"
        << "  \"browser_mode\": \"" << json_mini::escape(g_app.browser_mode) << "\"\n"
        << "}\n";
    ofs.close();
    chmod(path.c_str(), 0600);
}

static void append_chat_raw(const std::string& chunk) {
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(g_app.chat_buf, &end);
    gtk_text_buffer_insert(g_app.chat_buf, &end, chunk.c_str(), -1);
    gtk_text_buffer_get_end_iter(g_app.chat_buf, &end);
    GtkTextMark* mark = gtk_text_buffer_create_mark(g_app.chat_buf, nullptr, &end, FALSE);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(g_app.chat_view), mark, 0.0, FALSE, 0.0, 1.0);
    gtk_text_buffer_delete_mark(g_app.chat_buf, mark);
}

static void append_chat(const std::string& who, const std::string& msg) {
    std::string prefix = (gtk_text_buffer_get_char_count(g_app.chat_buf) > 0 ? "\n\n" : "") + who + ": " + msg;
    append_chat_raw(prefix);
}

static std::string format_status_badge(bool busy, const std::string& phase, const std::string& tool) {
    if (!busy || phase.empty() || phase == "idle") return "Idle";
    if (phase == "thinking") return "Thinking...";
    if (phase == "tool") return tool.empty() ? "Running tool..." : ("Running " + tool + "...");
    if (phase == "waiting_approval") return "Waiting for approval...";
    if (phase == "cancelling") return "Cancelling...";
    return "Thinking...";
}

// GTK main thread only: sync the status badge, halo phase and control sensitivity.
static void apply_status_ui(bool busy, const std::string& phase, const std::string& tool) {
    g_app.current_phase = phase;
    g_app.current_tool = tool;

    if (g_app.status_lbl) {
        std::string badge = format_status_badge(busy, phase, tool);
        gtk_label_set_text(GTK_LABEL(g_app.status_lbl), badge.c_str());
        auto* ctx = gtk_widget_get_style_context(g_app.status_lbl);
        gtk_style_context_remove_class(ctx, "ts-ai-status-busy");
        gtk_style_context_remove_class(ctx, "ts-ai-status-warn");
        if (busy && !phase.empty() && phase != "idle") {
            if (phase == "waiting_approval" || phase == "cancelling") {
                gtk_style_context_add_class(ctx, "ts-ai-status-warn");
            } else {
                gtk_style_context_add_class(ctx, "ts-ai-status-busy");
            }
        }
    }

    if (g_app.stop_btn) {
        gtk_widget_set_sensitive(g_app.stop_btn, busy && phase != "cancelling");
    }
    if (g_app.new_session_btn) {
        gtk_widget_set_sensitive(g_app.new_session_btn, !busy);
    }
    if (g_app.face_area) gtk_widget_queue_draw(g_app.face_area);
}

// Draw Verity (Minecraft ARG yellow smiley sphere) in Cairo, synced with system theme halo
static gboolean on_draw_face(GtkWidget* widget, cairo_t* cr, gpointer) {
    int w = gtk_widget_get_allocated_width(widget);
    int h = gtk_widget_get_allocated_height(widget);
    double cx = w / 2.0, cy = h / 2.0;
    double r = std::min(w, h) * 0.42;

    double ar, ag, ab;
    const std::string halo_color = g_app.recording
        ? g_app.theme.error
        : (g_app.current_phase == "waiting_approval" ? g_app.theme.warning : g_app.theme.accent);
    hex_to_rgba(halo_color, ar, ag, ab);

    // Outer glowing halo in active system theme accent (or red when mic recording)
    cairo_arc(cr, cx, cy, r + 4.0, 0, 2 * M_PI);
    cairo_set_source_rgb(cr, ar, ag, ab);
    cairo_fill(cr);

    // Verity iconic lemon-yellow 3D sphere shading
    cairo_pattern_t* pat = cairo_pattern_create_radial(cx - r * 0.28, cy - r * 0.28, r * 0.08, cx, cy, r);
    cairo_pattern_add_color_stop_rgb(pat, 0.0, 1.00, 0.96, 0.42);
    cairo_pattern_add_color_stop_rgb(pat, 0.7, 0.98, 0.85, 0.14);
    cairo_pattern_add_color_stop_rgb(pat, 1.0, 0.84, 0.66, 0.04);
    cairo_arc(cr, cx, cy, r, 0, 2 * M_PI);
    cairo_set_source(cr, pat);
    cairo_fill(cr);
    cairo_pattern_destroy(pat);

    // Crisp black outline
    cairo_set_source_rgb(cr, 0.08, 0.08, 0.08);
    cairo_set_line_width(cr, 1.4);
    cairo_arc(cr, cx, cy, r, 0, 2 * M_PI);
    cairo_stroke(cr);

    // Verity simple black vertical oval eyes
    cairo_set_source_rgb(cr, 0.06, 0.06, 0.08);
    if (g_app.thinking) {
        cairo_set_line_width(cr, 2.5);
        cairo_move_to(cr, cx - r * 0.40, cy - r * 0.18);
        cairo_line_to(cr, cx - r * 0.16, cy - r * 0.18);
        cairo_move_to(cr, cx + r * 0.16, cy - r * 0.18);
        cairo_line_to(cr, cx + r * 0.40, cy - r * 0.18);
        cairo_stroke(cr);
    } else {
        for (double side : {-1.0, 1.0}) {
            cairo_save(cr);
            cairo_translate(cr, cx + side * r * 0.28, cy - r * 0.18);
            cairo_scale(cr, 1.0, 1.65);
            cairo_arc(cr, 0, 0, r * 0.085, 0, 2 * M_PI);
            cairo_fill(cr);
            cairo_restore(cr);
        }
    }

    // Verity curved smile (animates when talking!)
    cairo_set_line_width(cr, 2.5);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    if (g_app.speaking && (g_app.talk_frame % 2 == 1)) {
        cairo_save(cr);
        cairo_translate(cr, cx, cy + r * 0.30);
        cairo_scale(cr, 1.4, 0.85);
        cairo_arc(cr, 0, 0, r * 0.16, 0, 2 * M_PI);
        cairo_fill(cr);
        cairo_restore(cr);
    } else {
        cairo_arc(cr, cx, cy + r * 0.02, r * 0.46, 0.20 * M_PI, 0.80 * M_PI);
        cairo_stroke(cr);
    }

    return FALSE;
}

static void toggle_body_visibility() {
    g_app.body_visible = !g_app.body_visible;
    if (g_app.body_visible) {
        gtk_widget_show(g_app.body_box);
        gtk_button_set_label(GTK_BUTTON(g_app.hide_btn), "👁");
    } else {
        gtk_widget_hide(g_app.body_box);
        gtk_button_set_label(GTK_BUTTON(g_app.hide_btn), "▾");
        gtk_window_resize(GTK_WINDOW(g_app.win), 1, 1);
    }
    g_idle_add(+[](gpointer) -> gboolean { anchor_bottom_left(); return G_SOURCE_REMOVE; }, nullptr);
}

static gboolean on_face_click(GtkWidget*, GdkEventButton* ev, gpointer) {
    if (ev->button == 1) {
        toggle_body_visibility();
        return TRUE;
    }
    return FALSE;
}

static void on_provider_changed(GtkComboBoxText* combo, gpointer) {
    const char* active = gtk_combo_box_text_get_active_text(combo);
    if (!active) return;
    std::string p(active);
    gtk_entry_set_text(GTK_ENTRY(g_app.endpoint_entry), default_endpoint_for(p).c_str());
    gtk_entry_set_text(GTK_ENTRY(g_app.model_entry), default_model_for(p).c_str());
}

static void apply_voice_controls_from_ui() {
    if (g_app.tts_engine_combo) {
        const char* eng = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(g_app.tts_engine_combo));
        if (eng) g_app.tts_engine = eng;
    }
    if (g_app.voice_combo) {
        const char* v = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(g_app.voice_combo));
        if (v) g_app.tts_voice = v;
    }
    if (g_app.rate_scale) {
        g_app.tts_rate = static_cast<int>(gtk_range_get_value(GTK_RANGE(g_app.rate_scale)));
    }
    if (g_app.pitch_scale) {
        g_app.tts_pitch = static_cast<int>(gtk_range_get_value(GTK_RANGE(g_app.pitch_scale)));
    }
}

static void on_save_keys(GtkButton*, gpointer) {
    const char* p = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(g_app.prov_combo));
    g_app.ai.provider     = p ? p : "ollama";
    g_app.ai.model        = gtk_entry_get_text(GTK_ENTRY(g_app.model_entry));
    g_app.ai.endpoint     = gtk_entry_get_text(GTK_ENTRY(g_app.endpoint_entry));
    g_app.ai.stt_endpoint = gtk_entry_get_text(GTK_ENTRY(g_app.stt_entry));
    g_app.ai.api_key      = gtk_entry_get_text(GTK_ENTRY(g_app.key_entry));
    if (g_app.full_access_chk) {
        g_app.full_access = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g_app.full_access_chk));
    }
    if (g_app.outside_home_chk) {
        g_app.allow_outside_home = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g_app.outside_home_chk));
    }
    if (g_app.default_browser_chk) {
        g_app.browser_mode = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g_app.default_browser_chk))
                             ? "default" : "chromium";
    }
    apply_voice_controls_from_ui();
    save_ai_config();

    std::string st = g_app.ai.provider + " (" + g_app.ai.model + ")";
    if (g_app.status_lbl) gtk_widget_set_tooltip_text(g_app.status_lbl, st.c_str());
    g_app.settings_visible = false;
    gtk_widget_hide(g_app.settings_box);
    append_chat("System", "Saved config: " + st + " | Voice: " + g_app.tts_engine + " (" + g_app.tts_voice + ")");
    g_idle_add(+[](gpointer) -> gboolean { anchor_bottom_left(); return G_SOURCE_REMOVE; }, nullptr);
}

static std::string strip_tool_markup_for_tts(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    size_t i = 0, n = s.size();
    while (i < n) {
        if (s.compare(i, 11, "<tool_call>") == 0) {
            size_t close = s.find("</tool_call>", i + 11);
            i = (close == std::string::npos) ? n : close + 12;
            out += ' ';
            continue;
        }
        if (s[i] == '<') {
            size_t gt = s.find('>', i + 1);
            if (gt != std::string::npos) {
                std::string tag = s.substr(i, gt - i + 1);
                for (char& c : tag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (tag.find("dsml") != std::string::npos) {
                    i = gt + 1;
                    out += ' ';
                    continue;
                }
            }
        }
        out += s[i++];
    }
    return out;
}

static std::string sanitize_for_tts(const std::string& s) {
    std::string src = strip_tool_markup_for_tts(s);
    auto replace_all = [](std::string& hay, const std::string& needle, const std::string& rep) {
        if (needle.empty()) return;
        size_t pos = 0;
        while ((pos = hay.find(needle, pos)) != std::string::npos) {
            hay.replace(pos, needle.size(), rep);
            pos += rep.size();
        }
    };
    // Typographic dashes/quotes -> spoken-friendly punctuation.
    replace_all(src, "\xE2\x80\x94", ", "); // em dash
    replace_all(src, "\xE2\x80\x93", "-");  // en dash
    replace_all(src, "\xE2\x88\x92", "-");  // minus sign
    replace_all(src, "\xE2\x80\x98", "'");  // left single quote
    replace_all(src, "\xE2\x80\x99", "'");  // right single quote
    replace_all(src, "\xE2\x80\x9C", "");   // left double quote
    replace_all(src, "\xE2\x80\x9D", "");   // right double quote

    std::string out;
    out.reserve(src.size());
    for (char c : src) {
        switch (c) {
            case '"': case '`': case '$': case '\\':
            case '*': case '#': case '_': case '|': case '~': case '^':
            case '{': case '}': case '[': case ']': case '<': case '>':
                out += ' '; break;
            case '\n': case '\r': case '\t': out += ' '; break;
            default: out += c;
        }
    }
    // Collapse repeated whitespace.
    std::string collapsed;
    collapsed.reserve(out.size());
    bool prev_space = false;
    for (char c : out) {
        bool sp = (c == ' ');
        if (sp && prev_space) continue;
        collapsed += c;
        prev_space = sp;
    }
    return collapsed;
}

static std::vector<std::string> split_tts_chunks(const std::string& text,
                                                 size_t max_chars = 320) {
    std::vector<std::string> chunks;
    std::string cur;
    size_t i = 0, n = text.size();
    auto flush = [&]() {
        size_t a = cur.find_first_not_of(" \t\r\n");
        size_t b = cur.find_last_not_of(" \t\r\n");
        if (a != std::string::npos) chunks.push_back(cur.substr(a, b - a + 1));
        cur.clear();
    };
    while (i < n) {
        char c = text[i++];
        cur += c;
        bool boundary = (c == '.' || c == '!' || c == '?' || c == '\n');
        if (boundary) {
            while (i < n && (text[i] == ' ' || text[i] == '\t')) ++i;
            if (cur.size() >= 40 || c == '\n') flush();
        } else if (cur.size() >= max_chars) {
            size_t sp = cur.find_last_of(' ');
            if (sp != std::string::npos && sp > 0) {
                std::string rest = cur.substr(sp + 1);
                cur = cur.substr(0, sp);
                flush();
                cur = rest;
            } else {
                flush();
            }
        }
    }
    flush();
    return chunks;
}

static gboolean on_talk_anim_tick(gpointer) {
    if (!g_app.speaking) return G_SOURCE_REMOVE;
    g_app.talk_frame++;
    gtk_widget_queue_draw(g_app.face_area);
    return G_SOURCE_CONTINUE;
}

static void stop_speaking_now() {
    ++g_speak_gen;
    g_app.speaking = false;
    g_app.talk_frame = 0;
    int rc1 = system("spd-say -C >/dev/null 2>&1");
    int rc2 = system("pkill -x piper >/dev/null 2>&1; pkill -x aplay >/dev/null 2>&1; pkill -x paplay >/dev/null 2>&1; pkill -x spd-say >/dev/null 2>&1; pkill -x espeak-ng >/dev/null 2>&1");
    (void)rc1;
    (void)rc2;
    if (g_app.shutup_btn) gtk_widget_set_sensitive(g_app.shutup_btn, FALSE);
    if (g_app.face_area) gtk_widget_queue_draw(g_app.face_area);
}

static void speak_async(const std::string& text) {
    if (!g_app.voice_mode || text.empty()) return;
    std::string clean = sanitize_for_tts(text);
    if (clean.empty()) return;
    std::string eng = g_app.tts_engine;
    std::string voice = g_app.tts_voice;
    int rate = g_app.tts_rate;
    int pitch = g_app.tts_pitch;

    uint64_t gen = ++g_speak_gen;
    g_app.speaking = true;
    if (g_app.shutup_btn) gtk_widget_set_sensitive(g_app.shutup_btn, TRUE);
    g_timeout_add(120, on_talk_anim_tick, nullptr);

    std::thread([clean, eng, voice, rate, pitch, gen]() {
        const char* home = std::getenv("HOME");
        std::string hdir = home ? home : "/tmp";
        std::string piper_bin = hdir + "/.local/bin/piper";
        std::string piper_model = hdir + "/.local/share/piper-voices/en_US-lessac-medium.onnx";
        bool has_piper = (access(piper_model.c_str(), R_OK) == 0) &&
                         ((access(piper_bin.c_str(), X_OK) == 0) || system("command -v piper >/dev/null 2>&1") == 0);
        bool has_spd = system("command -v spd-say >/dev/null 2>&1") == 0;
        bool has_espeak = system("command -v espeak-ng >/dev/null 2>&1") == 0;
        const std::string tmp_path = "/tmp/verity_tts_chunk.txt";

        std::vector<std::string> chunks = split_tts_chunks(clean);
        for (const std::string& chunk : chunks) {
            if (g_speak_gen.load() != gen) break;
            if (chunk.empty()) continue;
            std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
            ofs << chunk;
            ofs.close();

            std::string cmd;
            if (eng == "piper" && has_piper) {
                std::string bin = (access(piper_bin.c_str(), X_OK) == 0) ? piper_bin : "piper";
                double lscale = std::max(0.6, std::min(1.6, 1.0 - (rate / 120.0)));
                char lbuf[32];
                snprintf(lbuf, sizeof(lbuf), "%.2f", lscale);
                cmd = "\"" + bin + "\" --model \"" + piper_model +
                      "\" --length_scale " + std::string(lbuf) +
                      " --output_file /tmp/verity_piper.wav < \"" + tmp_path +
                      "\" >/dev/null 2>&1 && aplay -q /tmp/verity_piper.wav >/dev/null 2>&1";
            } else if (has_spd) {
                std::string spd_v = voice;
                for (char& ch : spd_v) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (spd_v.find("neural") != std::string::npos || spd_v.empty()) {
                    spd_v = "female1";
                }
                cmd = "spd-say -w -t \"" + spd_v + "\" -r " + std::to_string(rate) +
                      " -p " + std::to_string(pitch) + " < \"" + tmp_path +
                      "\" >/dev/null 2>&1";
            } else if (has_espeak) {
                cmd = "espeak-ng -f \"" + tmp_path + "\" >/dev/null 2>&1";
            }
            if (!cmd.empty()) {
                int rc = system(cmd.c_str());
                (void)rc;
            }
            if (g_speak_gen.load() != gen) break;
        }

        auto* genp = new uint64_t(gen);
        g_idle_add(+[](gpointer p) -> gboolean {
            uint64_t finished = *static_cast<uint64_t*>(p);
            delete static_cast<uint64_t*>(p);
            if (g_speak_gen.load() == finished) {
                g_app.speaking = false;
                g_app.talk_frame = 0;
                if (g_app.shutup_btn) gtk_widget_set_sensitive(g_app.shutup_btn, FALSE);
                gtk_widget_queue_draw(g_app.face_area);
            }
            return G_SOURCE_REMOVE;
        }, genp);
    }).detach();
}

struct AsyncResult {
    AiResponse resp;
};

struct StreamChunkMsg {
    std::string chunk;
};

static gboolean on_stream_chunk(gpointer data) {
    auto* m = static_cast<StreamChunkMsg*>(data);
    append_chat_raw(m->chunk);
    delete m;
    return G_SOURCE_REMOVE;
}

struct StatusMsg {
    bool busy = false;
    std::string phase;
    std::string tool;
};

static gboolean on_status_update(gpointer data) {
    auto* m = static_cast<StatusMsg*>(data);
    // A poll already in flight when Stop was pressed may report a stale non-cancel phase.
    if (g_cancel_flag.load() && m->busy && m->phase != "cancelling") {
        delete m;
        return G_SOURCE_REMOVE;
    }
    apply_status_ui(m->busy, m->phase, m->tool);
    delete m;
    return G_SOURCE_REMOVE;
}

static gboolean on_status_poll_tick(gpointer) {
    if (!g_app.thinking) {
        g_app.status_poll_id = 0;
        return G_SOURCE_REMOVE;
    }
    if (g_status_poll_inflight.exchange(true)) {
        return G_SOURCE_CONTINUE;
    }
    std::thread([]() {
        std::string raw = agent_status();
        g_status_poll_inflight.store(false);
        if (raw.empty()) return;
        bool busy = agent_json_bool(raw, "busy");
        std::string phase = json_mini::extract_string_field(raw, "phase");
        std::string tool = json_mini::extract_string_field(raw, "current_tool");
        g_idle_add(on_status_update, new StatusMsg{busy, phase, tool});
    }).detach();
    return G_SOURCE_CONTINUE;
}

static void start_status_poll() {
    if (g_app.status_poll_id != 0) return;
    g_app.status_poll_id = g_timeout_add(1000, on_status_poll_tick, nullptr);
}

static void stop_status_poll() {
    if (g_app.status_poll_id != 0) {
        g_source_remove(g_app.status_poll_id);
        g_app.status_poll_id = 0;
    }
}

static gboolean on_ai_done(gpointer data) {
    auto* r = static_cast<AsyncResult*>(data);
    stop_status_poll();
    g_app.thinking = false;
    gtk_widget_set_sensitive(g_app.send_btn, TRUE);
    bool was_cancelled = g_cancel_flag.exchange(false);
    apply_status_ui(false, "idle", "");
    gtk_widget_queue_draw(g_app.face_area);
    if (was_cancelled) {
        append_chat_raw("\n[Stopped]");
    } else if (!r->resp.ok) {
        append_chat_raw("\n[Error] " + r->resp.text);
    } else if (g_app.voice_mode) {
        speak_async(r->resp.text);
    }
    delete r;
    return G_SOURCE_REMOVE;
}

static void set_vision_btns_sensitive(bool sens) {
    if (g_app.screen_btn)  gtk_widget_set_sensitive(g_app.screen_btn, sens);
    if (g_app.explain_btn) gtk_widget_set_sensitive(g_app.explain_btn, sens);
    if (g_app.ocr_btn)     gtk_widget_set_sensitive(g_app.ocr_btn, sens);
    if (g_app.solve_btn)   gtk_widget_set_sensitive(g_app.solve_btn, sens);
}

static void reanchor_idle() {
    g_idle_add(+[](gpointer) -> gboolean { anchor_bottom_left(); return G_SOURCE_REMOVE; }, nullptr);
}

struct ScreenCaptureMsg {
    bool ok = false;
    std::string thumb_path;
    std::string error;
};

static gboolean on_screen_capture_done(gpointer data) {
    auto* m = static_cast<ScreenCaptureMsg*>(data);
    g_app.screen_busy = false;
    set_vision_btns_sensitive(true);
    if (m->ok) {
        GError* err = nullptr;
        GdkPixbuf* pb = gdk_pixbuf_new_from_file_at_scale(m->thumb_path.c_str(), 300, 120, TRUE, &err);
        if (pb) {
            if (g_app.preview_img) gtk_image_set_from_pixbuf(GTK_IMAGE(g_app.preview_img), pb);
            g_object_unref(pb);
            if (!g_app.body_visible) {
                g_app.body_visible = true;
                if (g_app.body_box) gtk_widget_show(g_app.body_box);
                if (g_app.hide_btn) gtk_button_set_label(GTK_BUTTON(g_app.hide_btn), "👁");
            }
            if (g_app.preview_box) gtk_widget_show_all(g_app.preview_box);
            reanchor_idle();
        } else {
            if (err) g_error_free(err);
            append_chat("Verity", "Screen captured, but the preview image could not be loaded.");
        }
    } else {
        append_chat("Verity", m->error.empty() ? "Screen capture failed." : m->error);
    }
    delete m;
    return G_SOURCE_REMOVE;
}

static void trigger_screen_capture(const std::string& mode) {
    if (g_app.screen_busy || g_app.thinking) return;
    g_app.screen_busy = true;
    set_vision_btns_sensitive(false);
    std::string m = mode;
    std::thread([m]() {
        auto* out = new ScreenCaptureMsg{};
        if (!agent_health()) {
            out->error = "Verity agent is offline (start the local agent on :8765).";
        } else {
            std::string raw = agent_capture(m);
            std::string thumb = json_mini::extract_string_field(raw, "thumb_path");
            if (thumb.empty()) thumb = "/tmp/verity_screen_thumb.png";
            if (!raw.empty() && access(thumb.c_str(), R_OK) == 0) {
                out->ok = true;
                out->thumb_path = thumb;
            } else {
                std::string err = json_mini::extract_string_field(raw, "detail");
                if (err.empty()) err = json_mini::extract_string_field(raw, "error");
                out->error = err.empty() ? "Screen capture failed." : err;
            }
        }
        g_idle_add(on_screen_capture_done, out);
    }).detach();
}

struct VisionMsg {
    std::string text;
};

static gboolean on_vision_done(gpointer data) {
    auto* m = static_cast<VisionMsg*>(data);
    g_app.thinking = false;
    set_vision_btns_sensitive(true);
    if (g_app.face_area) gtk_widget_queue_draw(g_app.face_area);
    append_chat("Verity", m->text.empty() ? "(no result)" : m->text);
    delete m;
    return G_SOURCE_REMOVE;
}

static void trigger_vision_action(const std::string& kind) {
    if (g_app.screen_busy || g_app.thinking) return;
    set_vision_btns_sensitive(false);
    g_app.thinking = true;
    if (g_app.face_area) gtk_widget_queue_draw(g_app.face_area);
    std::string k = kind;
    std::thread([k]() {
        auto* out = new VisionMsg{};
        if (!agent_health()) {
            out->text = "Verity agent is offline (start the local agent on :8765).";
        } else if (k == "explain") {
            std::string raw = agent_explain("Explain what is shown on screen and extract the key text");
            std::string v = json_mini::extract_string_field(raw, "answer");
            if (v.empty()) v = json_mini::extract_string_field(raw, "detail");
            out->text = v.empty() ? raw : v;
        } else if (k == "ocr") {
            std::string raw = agent_post_json("/vision/ocr", "{}", 120);
            std::string v = json_mini::extract_string_field(raw, "text");
            if (v.empty()) v = json_mini::extract_string_field(raw, "detail");
            out->text = v.empty() ? raw : v;
        } else {
            std::string raw = agent_post_json("/vision/solve", "{}", 120);
            std::string v = json_mini::extract_string_field(raw, "result");
            if (v.empty()) v = json_mini::extract_string_field(raw, "symbolic");
            if (v.empty()) v = json_mini::extract_string_field(raw, "error");
            if (v.empty()) v = json_mini::extract_string_field(raw, "detail");
            out->text = v.empty() ? raw : v;
        }
        g_idle_add(on_vision_done, out);
    }).detach();
}

struct ApprovalMsg {
    std::string action_id;
    std::string tool;
};

struct ResolveMsg {
    std::string raw;
};

static gboolean on_resolve_done(gpointer data) {
    auto* m = static_cast<ResolveMsg*>(data);
    append_chat("Verity", m->raw.empty() ? "Done." : m->raw);
    delete m;
    return G_SOURCE_REMOVE;
}

static gboolean on_approval_required(gpointer data) {
    auto* m = static_cast<ApprovalMsg*>(data);
    g_app.pending_action_id = m->action_id;
    std::string label = m->tool.empty()
        ? "Verity wants to run a device action — approve?"
        : "Verity wants to run '" + m->tool + "' — approve?";
    if (g_app.approval_lbl) gtk_label_set_text(GTK_LABEL(g_app.approval_lbl), label.c_str());
    if (g_app.approve_btn) gtk_widget_set_sensitive(g_app.approve_btn, TRUE);
    if (g_app.deny_btn) gtk_widget_set_sensitive(g_app.deny_btn, TRUE);
    if (g_app.approval_box) gtk_widget_show_all(g_app.approval_box);
    reanchor_idle();
    delete m;
    return G_SOURCE_REMOVE;
}

static void resolve_pending_action(bool approve) {
    if (g_app.pending_action_id.empty()) return;
    std::string id = g_app.pending_action_id;
    g_app.pending_action_id.clear();
    if (g_app.approval_box) gtk_widget_hide(g_app.approval_box);
    if (g_app.win) gtk_window_resize(GTK_WINDOW(g_app.win), 1, 1);
    reanchor_idle();
    std::thread([id, approve]() {
        auto* out = new ResolveMsg{agent_resolve(id, approve)};
        g_idle_add(on_resolve_done, out);
    }).detach();
}

static void send_prompt_text(const std::string& prompt) {
    if (g_app.thinking || prompt.empty()) return;
    // A manual reply supersedes any pending approval bar to avoid a stale action.
    if (g_app.approval_box) gtk_widget_hide(g_app.approval_box);
    g_app.pending_action_id.clear();
    append_chat("You", prompt);
    append_chat("Verity", ""); // start Verity line for live token streaming

    g_cancel_flag.store(false);
    g_app.thinking = true;
    gtk_widget_set_sensitive(g_app.send_btn, FALSE);
    apply_status_ui(true, "thinking", "");
    start_status_poll();

    AiConfig cfg = g_app.ai;
    std::thread([cfg, prompt]() {
        // Prefer the local Verity Agent when its daemon is running.
        if (agent_health()) {
            AiResponse acc;
            acc.ok = true;
            agent_chat_stream(prompt, [&acc](const AgentEvent& ev) {
                if (ev.type == "token") {
                    acc.text += ev.text;
                    g_idle_add(on_stream_chunk, new StreamChunkMsg{ev.text});
                } else if (ev.type == "status") {
                    bool busy = ev.busy;
                    std::string phase = ev.phase;
                    if (phase.empty()) phase = busy ? "thinking" : "idle";
                    g_idle_add(on_status_update, new StatusMsg{busy, phase, ev.tool});
                } else if (ev.type == "tool_start") {
                    g_idle_add(on_stream_chunk, new StreamChunkMsg{"\n[" + ev.tool + "] "});
                    g_idle_add(on_status_update, new StatusMsg{true, "tool", ev.tool});
                } else if (ev.type == "tool_result") {
                    // quiet success; errors surface via chat text if any
                } else if (ev.type == "done") {
                    // Never drop a final message even if the agent skipped token streaming.
                    if (acc.text.empty() && !ev.text.empty()) {
                        acc.text = ev.text;
                        g_idle_add(on_stream_chunk, new StreamChunkMsg{ev.text});
                    }
                } else if (ev.type == "approval_required") {
                    std::string aid = !ev.action_id.empty() ? ev.action_id : ev.text;
                    g_idle_add(on_approval_required, new ApprovalMsg{aid, ev.tool});
                    g_idle_add(on_status_update, new StatusMsg{true, "waiting_approval", ev.tool});
                } else if (ev.type == "error") {
                    acc.ok = false;
                    acc.text = ev.text;
                }
            }, 180, "default", &g_cancel_flag);
            g_idle_add(on_ai_done, new AsyncResult{acc});
            return;
        }
        AiResponse res = query_ai_stream(cfg, prompt, [](const std::string& tok) {
            g_idle_add(on_stream_chunk, new StreamChunkMsg{tok});
        });
        g_idle_add(on_ai_done, new AsyncResult{res});
    }).detach();
}

static void trigger_send() {
    const char* txt = gtk_entry_get_text(GTK_ENTRY(g_app.prompt_entry));
    if (!txt || txt[0] == '\0') return;
    std::string prompt(txt);
    gtk_entry_set_text(GTK_ENTRY(g_app.prompt_entry), "");
    send_prompt_text(prompt);
}

static gboolean on_stt_done(gpointer data) {
    auto* r = static_cast<AsyncResult*>(data);
    g_app.thinking = false;
    gtk_widget_set_sensitive(g_app.mic_btn, TRUE);
    gtk_widget_queue_draw(g_app.face_area);
    if (r->resp.ok) {
        send_prompt_text(r->resp.text);
    } else {
        append_chat("Mic", r->resp.text);
    }
    delete r;
    return G_SOURCE_REMOVE;
}

static void toggle_mic_recording() {
    if (!g_app.recording) {
        unlink(MIC_WAV_PATH);
        pid_t pid = fork();
        if (pid == 0) {
            if (system("command -v pw-record >/dev/null 2>&1") == 0) {
                execlp("pw-record", "pw-record", "--rate", "16000", "--channels", "1", MIC_WAV_PATH, nullptr);
            } else {
                execlp("arecord", "arecord", "-f", "S16_LE", "-r", "16000", "-c", "1", MIC_WAV_PATH, nullptr);
            }
            _exit(127);
        }
        if (pid > 0) {
            g_app.rec_pid = pid;
            g_app.recording = true;
            gtk_button_set_label(GTK_BUTTON(g_app.mic_btn), "⏹");
            gtk_style_context_remove_class(gtk_widget_get_style_context(g_app.mic_btn), "ts-ai-btn");
            gtk_style_context_add_class(gtk_widget_get_style_context(g_app.mic_btn), "ts-ai-rec");
            gtk_widget_queue_draw(g_app.face_area);
        }
    } else {
        if (g_app.rec_pid > 0) {
            kill(g_app.rec_pid, SIGINT);
            waitpid(g_app.rec_pid, nullptr, 0);
            g_app.rec_pid = -1;
        }
        g_app.recording = false;
        g_app.thinking = true;
        gtk_button_set_label(GTK_BUTTON(g_app.mic_btn), "🎤");
        gtk_style_context_remove_class(gtk_widget_get_style_context(g_app.mic_btn), "ts-ai-rec");
        gtk_style_context_add_class(gtk_widget_get_style_context(g_app.mic_btn), "ts-ai-btn");
        gtk_widget_set_sensitive(g_app.mic_btn, FALSE);
        gtk_widget_queue_draw(g_app.face_area);

        AiConfig cfg = g_app.ai;
        std::thread([cfg]() {
            auto* out = new AsyncResult{transcribe_audio_wav(cfg, MIC_WAV_PATH)};
            g_idle_add(on_stt_done, out);
        }).detach();
    }
}

static gboolean on_theme_tick(gpointer) {
    load_theme_colors();
    return G_SOURCE_CONTINUE;
}

static void on_screen_menu_activate(GtkMenuItem* item, gpointer) {
    const char* mode = static_cast<const char*>(g_object_get_data(G_OBJECT(item), "mode"));
    trigger_screen_capture(mode ? mode : "full");
}

static gboolean on_screen_btn_press(GtkWidget*, GdkEventButton* ev, gpointer) {
    if (ev->button != 3) return FALSE;
    GtkWidget* menu = gtk_menu_new();
    const char* labels[] = {"Full Screen", "Region", "Window"};
    const char* modes[]  = {"full", "region", "window"};
    for (int i = 0; i < 3; ++i) {
        GtkWidget* item = gtk_menu_item_new_with_label(labels[i]);
        g_object_set_data_full(G_OBJECT(item), "mode", g_strdup(modes[i]), g_free);
        g_signal_connect(item, "activate", G_CALLBACK(on_screen_menu_activate), nullptr);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    }
    gtk_widget_show_all(menu);
    gtk_menu_popup_at_pointer(GTK_MENU(menu), reinterpret_cast<GdkEvent*>(ev));
    return TRUE;
}

int main(int argc, char** argv) {
    SingleInstanceLock instance_lock("theme-companion");
    if (!instance_lock.acquired()) {
        const std::string& pid = instance_lock.running_pid();
        if (pid.empty()) {
            std::fprintf(stderr, "theme-companion is already running; exiting.\n");
        } else {
            std::fprintf(stderr,
                         "theme-companion is already running (pid %s); exiting.\n",
                         pid.c_str());
        }
        return 0;
    }

    curl_global_init(CURL_GLOBAL_DEFAULT);
    gtk_init(&argc, &argv);

    load_ai_config();

    g_app.css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(g_app.css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION
    );

    g_app.win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(g_app.win), "Verity AI Companion");
    gtk_window_set_decorated(GTK_WINDOW(g_app.win), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(g_app.win), FALSE);
    gtk_window_set_keep_above(GTK_WINDOW(g_app.win), TRUE);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(g_app.win), TRUE);
    gtk_window_set_gravity(GTK_WINDOW(g_app.win), GDK_GRAVITY_SOUTH_WEST);
    gtk_window_stick(GTK_WINDOW(g_app.win));
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.win), "ts-ai-win");

    GdkScreen* scr = gtk_widget_get_screen(g_app.win);
    GdkVisual* vis = gdk_screen_get_rgba_visual(scr);
    if (vis && gdk_screen_is_composited(scr)) {
        gtk_widget_set_visual(g_app.win, vis);
        gtk_widget_set_app_paintable(g_app.win, TRUE);
    }

    GtkWidget* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(card), "ts-ai-card");
    gtk_widget_set_size_request(card, 380, -1);

    // Header row: Verity Face + Title/Status + Mode + Keys + Hide
    GtkWidget* hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);

    g_app.face_area = gtk_drawing_area_new();
    gtk_widget_set_size_request(g_app.face_area, 48, 48);
    gtk_widget_add_events(g_app.face_area, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(g_app.face_area, "draw", G_CALLBACK(on_draw_face), nullptr);
    g_signal_connect(g_app.face_area, "button-press-event", G_CALLBACK(on_face_click), nullptr);

    GtkWidget* drag_box = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(drag_box), FALSE);
    gtk_widget_set_tooltip_text(drag_box, "Drag here to move Verity anywhere");
    gtk_widget_add_events(drag_box, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(drag_box, "button-press-event", G_CALLBACK(on_drag_press), nullptr);

    GtkWidget* title_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget* title_lbl = gtk_label_new("VERITY AI");
    gtk_label_set_xalign(GTK_LABEL(title_lbl), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(title_lbl), "ts-ai-title");

    std::string init_st = g_app.ai.provider + " (" + g_app.ai.model + ")";
    g_app.status_lbl = gtk_label_new("Idle");
    gtk_label_set_xalign(GTK_LABEL(g_app.status_lbl), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(g_app.status_lbl), PANGO_ELLIPSIZE_END);
    gtk_widget_set_tooltip_text(g_app.status_lbl, init_st.c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.status_lbl), "ts-ai-status");

    gtk_box_pack_start(GTK_BOX(title_col), title_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(title_col), g_app.status_lbl, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(drag_box), title_col);

    g_app.mode_btn = gtk_button_new_with_label("🔊");
    gtk_widget_set_tooltip_text(g_app.mode_btn, "Toggle Voice (🔊) vs Text-only (💬)");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.mode_btn), "ts-ai-btn-on");
    g_signal_connect(g_app.mode_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        g_app.voice_mode = !g_app.voice_mode;
        gtk_button_set_label(GTK_BUTTON(g_app.mode_btn), g_app.voice_mode ? "🔊" : "💬");
        auto* ctx = gtk_widget_get_style_context(g_app.mode_btn);
        if (g_app.voice_mode) {
            gtk_style_context_remove_class(ctx, "ts-ai-btn");
            gtk_style_context_add_class(ctx, "ts-ai-btn-on");
        } else {
            gtk_style_context_remove_class(ctx, "ts-ai-btn-on");
            gtk_style_context_add_class(ctx, "ts-ai-btn");
            stop_speaking_now();
        }
    }), nullptr);

    g_app.shutup_btn = gtk_button_new_with_label("🔇");
    gtk_widget_set_tooltip_text(g_app.shutup_btn, "Shut Up — stop speaking immediately");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.shutup_btn), "ts-ai-rec");
    gtk_widget_set_sensitive(g_app.shutup_btn, FALSE);
    g_signal_connect(g_app.shutup_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        stop_speaking_now();
    }), nullptr);

    g_app.screen_btn = gtk_button_new_with_label("📸");
    gtk_widget_set_tooltip_text(g_app.screen_btn, "Capture screen (left-click: full, right-click: menu)");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.screen_btn), "ts-ai-btn");
    gtk_widget_add_events(g_app.screen_btn, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(g_app.screen_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        trigger_screen_capture("full");
    }), nullptr);
    g_signal_connect(g_app.screen_btn, "button-press-event", G_CALLBACK(on_screen_btn_press), nullptr);

    g_app.keys_btn = gtk_button_new_with_label("🔑");
    gtk_widget_set_tooltip_text(g_app.keys_btn, "Provider, API Keys & Voice Controls");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.keys_btn), "ts-ai-btn");
    g_signal_connect(g_app.keys_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        g_app.settings_visible = !g_app.settings_visible;
        auto* ctx = gtk_widget_get_style_context(g_app.keys_btn);
        if (g_app.settings_visible) {
            gtk_style_context_remove_class(ctx, "ts-ai-btn");
            gtk_style_context_add_class(ctx, "ts-ai-btn-on");
            gtk_widget_show_all(g_app.settings_box);
        } else {
            gtk_style_context_remove_class(ctx, "ts-ai-btn-on");
            gtk_style_context_add_class(ctx, "ts-ai-btn");
            gtk_widget_hide(g_app.settings_box);
        }
        g_idle_add(+[](gpointer) -> gboolean { anchor_bottom_left(); return G_SOURCE_REMOVE; }, nullptr);
    }), nullptr);

    g_app.hide_btn = gtk_button_new_with_label("👁");
    gtk_widget_set_tooltip_text(g_app.hide_btn, "Hide / Show chat panel");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.hide_btn), "ts-ai-btn");
    g_signal_connect(g_app.hide_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        toggle_body_visibility();
    }), nullptr);

    g_app.new_session_btn = gtk_button_new_with_label("↺");
    gtk_widget_set_tooltip_text(g_app.new_session_btn, "New Session — clear context and transcript");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.new_session_btn), "ts-ai-btn");
    g_signal_connect(g_app.new_session_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        if (g_app.thinking) return;
        if (g_app.approval_box) gtk_widget_hide(g_app.approval_box);
        g_app.pending_action_id.clear();
        if (g_app.chat_buf) gtk_text_buffer_set_text(g_app.chat_buf, "", 0);
        gtk_widget_set_sensitive(g_app.new_session_btn, FALSE);
        std::thread([]() {
            agent_reset_session("default");
            g_idle_add(+[](gpointer) -> gboolean {
                if (g_app.new_session_btn) gtk_widget_set_sensitive(g_app.new_session_btn, TRUE);
                append_chat("System", "Started a new session.");
                return G_SOURCE_REMOVE;
            }, nullptr);
        }).detach();
    }), nullptr);

    gtk_box_pack_start(GTK_BOX(hdr), g_app.face_area, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), drag_box, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), g_app.mode_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), g_app.shutup_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), g_app.screen_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), g_app.keys_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), g_app.new_session_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), g_app.hide_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), hdr, FALSE, FALSE, 0);

    // Collapsible Body Box
    g_app.body_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);

    // Provider & BYOK Key Manager Panel
    g_app.settings_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.settings_box), "ts-ai-panel");

    g_app.prov_combo = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(g_app.prov_combo), "ollama");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(g_app.prov_combo), "openrouter");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(g_app.prov_combo), "opencode-go");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(g_app.prov_combo), "opencode");
    int active_idx = 0;
    if (g_app.ai.provider == "openrouter")       active_idx = 1;
    else if (g_app.ai.provider == "opencode-go") active_idx = 2;
    else if (g_app.ai.provider == "opencode")    active_idx = 3;
    gtk_combo_box_set_active(GTK_COMBO_BOX(g_app.prov_combo), active_idx);
    g_signal_connect(g_app.prov_combo, "changed", G_CALLBACK(on_provider_changed), nullptr);

    g_app.model_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(g_app.model_entry), "Model (e.g. llama3.2, openai/gpt-4o-mini)");
    gtk_entry_set_text(GTK_ENTRY(g_app.model_entry), g_app.ai.model.c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.model_entry), "ts-ai-entry");

    g_app.endpoint_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(g_app.endpoint_entry), "Chat Endpoint URL");
    gtk_entry_set_text(GTK_ENTRY(g_app.endpoint_entry), g_app.ai.endpoint.c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.endpoint_entry), "ts-ai-entry");

    g_app.stt_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(g_app.stt_entry), "STT Endpoint URL (for Mic)");
    gtk_entry_set_text(GTK_ENTRY(g_app.stt_entry), g_app.ai.stt_endpoint.c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.stt_entry), "ts-ai-entry");

    g_app.key_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(g_app.key_entry), "API Key (BYOK — optional for Ollama)");
    gtk_entry_set_visibility(GTK_ENTRY(g_app.key_entry), FALSE);
    gtk_entry_set_text(GTK_ENTRY(g_app.key_entry), g_app.ai.api_key.c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.key_entry), "ts-ai-entry");

    // Privileges — one switch grants Verity every capability.
    GtkWidget* priv_hdr = gtk_label_new("Privileges (Full Access = no approvals)");
    gtk_label_set_xalign(GTK_LABEL(priv_hdr), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(priv_hdr), "ts-ai-status");

    g_app.full_access_chk = gtk_check_button_new_with_label("🔓 Full Access — all privileges, no approval prompts");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g_app.full_access_chk), g_app.full_access);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.full_access_chk), "ts-ai-status");

    g_app.outside_home_chk = gtk_check_button_new_with_label("🌐 Allow file access outside home");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g_app.outside_home_chk), g_app.allow_outside_home);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.outside_home_chk), "ts-ai-status");

    g_app.default_browser_chk = gtk_check_button_new_with_label("🦁 Use system default browser (Brave/Firefox/Chrome)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g_app.default_browser_chk), g_app.browser_mode != "chromium");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.default_browser_chk), "ts-ai-status");

    // Voice Controls (Local Offline Piper Neural TTS or spd-say)
    GtkWidget* voice_hdr = gtk_label_new("Local Voice (run install-local-voice.sh for Piper)");
    gtk_label_set_xalign(GTK_LABEL(voice_hdr), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(voice_hdr), "ts-ai-status");

    GtkWidget* voice_row1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    g_app.tts_engine_combo = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(g_app.tts_engine_combo), "piper");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(g_app.tts_engine_combo), "spd-say");
    gtk_combo_box_set_active(GTK_COMBO_BOX(g_app.tts_engine_combo), g_app.tts_engine == "spd-say" ? 1 : 0);

    g_app.voice_combo = gtk_combo_box_text_new();
    const char* voices[] = {"female1", "female2", "male1", "male2", "child_female", "en-US-AriaNeural", "en-US-GuyNeural"};
    int v_idx = 0;
    for (int vi = 0; vi < 7; ++vi) {
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(g_app.voice_combo), voices[vi]);
        if (g_app.tts_voice == voices[vi]) v_idx = vi;
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(g_app.voice_combo), v_idx);

    GtkWidget* test_voice_btn = gtk_button_new_with_label("▶");
    gtk_widget_set_tooltip_text(test_voice_btn, "Test Voice");
    gtk_style_context_add_class(gtk_widget_get_style_context(test_voice_btn), "ts-ai-btn");
    g_signal_connect(test_voice_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        apply_voice_controls_from_ui();
        stop_speaking_now();
        speak_async("Hello! This is Verity speaking with your selected voice settings.");
    }), nullptr);

    gtk_box_pack_start(GTK_BOX(voice_row1), g_app.tts_engine_combo, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(voice_row1), g_app.voice_combo, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(voice_row1), test_voice_btn, FALSE, FALSE, 0);

    GtkWidget* rate_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* rate_lbl = gtk_label_new("Speed");
    gtk_style_context_add_class(gtk_widget_get_style_context(rate_lbl), "ts-ai-status");
    g_app.rate_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, -50, 50, 5);
    gtk_range_set_value(GTK_RANGE(g_app.rate_scale), g_app.tts_rate);
    gtk_box_pack_start(GTK_BOX(rate_row), rate_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(rate_row), g_app.rate_scale, TRUE, TRUE, 0);

    GtkWidget* pitch_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* pitch_lbl = gtk_label_new("Pitch");
    gtk_style_context_add_class(gtk_widget_get_style_context(pitch_lbl), "ts-ai-status");
    g_app.pitch_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, -50, 50, 5);
    gtk_range_set_value(GTK_RANGE(g_app.pitch_scale), g_app.tts_pitch);
    gtk_box_pack_start(GTK_BOX(pitch_row), pitch_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(pitch_row), g_app.pitch_scale, TRUE, TRUE, 0);

    GtkWidget* save_btn = gtk_button_new_with_label("💾");
    gtk_widget_set_tooltip_text(save_btn, "Save Provider, Keys & Voice");
    gtk_style_context_add_class(gtk_widget_get_style_context(save_btn), "ts-ai-send");
    g_signal_connect(save_btn, "clicked", G_CALLBACK(on_save_keys), nullptr);

    gtk_box_pack_start(GTK_BOX(g_app.settings_box), g_app.prov_combo, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), g_app.model_entry, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), g_app.endpoint_entry, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), g_app.stt_entry, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), g_app.key_entry, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), priv_hdr, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), g_app.full_access_chk, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), g_app.outside_home_chk, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), g_app.default_browser_chk, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), voice_hdr, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), voice_row1, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), rate_row, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), pitch_row, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), save_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.body_box), g_app.settings_box, FALSE, FALSE, 0);

    // Collapsible Screen Preview Strip (revealed after a capture)
    g_app.preview_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.preview_box), "ts-ai-panel");
    g_app.preview_img = gtk_image_new();
    gtk_box_pack_start(GTK_BOX(g_app.preview_box), g_app.preview_img, FALSE, FALSE, 0);

    GtkWidget* preview_actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    g_app.explain_btn = gtk_button_new_with_label("Explain");
    gtk_widget_set_tooltip_text(g_app.explain_btn, "Explain the current screen");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.explain_btn), "ts-ai-btn");
    g_signal_connect(g_app.explain_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        trigger_vision_action("explain");
    }), nullptr);

    g_app.ocr_btn = gtk_button_new_with_label("OCR");
    gtk_widget_set_tooltip_text(g_app.ocr_btn, "Extract text from the current screen");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.ocr_btn), "ts-ai-btn");
    g_signal_connect(g_app.ocr_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        trigger_vision_action("ocr");
    }), nullptr);

    g_app.solve_btn = gtk_button_new_with_label("Solve");
    gtk_widget_set_tooltip_text(g_app.solve_btn, "Solve the math shown on screen");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.solve_btn), "ts-ai-btn");
    g_signal_connect(g_app.solve_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        trigger_vision_action("solve");
    }), nullptr);

    GtkWidget* preview_close = gtk_button_new_with_label("✕");
    gtk_widget_set_tooltip_text(preview_close, "Hide the screen preview");
    gtk_style_context_add_class(gtk_widget_get_style_context(preview_close), "ts-ai-btn");
    g_signal_connect(preview_close, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        if (g_app.preview_box) gtk_widget_hide(g_app.preview_box);
        if (g_app.win) gtk_window_resize(GTK_WINDOW(g_app.win), 1, 1);
        reanchor_idle();
    }), nullptr);

    gtk_box_pack_start(GTK_BOX(preview_actions), g_app.explain_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(preview_actions), g_app.ocr_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(preview_actions), g_app.solve_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(preview_actions), preview_close, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.preview_box), preview_actions, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.body_box), g_app.preview_box, FALSE, FALSE, 0);

    // Scrollable Chat View
    GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(scroll, -1, 195);
    gtk_style_context_add_class(gtk_widget_get_style_context(scroll), "ts-ai-scroll");

    g_app.chat_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(g_app.chat_view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(g_app.chat_view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(g_app.chat_view), 8);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(g_app.chat_view), 8);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(g_app.chat_view), 6);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(g_app.chat_view), 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.chat_view), "ts-ai-chat");
    g_app.chat_buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(g_app.chat_view));
    gtk_container_add(GTK_CONTAINER(scroll), g_app.chat_view);
    gtk_box_pack_start(GTK_BOX(g_app.body_box), scroll, TRUE, TRUE, 0);

    // Docked Tool-Approval Bar (revealed when the agent needs confirmation)
    g_app.approval_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.approval_box), "ts-ai-panel");

    g_app.approval_lbl = gtk_label_new("Verity wants to run an action — approve?");
    gtk_label_set_line_wrap(GTK_LABEL(g_app.approval_lbl), TRUE);
    gtk_label_set_xalign(GTK_LABEL(g_app.approval_lbl), 0.0);
    gtk_widget_set_size_request(g_app.approval_lbl, 290, -1);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.approval_lbl), "ts-ai-label");
    gtk_box_pack_start(GTK_BOX(g_app.approval_box), g_app.approval_lbl, FALSE, FALSE, 0);

    GtkWidget* appr_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_set_homogeneous(GTK_BOX(appr_row), TRUE);

    g_app.approve_btn = gtk_button_new_with_label("Approve");
    gtk_widget_set_tooltip_text(g_app.approve_btn, "Allow this action");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.approve_btn), "ts-ai-send");
    g_signal_connect(g_app.approve_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        resolve_pending_action(true);
    }), nullptr);

    g_app.deny_btn = gtk_button_new_with_label("Deny");
    gtk_widget_set_tooltip_text(g_app.deny_btn, "Block this action");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.deny_btn), "ts-ai-btn");
    g_signal_connect(g_app.deny_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        resolve_pending_action(false);
    }), nullptr);

    gtk_box_pack_start(GTK_BOX(appr_row), g_app.approve_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(appr_row), g_app.deny_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.approval_box), appr_row, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.body_box), g_app.approval_box, FALSE, FALSE, 0);

    // Prompt Input Row + Mic + Send
    GtkWidget* inp_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    g_app.prompt_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(g_app.prompt_entry), "Type or use Mic...");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.prompt_entry), "ts-ai-entry");
    g_signal_connect(g_app.prompt_entry, "activate", G_CALLBACK(+[](GtkEntry*, gpointer) {
        trigger_send();
    }), nullptr);

    g_app.mic_btn = gtk_button_new_with_label("🎤");
    gtk_widget_set_tooltip_text(g_app.mic_btn, "Record voice (click ⏹ to stop & send)");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.mic_btn), "ts-ai-btn");
    g_signal_connect(g_app.mic_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        toggle_mic_recording();
    }), nullptr);

    g_app.send_btn = gtk_button_new_with_label("➤");
    gtk_widget_set_tooltip_text(g_app.send_btn, "Send message");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.send_btn), "ts-ai-send");
    g_signal_connect(g_app.send_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        trigger_send();
    }), nullptr);

    g_app.stop_btn = gtk_button_new_with_label("⏹");
    gtk_widget_set_tooltip_text(g_app.stop_btn, "Stop current response");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.stop_btn), "ts-ai-rec");
    gtk_widget_set_sensitive(g_app.stop_btn, FALSE);
    g_signal_connect(g_app.stop_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        g_cancel_flag.store(true);
        apply_status_ui(true, "cancelling", "");
        stop_speaking_now();
        if (g_app.approval_box) gtk_widget_hide(g_app.approval_box);
        g_app.pending_action_id.clear();
        std::thread([]() { agent_cancel(); }).detach();
    }), nullptr);

    gtk_box_pack_start(GTK_BOX(inp_row), g_app.prompt_entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(inp_row), g_app.mic_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(inp_row), g_app.stop_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(inp_row), g_app.send_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.body_box), inp_row, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(card), g_app.body_box, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(g_app.win), card);

    load_theme_colors();
    append_chat("Verity", "Hi! Use Mic or type below. Toggle 'Talk'/'Text' for voice, or click 'Keys' for Ollama / OpenRouter / OpenCode BYOK.");

    gtk_widget_show_all(g_app.win);
    gtk_widget_hide(g_app.settings_box);
    gtk_widget_hide(g_app.preview_box);
    gtk_widget_hide(g_app.approval_box);

    int saved_x = 0, saved_y = 0;
    int win_w = 0, win_h = 0;
    gtk_window_get_size(GTK_WINDOW(g_app.win), &win_w, &win_h);
    bool have_saved_pos = load_window_pos(saved_x, saved_y);
    if (have_saved_pos && rect_visible_on_any_monitor(saved_x, saved_y, win_w, win_h)) {
        g_app.user_moved = true;
        gtk_window_move(GTK_WINDOW(g_app.win), saved_x, saved_y);
    } else {
        g_app.user_moved = false;
        if (have_saved_pos) {
            std::remove((config_dir() + "/companion-pos.json").c_str());
        }
        anchor_bottom_left();
    }

    g_signal_connect(g_app.win, "configure-event", G_CALLBACK(on_win_configure), nullptr);
    g_signal_connect(g_app.win, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer) {
        stop_status_poll();
        gtk_main_quit();
    }), nullptr);
    g_timeout_add_seconds(2, on_theme_tick, nullptr);

    gtk_main();
    curl_global_cleanup();
    return 0;
}
