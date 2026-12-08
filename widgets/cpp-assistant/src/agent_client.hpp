#pragma once
// agent_client.hpp — libcurl client for the local Verity Agent (127.0.0.1:8765)
#include "json_mini.hpp"
#include <curl/curl.h>
#include <atomic>
#include <fstream>
#include <functional>
#include <string>

struct AgentEvent {
    std::string type;       // token | thought | tool_start | tool_result | approval_required | status | done | error
    std::string text;       // human-readable payload (token text / error message)
    std::string tool;       // tool name for tool_start / tool_result / approval_required
    std::string action_id;  // action id for approval_required
    std::string phase;      // status events: idle | thinking | tool | waiting_approval | cancelling
    bool busy = false;      // status events: overall busy flag
};

inline bool agent_json_bool(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    size_t p = pos + needle.size();
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    if (p >= json.size() || json[p] != ':') return false;
    ++p;
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    return json.compare(p, 4, "true") == 0;
}

inline std::string agent_base_url() {
    const char* env = std::getenv("VERITY_AGENT_URL");
    return env ? std::string(env) : "http://127.0.0.1:8765";
}

inline std::string agent_token() {
    const char* home = std::getenv("HOME");
    std::string path = std::string(home ? home : "/tmp") + "/.config/theme-switcher/agent-token";
    std::ifstream ifs(path);
    if (!ifs.is_open()) return {};
    std::string tok;
    std::getline(ifs, tok);
    while (!tok.empty() && (tok.back() == '\n' || tok.back() == '\r' || tok.back() == ' ')) tok.pop_back();
    return tok;
}

inline struct curl_slist* agent_headers() {
    struct curl_slist* h = nullptr;
    h = curl_slist_append(h, "Content-Type: application/json");
    std::string tok = agent_token();
    if (!tok.empty()) {
        std::string auth = "X-Verity-Token: " + tok;
        h = curl_slist_append(h, auth.c_str());
    }
    return h;
}

inline size_t agent_write_cb(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    static_cast<std::string*>(userp)->append(static_cast<char*>(contents), total);
    return total;
}

inline bool agent_health(int timeout_ms = 800) {
    CURL* curl = curl_easy_init();
    if (!curl) return false;
    std::string url = agent_base_url() + "/health";
    std::string raw;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, agent_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &raw);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeout_ms));
    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    return res == CURLE_OK && code == 200;
}

inline std::string agent_post_json(const std::string& path, const std::string& body,
                                   long timeout_s = 30) {
    CURL* curl = curl_easy_init();
    if (!curl) return {};
    std::string url = agent_base_url() + path;
    struct curl_slist* headers = agent_headers();
    std::string raw;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, agent_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &raw);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_perform(curl);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return raw;
}

// Trigger screen capture; mode = full | region | window. Returns raw JSON response.
inline std::string agent_capture(const std::string& mode = "full") {
    std::string body = "{\"mode\":\"" + json_mini::escape(mode) + "\"}";
    return agent_post_json("/screen/capture", body, 120);
}

inline std::string agent_get_json(const std::string& path, long timeout_s = 10) {
    CURL* curl = curl_easy_init();
    if (!curl) return {};
    std::string url = agent_base_url() + path;
    struct curl_slist* headers = agent_headers();
    std::string raw;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, agent_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &raw);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_perform(curl);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return raw;
}

// Live run status / cancellation / session controls.
inline std::string agent_status() { return agent_get_json("/chat/status", 10); }
inline std::string agent_cancel() { return agent_post_json("/chat/cancel", "{}", 10); }
inline std::string agent_reset_session(const std::string& session_id = "default") {
    std::string body = "{\"session_id\":\"" + json_mini::escape(session_id) + "\"}";
    return agent_post_json("/chat/session/reset", body, 15);
}

// Explain the screen via the vision model. Returns raw JSON response.
inline std::string agent_explain(const std::string& question) {
    std::string body = "{\"prompt\":\"" + json_mini::escape(question) + "\"}";
    return agent_post_json("/vision/explain", body, 180);
}

// Approve or deny a pending mutating action.
inline std::string agent_resolve(const std::string& action_id, bool approve) {
    std::string path = std::string(approve ? "/tools/approve/" : "/tools/deny/") + action_id;
    return agent_post_json(path, "{}", 60);
}

// Stream a chat through the agent. on_event is called for each SSE event.
// cancel_flag: optional atomic flag; when set, the active libcurl stream aborts.
inline void agent_chat_stream(const std::string& prompt,
                              const std::function<void(const AgentEvent&)>& on_event,
                              long timeout_s = 180,
                              const std::string& session_id = "default",
                              std::atomic<bool>* cancel_flag = nullptr) {
    CURL* curl = curl_easy_init();
    if (!curl) return;

    std::string body = "{\"prompt\":\"" + json_mini::escape(prompt) +
                       "\",\"session_id\":\"" + json_mini::escape(session_id) + "\"}";
    struct curl_slist* headers = agent_headers();

    struct Ctx {
        std::string line_buf;
        std::function<void(const AgentEvent&)>* cb;
    } ctx;
    ctx.cb = const_cast<std::function<void(const AgentEvent&)>*>(&on_event);

    auto write_cb = +[](void* contents, size_t size, size_t nmemb, void* userp) -> size_t {
        size_t total = size * nmemb;
        auto* c = static_cast<Ctx*>(userp);
        c->line_buf.append(static_cast<char*>(contents), total);
        size_t nl;
        while ((nl = c->line_buf.find('\n')) != std::string::npos) {
            std::string line = c->line_buf.substr(0, nl);
            c->line_buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("data:", 0) != 0) continue;
            std::string payload = line.substr(5);
            while (!payload.empty() && payload.front() == ' ') payload.erase(payload.begin());
            if (payload == "[DONE]" || payload.empty()) continue;
            AgentEvent ev;
            ev.type = json_mini::extract_string_field(payload, "event");
            ev.text = json_mini::extract_string_field(payload, "text");
            ev.tool = json_mini::extract_string_field(payload, "tool");
            ev.action_id = json_mini::extract_string_field(payload, "action_id");
            ev.phase = json_mini::extract_string_field(payload, "phase");
            ev.busy = agent_json_bool(payload, "busy");
            if (ev.text.empty()) ev.text = json_mini::extract_string_field(payload, "error");
            if (c->cb && *c->cb) (*c->cb)(ev);
        }
        return total;
    };

    struct CancelCtx { std::atomic<bool>* flag; } cancel_ctx{cancel_flag};
    auto xfer_cb = +[](void* userp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
        auto* cc = static_cast<CancelCtx*>(userp);
        if (cc->flag && cc->flag->load()) return 1;
        return 0;
    };

    curl_easy_setopt(curl, CURLOPT_URL, (agent_base_url() + "/chat/stream").c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xfer_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancel_ctx);
    curl_easy_perform(curl);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
}
