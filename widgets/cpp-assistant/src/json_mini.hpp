#pragma once
#include <cctype>
#include <map>
#include <string>

namespace json_mini {

inline std::string escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

inline std::string unescape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char n = s[++i];
            switch (n) {
                case '"':  out += '"';  break;
                case '\\': out += '\\'; break;
                case '/':  out += '/';  break;
                case 'b':  out += '\b'; break;
                case 'f':  out += '\f'; break;
                case 'n':  out += '\n'; break;
                case 'r':  out += '\r'; break;
                case 't':  out += '\t'; break;
                default:   out += n;    break;
            }
        } else {
            out += s[i];
        }
    }
    return out;
}

// Parse flat JSON object {"key": "value", ...}
inline std::map<std::string, std::string> parse_flat_object(const std::string& raw) {
    std::map<std::string, std::string> res;
    size_t i = 0, n = raw.size();
    auto skip_ws = [&]() {
        while (i < n && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
    };
    auto read_str = [&]() -> std::string {
        if (i >= n || raw[i] != '"') return {};
        ++i;
        std::string s;
        while (i < n) {
            if (raw[i] == '\\' && i + 1 < n) {
                s += raw[i++];
                s += raw[i++];
            } else if (raw[i] == '"') {
                ++i;
                break;
            } else {
                s += raw[i++];
            }
        }
        return unescape(s);
    };

    while (i < n && raw[i] != '{') ++i;
    if (i < n) ++i;
    while (i < n) {
        skip_ws();
        if (i >= n || raw[i] == '}') break;
        if (raw[i] == ',') { ++i; continue; }
        std::string k = read_str();
        skip_ws();
        if (i < n && raw[i] == ':') ++i;
        skip_ws();
        std::string v = read_str();
        if (!k.empty()) res[k] = v;
    }
    return res;
}

// Extract the last JSON string value for a given key (e.g. "content" or "message")
inline std::string extract_string_field(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    while (pos != std::string::npos) {
        size_t p = pos + needle.size();
        while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
        if (p < json.size() && json[p] == ':') {
            ++p;
            while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
            if (p < json.size() && json[p] == '"') {
                ++p;
                std::string raw;
                while (p < json.size()) {
                    if (json[p] == '\\' && p + 1 < json.size()) {
                        raw += json[p++];
                        raw += json[p++];
                    } else if (json[p] == '"') {
                        return unescape(raw);
                    } else {
                        raw += json[p++];
                    }
                }
            }
        }
        pos = json.find(needle, pos + needle.size());
    }
    return {};
}

} // namespace json_mini
