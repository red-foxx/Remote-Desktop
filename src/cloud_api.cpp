// DEPRECATED: Express/MongoDB relay API client kept for reference only.
// The active signaling path is src/signaling.cpp (/signal WebSocket).
#include "cloud_api.h"

#include <curl/curl.h>
#include <algorithm>
#include <cctype>
#include <sstream>
#include <utility>

namespace {
size_t appendResponse(char* data, size_t size, size_t count, void* userData) {
    const size_t bytes = size * count;
    static_cast<std::string*>(userData)->append(data, bytes);
    return bytes;
}

std::string quoteJson(const std::string& value) {
    std::string result = "\"";
    for (unsigned char character : value) {
        switch (character) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\b': result += "\\b"; break;
            case '\f': result += "\\f"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                if (character < 0x20) {
                    const char hex[] = "0123456789abcdef";
                    result += "\\u00";
                    result += hex[character >> 4];
                    result += hex[character & 0x0f];
                } else {
                    result += static_cast<char>(character);
                }
        }
    }
    result += '"';
    return result;
}

bool jsonString(const std::string& json, const std::string& key, std::string& value) {
    const std::string marker = quoteJson(key) + ":";
    size_t position = json.find(marker);
    if (position == std::string::npos) return false;
    position += marker.size();
    while (position < json.size() && std::isspace(static_cast<unsigned char>(json[position]))) ++position;
    if (position >= json.size() || json[position++] != '"') return false;

    value.clear();
    while (position < json.size()) {
        const char character = json[position++];
        if (character == '"') return true;
        if (character != '\\') {
            value += character;
            continue;
        }
        if (position >= json.size()) return false;
        switch (json[position++]) {
            case '"': value += '"'; break;
            case '\\': value += '\\'; break;
            case '/': value += '/'; break;
            case 'b': value += '\b'; break;
            case 'f': value += '\f'; break;
            case 'n': value += '\n'; break;
            case 'r': value += '\r'; break;
            case 't': value += '\t'; break;
            default: return false;
        }
    }
    return false;
}

bool jsonInteger(const std::string& json, const std::string& key, int& value) {
    const std::string marker = quoteJson(key) + ":";
    size_t position = json.find(marker);
    if (position == std::string::npos) return false;
    position += marker.size();
    while (position < json.size() && std::isspace(static_cast<unsigned char>(json[position]))) ++position;
    size_t end = position;
    if (end < json.size() && json[end] == '-') ++end;
    while (end < json.size() && std::isdigit(static_cast<unsigned char>(json[end]))) ++end;
    if (end == position || end - position > 11) return false;
    try {
        value = std::stoi(json.substr(position, end - position));
        return true;
    } catch (...) {
        return false;
    }
}
}

CloudApiClient::CloudApiClient(std::string baseUrl)
    : ready_(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK),
      baseUrl_(std::move(baseUrl)) {
    while (!baseUrl_.empty() && baseUrl_.back() == '/') baseUrl_.pop_back();
}

CloudApiClient::~CloudApiClient() {
    if (ready_) curl_global_cleanup();
}

bool CloudApiClient::isReady() const {
    return ready_ && !baseUrl_.empty();
}

bool CloudApiClient::request(const std::string& method, const std::string& path,
                             const std::string& body, std::string& response,
                             std::string& error) const {
    if (!isReady()) {
        error = "HTTP client or signaling server URL is not configured.";
        return false;
    }

    CURL* handle = curl_easy_init();
    if (!handle) {
        error = "Could not create an HTTP request.";
        return false;
    }

    curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Accept: application/json");
    headers = curl_slist_append(headers, "Content-Type: application/json");
    response.clear();
    const std::string url = baseUrl_ + path;
    curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(handle, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, appendResponse);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(handle, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 0L);

    if (method == "POST") {
        curl_easy_setopt(handle, CURLOPT_POST, 1L);
        curl_easy_setopt(handle, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(handle, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    } else if (method != "GET") {
        curl_slist_free_all(headers);
        curl_easy_cleanup(handle);
        error = "Unsupported HTTP method.";
        return false;
    }

    const CURLcode result = curl_easy_perform(handle);
    long statusCode = 0;
    curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &statusCode);
    curl_slist_free_all(headers);
    curl_easy_cleanup(handle);

    if (result != CURLE_OK) {
        error = std::string("Signaling request failed: ") + curl_easy_strerror(result);
        return false;
    }
    if (statusCode < 200 || statusCode >= 300) {
        jsonString(response, "error", error);
        if (error.empty()) error = "Signaling server returned HTTP " + std::to_string(statusCode) + ".";
        return false;
    }
    return true;
}

bool CloudApiClient::registerUser(const std::string& name, const std::string& email,
                                  std::string& uniqueId, std::string& error) {
    std::string response;
    const auto body = "{\"name\":" + quoteJson(name) + ",\"email\":" + quoteJson(email) + "}";
    if (!request("POST", "/api/register", body, response, error)) return false;
    if (!jsonString(response, "uniqueId", uniqueId)) {
        error = "Signaling server returned invalid registration data.";
        return false;
    }
    if (uniqueId.empty()) {
        error = "Signaling server did not return a user ID.";
        return false;
    }
    return true;
}

bool CloudApiClient::startHost(const std::string& uniqueId,
                               std::string& sessionCode, std::string& error) {
    std::string response;
    const auto body = "{\"uniqueId\":" + quoteJson(uniqueId) + "}";
    if (!request("POST", "/api/host/start", body, response, error)) return false;
    if (!jsonString(response, "sessionCode", sessionCode)) {
        error = "Signaling server returned invalid host-session data.";
        return false;
    }
    if (sessionCode.size() != 6) {
        error = "Signaling server returned an invalid session code.";
        return false;
    }
    return true;
}

bool CloudApiClient::getStats(int& totalSessions, int& averageDurationSeconds,
                              std::string& error) {
    std::string response;
    if (!request("GET", "/api/stats", {}, response, error)) return false;
    if (!jsonInteger(response, "totalSessions", totalSessions) ||
        !jsonInteger(response, "averageDurationSeconds", averageDurationSeconds)) {
        error = "Signaling server returned invalid statistics.";
        return false;
    }
    return true;
}