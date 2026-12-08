#pragma once
#include "json_mini.hpp"
#include <curl/curl.h>
#include <functional>
#include <string>

struct AiConfig {
    std::string provider = "ollama"; // ollama | openrouter | opencode
    std::string model = "llama3.2";
    std::string api_key = "";
    std::string endpoint = "http://localhost:11434/api/chat";
    std::string stt_endpoint = "https://api.openai.com/v1/audio/transcriptions";
};

struct AiResponse {
    bool ok = false;
    std::string text;
};

inline size_t curl_write_cb(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    static_cast<std::string*>(userp)->append(static_cast<char*>(contents), total);
    return total;
}

inline std::string default_endpoint_for(const std::string& provider) {
    if (provider == "openrouter")  return "https://openrouter.ai/api/v1/chat/completions";
    if (provider == "opencode-go") return "https://opencode.ai/zen/go/v1/chat/completions";
    if (provider == "opencode")    return "https://opencode.ai/zen/v1/chat/completions";
    return "http://localhost:11434/api/chat";
}

inline std::string default_model_for(const std::string& provider) {
    if (provider == "openrouter")  return "openai/gpt-4o-mini";
    if (provider == "opencode-go") return "deepseek-v4-pro";
    if (provider == "opencode")    return "deepseek-v4.1-flash-free";
    return "llama3.2";
}

inline AiResponse query_ai(const AiConfig& cfg, const std::string& user_prompt) {
    AiResponse resp;
    CURL* curl = curl_easy_init();
    if (!curl) {
        resp.text = "Failed to initialize libcurl";
        return resp;
    }

    std::string url = cfg.endpoint.empty() ? default_endpoint_for(cfg.provider) : cfg.endpoint;
    std::string model = cfg.model.empty() ? default_model_for(cfg.provider) : cfg.model;

    std::string body;
    if (cfg.provider == "ollama") {
        body = "{\"model\":\"" + json_mini::escape(model) +
               "\",\"stream\":false,\"messages\":[{\"role\":\"user\",\"content\":\"" +
               json_mini::escape(user_prompt) + "\"}]}";
    } else {
        body = "{\"model\":\"" + json_mini::escape(model) +
               "\",\"messages\":[{\"role\":\"user\",\"content\":\"" +
               json_mini::escape(user_prompt) + "\"}]}";
    }

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    if (!cfg.api_key.empty()) {
        std::string auth = "Authorization: Bearer " + cfg.api_key;
        headers = curl_slist_append(headers, auth.c_str());
    }
    if (cfg.provider == "openrouter") {
        headers = curl_slist_append(headers, "HTTP-Referer: https://localhost");
        headers = curl_slist_append(headers, "X-Title: ThemeCompanion");
    }
    if (cfg.provider == "opencode-go" || cfg.provider == "opencode") {
        headers = curl_slist_append(headers, "x-opencode-session: ses_verity_companion");
        headers = curl_slist_append(headers, "x-opencode-client: opencode");
    }

    std::string raw_resp;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &raw_resp);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        resp.text = std::string("Network error: ") + curl_easy_strerror(res);
        return resp;
    }

    if (http_code >= 400) {
        std::string err = json_mini::extract_string_field(raw_resp, "message");
        if (err.empty()) err = json_mini::extract_string_field(raw_resp, "error");
        resp.text = "HTTP " + std::to_string(http_code) + (err.empty() ? (": " + raw_resp.substr(0, 200)) : (": " + err));
        return resp;
    }

    std::string content = json_mini::extract_string_field(raw_resp, "content");
    if (content.empty()) content = json_mini::extract_string_field(raw_resp, "text");
    if (content.empty()) {
        resp.text = "Empty response from provider (" + raw_resp.substr(0, 160) + ")";
        return resp;
    }

    resp.ok = true;
    resp.text = content;
    return resp;
}

struct StreamCtx {
    std::string provider;
    std::string line_buf;
    std::string raw_all;
    std::string full_text;
    std::function<void(const std::string&)> on_token;
};

inline void process_stream_line(StreamCtx* ctx, const std::string& line) {
    if (line.empty()) return;
    std::string payload = line;
    if (payload.rfind("data:", 0) == 0) {
        payload = payload.substr(5);
        while (!payload.empty() && payload.front() == ' ') payload.erase(payload.begin());
        if (payload == "[DONE]") return;
    }
    std::string tok = json_mini::extract_string_field(payload, "content");
    if (tok.empty()) tok = json_mini::extract_string_field(payload, "text");
    if (!tok.empty()) {
        ctx->full_text += tok;
        if (ctx->on_token) ctx->on_token(tok);
    }
}

inline size_t curl_stream_cb(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    auto* ctx = static_cast<StreamCtx*>(userp);
    std::string chunk(static_cast<char*>(contents), total);
    ctx->raw_all += chunk;
    ctx->line_buf += chunk;

    size_t nl;
    while ((nl = ctx->line_buf.find('\n')) != std::string::npos) {
        std::string line = ctx->line_buf.substr(0, nl);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        ctx->line_buf.erase(0, nl + 1);
        process_stream_line(ctx, line);
    }
    return total;
}

