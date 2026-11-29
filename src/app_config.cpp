#include "app_config.h"

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iostream>

namespace {

// Minimal flat-JSON helpers (config.json only holds scalar fields).

size_t findField(const std::string& json, const std::string& key) {
    const std::string marker = "\"" + key + "\"";
    size_t pos = json.find(marker);
    if (pos == std::string::npos) return std::string::npos;
    pos += marker.size();
    while (pos < json.size() &&
           (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\n' || json[pos] == '\r')) {
        ++pos;
    }
    if (pos >= json.size() || json[pos] != ':') return std::string::npos;
    ++pos;
    while (pos < json.size() &&
           (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\n' || json[pos] == '\r')) {
        ++pos;
    }
    return pos;
}

bool jsonStringField(const std::string& json, const std::string& key,
                     std::string& value) {
    const size_t pos = findField(json, key);
    if (pos == std::string::npos || pos >= json.size() || json[pos] != '"') {
        return false;
    }
    value.clear();
    size_t i = pos + 1;
    while (i < json.size()) {
        const char c = json[i++];
        if (c == '"') return true;
        if (c == '\\' && i < json.size()) {
            value += json[i++];
        } else {
            value += c;
        }
    }
    return false;
}

bool jsonIntField(const std::string& json, const std::string& key, int& value) {
    const size_t pos = findField(json, key);
    if (pos == std::string::npos) return false;
    size_t end = pos;
    if (end < json.size() && json[end] == '-') ++end;
    const size_t digits = end;
    while (end < json.size() && std::isdigit(static_cast<unsigned char>(json[end]))) ++end;
    if (end == digits) return false;
    try {
        value = std::stoi(json.substr(pos, end - pos));
        return true;
    } catch (...) {
        return false;
    }
}

std::string quoteJson(const std::string& value) {
    std::string result = "\"";
    for (unsigned char c : value) {
        switch (c) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            default:
                if (c < 0x20) {
                    const char hex[] = "0123456789abcdef";
                    result += "\\u00";
                    result += hex[c >> 4];
                    result += hex[c & 0x0f];
                } else {
                    result += static_cast<char>(c);
                }
        }
    }
    result += '"';
    return result;
}

} // namespace

bool loadAppConfig(AppConfig& config) {
    std::ifstream file("config.json");
    if (file) {
        std::string json((std::istreambuf_iterator<char>(file)),
                         std::istreambuf_iterator<char>());
        jsonStringField(json, "apiUrl", config.apiUrl);
        jsonIntField(json, "bitrateKbps", config.bitrateKbps);
        jsonIntField(json, "fps", config.fps);
    }

    const char* envUrl = std::getenv("REMOTE_DESKTOP_API_URL");
    if (envUrl && *envUrl) config.apiUrl = envUrl;

    // Built-in default: the deployed Render signaling service. This prevents
    // a missing config file from silently falling back to a local server.
    if (config.apiUrl.empty()) {
        config.apiUrl = "https://remote-desktop-26rn.onrender.com";
    }

    // Sanity clamps.
    if (config.bitrateKbps < 500) config.bitrateKbps = 500;
    if (config.bitrateKbps > 50000) config.bitrateKbps = 50000;
    if (config.fps < 1) config.fps = 1;
    if (config.fps > 120) config.fps = 120;
    return true;
}

bool saveAppConfig(const AppConfig& config) {
    std::ofstream file("config.json", std::ios::trunc);
    if (!file) return false;
    file << "{\n"
         << "  \"apiUrl\": " << quoteJson(config.apiUrl) << ",\n"
         << "  \"bitrateKbps\": " << config.bitrateKbps << ",\n"
         << "  \"fps\": " << config.fps << "\n"
         << "}\n";
    return static_cast<bool>(file);
}
