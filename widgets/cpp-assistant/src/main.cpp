#include "ai_client.hpp"
#include "json_mini.hpp"

#include <cairo.h>
#include <gdk/gdk.h>
#include <gtk/gtk.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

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
        << "  \"tts_pitch\": \"" << g_app.tts_pitch << "\"\n"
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

// Draw Verity (Minecraft ARG yellow smiley sphere) in Cairo, synced with system theme halo
static gboolean on_draw_face(GtkWidget* widget, cairo_t* cr, gpointer) {
    int w = gtk_widget_get_allocated_width(widget);
    int h = gtk_widget_get_allocated_height(widget);
    double cx = w / 2.0, cy = h / 2.0;
    double r = std::min(w, h) * 0.42;

    double ar, ag, ab;
    hex_to_rgba(g_app.recording ? g_app.theme.error : g_app.theme.accent, ar, ag, ab);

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
    apply_voice_controls_from_ui();
    save_ai_config();

    std::string st = g_app.ai.provider + " (" + g_app.ai.model + ")";
    gtk_label_set_text(GTK_LABEL(g_app.status_lbl), st.c_str());
    g_app.settings_visible = false;
    gtk_widget_hide(g_app.settings_box);
    append_chat("System", "Saved config: " + st + " | Voice: " + g_app.tts_engine + " (" + g_app.tts_voice + ")");
    g_idle_add(+[](gpointer) -> gboolean { anchor_bottom_left(); return G_SOURCE_REMOVE; }, nullptr);
}

static std::string sanitize_for_tts(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '"' || c == '`' || c == '$' || c == '\\') out += ' ';
        else if (c == '\n' || c == '\r') out += ' ';
        else out += c;
    }
    if (out.size() > 600) out = out.substr(0, 600);
    return out;
}

static gboolean on_talk_anim_tick(gpointer) {
    if (!g_app.speaking) return G_SOURCE_REMOVE;
    g_app.talk_frame++;
    gtk_widget_queue_draw(g_app.face_area);
    return G_SOURCE_CONTINUE;
}