inline AiResponse query_ai_stream(const AiConfig& cfg,
                                  const std::string& user_prompt,
                                  const std::function<void(const std::string&)>& on_token) {
    AiResponse resp;
    CURL* curl = curl_easy_init();
    if (!curl) {
        resp.text = "Failed to initialize libcurl";
        return resp;
    }

    std::string url = cfg.endpoint.empty() ? default_endpoint_for(cfg.provider) : cfg.endpoint;
    std::string model = cfg.model.empty() ? default_model_for(cfg.provider) : cfg.model;

    std::string body = "{\"model\":\"" + json_mini::escape(model) +
                       "\",\"stream\":true,\"messages\":[{\"role\":\"user\",\"content\":\"" +
                       json_mini::escape(user_prompt) + "\"}]}";

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    if (!cfg.api_key.empty()) {
        std::string auth = "Authorization: Bearer " + cfg.api_key;
        headers = curl_slist_append(headers, auth.c_str());
    }
    if (cfg.provider == "openrouter") {
        headers = curl_slist_append(headers, "HTTP-Referer: https://localhost");
        headers = curl_slist_append(headers, "X-Title: ThemeCompanion");
    }
    if (cfg.provider == "opencode-go" || cfg.provider == "opencode") {
        headers = curl_slist_append(headers, "x-opencode-session: ses_verity_companion");
        headers = curl_slist_append(headers, "x-opencode-client: opencode");
    }

    StreamCtx ctx;
    ctx.provider = cfg.provider;
    ctx.on_token = on_token;

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_stream_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 90L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (!ctx.line_buf.empty()) {
        process_stream_line(&ctx, ctx.line_buf);
    }

    if (res != CURLE_OK) {
        resp.text = std::string("Network error: ") + curl_easy_strerror(res);
        return resp;
    }

    if (http_code >= 400) {
        std::string err = json_mini::extract_string_field(ctx.raw_all, "message");
        if (err.empty()) err = json_mini::extract_string_field(ctx.raw_all, "error");
        resp.text = "HTTP " + std::to_string(http_code) + (err.empty() ? (": " + ctx.raw_all.substr(0, 200)) : (": " + err));
        return resp;
    }

    if (ctx.full_text.empty()) {
        // Fallback in case provider returned non-streaming JSON
        std::string fallback = json_mini::extract_string_field(ctx.raw_all, "content");
        if (fallback.empty()) fallback = json_mini::extract_string_field(ctx.raw_all, "text");
        if (!fallback.empty()) {
            ctx.full_text = fallback;
            if (on_token) on_token(fallback);
        }
    }

    if (ctx.full_text.empty()) {
        resp.text = "Empty response from provider (" + ctx.raw_all.substr(0, 160) + ")";
        return resp;
    }

    resp.ok = true;
    resp.text = ctx.full_text;
    return resp;
}

// Transcribe WAV file via local whisper-cli/whisper or OpenAI-compatible /v1/audio/transcriptions
inline AiResponse transcribe_audio_wav(const AiConfig& cfg, const std::string& wav_path) {
    AiResponse resp;

    // 1. Try local whisper-cli or whisper if installed
    if (system("command -v whisper-cli >/dev/null 2>&1") == 0) {
        std::string cmd = "whisper-cli -f \"" + wav_path + "\" --no-timestamps 2>/dev/null";
        FILE* p = popen(cmd.c_str(), "r");
        if (p) {
            char buf[512];
            std::string out;
            while (fgets(buf, sizeof(buf), p)) out += buf;
            pclose(p);
            if (!out.empty()) {
                resp.ok = true;
                resp.text = out;
                return resp;
            }
        }
    }

    // 2. Try cloud Whisper-compatible endpoint with BYOK key
    if (cfg.api_key.empty()) {
        resp.text = "No local whisper-cli found and no API key set in Keys for cloud STT.";
        return resp;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        resp.text = "Failed to initialize libcurl for STT";
        return resp;
    }

    std::string url = cfg.stt_endpoint.empty() ? "https://api.openai.com/v1/audio/transcriptions" : cfg.stt_endpoint;
    if (cfg.api_key.rfind("oc_sk_", 0) == 0 && url.find("api.openai.com") != std::string::npos) {
        curl_easy_cleanup(curl);
        resp.text = "OpenCode keys (oc_sk_...) work for chat only, not OpenAI Whisper STT. Install 'whisper-cli' locally or set an OpenAI/Groq Whisper key.";
        return resp;
    }
    curl_mime* mime = curl_mime_init(curl);
    curl_mimepart* part = curl_mime_addpart(mime);
    curl_mime_name(part, "file");
    curl_mime_filedata(part, wav_path.c_str());

    part = curl_mime_addpart(mime);
    curl_mime_name(part, "model");
    curl_mime_data(part, "whisper-1", CURL_ZERO_TERMINATED);

    struct curl_slist* headers = nullptr;
    std::string auth = "Authorization: Bearer " + cfg.api_key;
    headers = curl_slist_append(headers, auth.c_str());

    std::string raw_resp;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_MIMEPOST, mime);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &raw_resp);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    curl_mime_free(mime);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        resp.text = std::string("STT network error: ") + curl_easy_strerror(res);
        return resp;
    }
    if (http_code >= 400) {
        resp.text = "STT HTTP " + std::to_string(http_code) + ": " + raw_resp.substr(0, 160);
        return resp;
    }

    std::string txt = json_mini::extract_string_field(raw_resp, "text");
    if (txt.empty()) {
        resp.text = "STT returned empty text";
        return resp;
    }
    resp.ok = true;
    resp.text = txt;
    return resp;
}