static void stop_speaking_now() {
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
    std::string eng = g_app.tts_engine;
    std::string voice = g_app.tts_voice;
    int rate = g_app.tts_rate;
    int pitch = g_app.tts_pitch;

    g_app.speaking = true;
    if (g_app.shutup_btn) gtk_widget_set_sensitive(g_app.shutup_btn, TRUE);
    g_timeout_add(120, on_talk_anim_tick, nullptr);

    std::thread([clean, eng, voice, rate, pitch]() {
        const char* home = std::getenv("HOME");
        std::string hdir = home ? home : "/tmp";
        std::string piper_bin = hdir + "/.local/bin/piper";
        std::string piper_model = hdir + "/.local/share/piper-voices/en_US-lessac-medium.onnx";
        bool has_piper = (access(piper_model.c_str(), R_OK) == 0) &&
                         ((access(piper_bin.c_str(), X_OK) == 0) || system("command -v piper >/dev/null 2>&1") == 0);

        std::string cmd;
        if (eng == "piper" && has_piper) {
            std::string bin = (access(piper_bin.c_str(), X_OK) == 0) ? piper_bin : "piper";
            // length-scale: <1 faster, >1 slower
            double lscale = std::max(0.6, std::min(1.6, 1.0 - (rate / 120.0)));
            char lbuf[32];
            snprintf(lbuf, sizeof(lbuf), "%.2f", lscale);
            cmd = "printf '%s\\n' \"" + clean + "\" | \"" + bin + "\" --model \"" + piper_model +
                  "\" --length_scale " + std::string(lbuf) +
                  " --output_file /tmp/verity_piper.wav >/dev/null 2>&1 && aplay -q /tmp/verity_piper.wav >/dev/null 2>&1";
        } else if (system("command -v spd-say >/dev/null 2>&1") == 0) {
            std::string spd_v = voice;
            for (char& ch : spd_v) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (spd_v.find("neural") != std::string::npos || spd_v.empty()) {
                spd_v = "female1";
            }
            cmd = "spd-say -w -t \"" + spd_v + "\" -r " + std::to_string(rate) +
                  " -p " + std::to_string(pitch) + " \"" + clean + "\" >/dev/null 2>&1";
        } else if (system("command -v espeak-ng >/dev/null 2>&1") == 0) {
            cmd = "espeak-ng \"" + clean + "\" >/dev/null 2>&1";
        }
        if (!cmd.empty()) {
            int rc = system(cmd.c_str());
            (void)rc;
        }
        g_idle_add(+[](gpointer) -> gboolean {
            g_app.speaking = false;
            g_app.talk_frame = 0;
            if (g_app.shutup_btn) gtk_widget_set_sensitive(g_app.shutup_btn, FALSE);
            gtk_widget_queue_draw(g_app.face_area);
            return G_SOURCE_REMOVE;
        }, nullptr);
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

static gboolean on_ai_done(gpointer data) {
    auto* r = static_cast<AsyncResult*>(data);
    g_app.thinking = false;
    gtk_widget_set_sensitive(g_app.send_btn, TRUE);
    gtk_widget_queue_draw(g_app.face_area);
    if (!r->resp.ok) {
        append_chat_raw("\n[Error] " + r->resp.text);
    } else if (g_app.voice_mode) {
        speak_async(r->resp.text);
    }
    delete r;
    return G_SOURCE_REMOVE;
}

static void send_prompt_text(const std::string& prompt) {
    if (g_app.thinking || prompt.empty()) return;
    append_chat("You", prompt);
    append_chat("Verity", ""); // start Verity line for live token streaming

    g_app.thinking = true;
    gtk_widget_set_sensitive(g_app.send_btn, FALSE);
    gtk_widget_queue_draw(g_app.face_area);

    AiConfig cfg = g_app.ai;
    std::thread([cfg, prompt]() {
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

int main(int argc, char** argv) {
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
    gtk_widget_set_size_request(card, 340, -1);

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
    g_app.status_lbl = gtk_label_new(init_st.c_str());
    gtk_label_set_xalign(GTK_LABEL(g_app.status_lbl), 0.0);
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

    gtk_box_pack_start(GTK_BOX(hdr), g_app.face_area, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), drag_box, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), g_app.mode_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), g_app.shutup_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), g_app.keys_btn, FALSE, FALSE, 0);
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
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), voice_hdr, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), voice_row1, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), rate_row, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), pitch_row, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.settings_box), save_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.body_box), g_app.settings_box, FALSE, FALSE, 0);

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

    gtk_box_pack_start(GTK_BOX(inp_row), g_app.prompt_entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(inp_row), g_app.mic_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(inp_row), g_app.send_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(g_app.body_box), inp_row, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(card), g_app.body_box, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(g_app.win), card);

    load_theme_colors();
    append_chat("Verity", "Hi! Use Mic or type below. Toggle 'Talk'/'Text' for voice, or click 'Keys' for Ollama / OpenRouter / OpenCode BYOK.");

    gtk_widget_show_all(g_app.win);
    gtk_widget_hide(g_app.settings_box);

    int saved_x = 0, saved_y = 0;
    if (load_window_pos(saved_x, saved_y)) {
        g_app.user_moved = true;
        gtk_window_move(GTK_WINDOW(g_app.win), saved_x, saved_y);
    } else {
        anchor_bottom_left();
    }

    g_signal_connect(g_app.win, "configure-event", G_CALLBACK(on_win_configure), nullptr);
    g_signal_connect(g_app.win, "destroy", G_CALLBACK(gtk_main_quit), nullptr);
    g_timeout_add_seconds(2, on_theme_tick, nullptr);

    gtk_main();
    curl_global_cleanup();
    return 0;
}
