#include "signaling.h"

#include <curl/curl.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#endif

namespace {

constexpr size_t WS_READ_CHUNK = 16 * 1024;
constexpr auto SOCKET_POLL_INTERVAL = std::chrono::milliseconds(200);
constexpr size_t MAX_SIGNAL_MESSAGE = 64 * 1024;

// ---------- minimal JSON field extraction (flat objects only) ----------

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
        if (c != '\\') {
            value += c;
            continue;
        }
        if (i >= json.size()) return false;
        switch (json[i++]) {
            case '"': value += '"'; break;
            case '\\': value += '\\'; break;
            case '/': value += '/'; break;
            case 'b': value += '\b'; break;
            case 'f': value += '\f'; break;
            case 'n': value += '\n'; break;
            case 'r': value += '\r'; break;
            case 't': value += '\t'; break;
            case 'u': {
                // Skip \uXXXX; substitute '?' for non-ASCII.
                if (i + 4 > json.size()) return false;
                i += 4;
                value += '?';
                break;
            }
            default: return false;
        }
    }
    return false;
}

bool jsonIntField(const std::string& json, const std::string& key, long long& value) {
    const size_t pos = findField(json, key);
    if (pos == std::string::npos) return false;
    size_t end = pos;
    if (end < json.size() && json[end] == '-') ++end;
    const size_t digitsStart = end;
    while (end < json.size() && json[end] >= '0' && json[end] <= '9') ++end;
    if (end == digitsStart) return false;
    try {
        value = std::stoll(json.substr(pos, end - pos));
        return true;
    } catch (...) {
        return false;
    }
}

std::string jsonType(const std::string& json) {
    std::string type;
    jsonStringField(json, "type", type);
    return type;
}

std::string jsonErrorCode(const std::string& json) {
    std::string code;
    if (jsonStringField(json, "code", code)) return code;
    return "unknown_error";
}

// ---------- libcurl helpers ----------

size_t appendToString(char* data, size_t size, size_t count, void* userData) {
    static_cast<std::string*>(userData)->append(data, size * count);
    return size * count;
}

bool sendJsonText(CURL* handle, const std::string& text) {
    size_t offset = 0;
    while (offset < text.size()) {
        size_t sent = 0;
        const CURLcode result = curl_ws_send(handle, text.data() + offset,
                                             text.size() - offset, &sent, 0,
                                             CURLWS_TEXT);
        offset += sent;
        if (result == CURLE_OK) continue;
        if (result == CURLE_AGAIN) {
            curl_socket_t sock = CURL_SOCKET_BAD;
            if (curl_easy_getinfo(handle, CURLINFO_ACTIVESOCKET, &sock) != CURLE_OK ||
                sock == CURL_SOCKET_BAD) {
                return false;
            }
            fd_set writable;
            FD_ZERO(&writable);
            FD_SET(sock, &writable);
            timeval timeout{0, 200000};
#ifdef _WIN32
            if (select(0, nullptr, &writable, nullptr, &timeout) < 0) return false;
#else
            if (select(sock + 1, nullptr, &writable, nullptr, &timeout) < 0) return false;
#endif
            continue;
        }
        return false;
    }
    return true;
}

} // namespace

SignalingClient::SignalingClient(std::string baseUrl) : baseUrl_(std::move(baseUrl)) {
    while (!baseUrl_.empty() && baseUrl_.back() == '/') baseUrl_.pop_back();
}

SignalingClient::~SignalingClient() {
    disconnect();
}

bool SignalingClient::connect(std::string& error) {
    if (connected_) return true;
    if (baseUrl_.rfind("https://", 0) == 0) {
        baseUrl_.replace(0, 5, "wss");
    } else if (baseUrl_.rfind("http://", 0) == 0) {
        baseUrl_.replace(0, 4, "ws");
    } else {
        error = "Signaling URL must begin with http:// or https://.";
        return false;
    }
    const std::string url = baseUrl_ + "/signal";

    CURL* handle = curl_easy_init();
    if (!handle) {
        error = "Could not initialize WebSocket client.";
        return false;
    }
    curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(handle, CURLOPT_CONNECT_ONLY, 2L);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(handle, CURLOPT_TIMEOUT, 0L);
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);

    const CURLcode result = curl_easy_perform(handle);
    curl_socket_t sock = CURL_SOCKET_BAD;
    if (result != CURLE_OK ||
        curl_easy_getinfo(handle, CURLINFO_ACTIVESOCKET, &sock) != CURLE_OK ||
        sock == CURL_SOCKET_BAD) {
        error = std::string("Could not connect to signaling server: ") +
                curl_easy_strerror(result);
        curl_easy_cleanup(handle);
        return false;
    }
    handle_ = handle;
    socket_ = static_cast<intptr_t>(sock);
    connected_ = true;
    std::cout << "[INFO] Signaling WebSocket connected." << std::endl;
    return true;
}

void SignalingClient::disconnect() {
    connected_ = false;
    if (handle_) {
        curl_easy_cleanup(static_cast<CURL*>(handle_));
        handle_ = nullptr;
    }
    socket_ = -1;
}

bool SignalingClient::isConnected() const {
    return connected_;
}

bool SignalingClient::sendJson(const std::string& json, std::string& error) {
    if (!connected_) {
        error = "Signaling socket is not connected.";
        return false;
    }
    if (!sendJsonText(static_cast<CURL*>(handle_), json)) {
        error = "Failed to send signaling message.";
        connected_ = false;
        return false;
    }
    return true;
}

bool SignalingClient::receiveJson(std::string& json, std::string& error) {
    json.clear();
    if (!connected_) {
        error = "Signaling socket is not connected.";
        return false;
    }

    CURL* handle = static_cast<CURL*>(handle_);
    const curl_socket_t sock = static_cast<curl_socket_t>(socket_);
    bool frameDone = false;
    bool messageDone = false;
    uint8_t chunk[WS_READ_CHUNK];

    while (connected_ && !messageDone) {
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(sock, &readSet);
        timeval timeout{0, static_cast<long>(SOCKET_POLL_INTERVAL.count() * 1000)};
#ifdef _WIN32
        const int ready = select(0, &readSet, nullptr, nullptr, &timeout);
#else
        const int ready = select(sock + 1, &readSet, nullptr, nullptr, &timeout);
#endif
        if (ready < 0) {
            error = "Signaling socket select failed.";
            connected_ = false;
            return false;
        }
        if (ready == 0) continue;

        size_t received = 0;
        const struct curl_ws_frame* meta = nullptr;
        const CURLcode result = curl_ws_recv(handle, chunk, sizeof(chunk),
                                             &received, &meta);
        if (result == CURLE_AGAIN) continue;
        if (result != CURLE_OK || !meta) {
            if (result != CURLE_GOT_NOTHING) {
                error = std::string("Signaling receive failed: ") +
                        curl_easy_strerror(result);
            } else {
                error = "Signaling connection closed.";
            }
            connected_ = false;
            return false;
        }

        if (meta->flags & CURLWS_PING) {
            size_t sent = 0;
            curl_ws_send(handle, chunk, received, &sent, 0, CURLWS_PONG);
            continue;
        }
        if (meta->flags & (CURLWS_CLOSE | CURLWS_PONG)) continue;

        if (json.size() + received > MAX_SIGNAL_MESSAGE) {
            error = "Signaling message exceeds size limit.";
            connected_ = false;
            return false;
        }
        json.append(reinterpret_cast<const char*>(chunk), received);
        frameDone = meta->bytesleft == 0;
        messageDone = frameDone && !(meta->flags & CURLWS_CONT);
    }
    return messageDone;
}

bool SignalingClient::waitForType(const char* wantedType, std::string& json,
                                  std::string& error) {
    for (;;) {
        if (!receiveJson(json, error)) return false;
        const std::string type = jsonType(json);
        if (type == "error") {
            error = "Signaling server error: " + jsonErrorCode(json);
            return false;
        }
        if (type == wantedType) return true;
        // Ignore session_list, waiting_for_host, client_request_cancelled,
        // client_disconnected, etc. while waiting for a specific message.
    }
}

// ---------- Host flow ----------

bool SignalingClient::registerHost(uint16_t udpPort, const std::string& publicIp,
                                   const std::string& localIp,
                                   std::string& pin, std::string& error) {
    const std::string msg = "{\"type\":\"register_host\",\"udpPort\":" +
                            std::to_string(udpPort) +
                            ",\"publicIp\":\"" + publicIp +
                            "\",\"localIp\":\"" + localIp + "\"}";
    if (!sendJson(msg, error)) return false;

    std::string json;
    if (!waitForType("host_registered", json, error)) return false;
    if (!jsonStringField(json, "pin", pin) || pin.size() != 6) {
        error = "Signaling server returned an invalid PIN.";
        return false;
    }
    return true;
}

bool SignalingClient::waitForClientRequest(ClientRequest& request,
                                           std::string& error) {
    std::string json;
    if (!waitForType("client_request", json, error)) return false;
    if (!jsonStringField(json, "requestId", request.requestId) ||
        request.requestId.empty()) {
        error = "Signaling server sent a client request without an ID.";
        return false;
    }
    long long port = 0;
    if (!jsonStringField(json, "observedSignalAddress", request.peer.address) ||
        !jsonIntField(json, "udpPort", port) || port <= 0 || port > 65535) {
        error = "Signaling server sent invalid peer endpoint data.";
        return false;
    }
    request.peer.udpPort = static_cast<uint16_t>(port);
    jsonStringField(json, "localAddress", request.peer.localAddress);  // optional
    return true;
}

bool SignalingClient::respondToClientRequest(const std::string& requestId,
                                             bool approve,
                                             std::string& error) {
    const std::string msg = std::string("{\"type\":\"") +
                            (approve ? "approve_client" : "reject_client") +
                            "\",\"requestId\":\"" + requestId + "\"}";
    return sendJson(msg, error);
}

bool SignalingClient::waitForClientConnected(PeerEndpoint& peer,
                                             std::string& error) {
    std::string json;
    if (!waitForType("client_connected", json, error)) return false;
    long long port = 0;
    if (!jsonStringField(json, "observedSignalAddress", peer.address) ||
        !jsonIntField(json, "udpPort", port) || port <= 0 || port > 65535) {
        error = "Signaling server sent invalid peer endpoint data.";
        return false;
    }
    peer.udpPort = static_cast<uint16_t>(port);
    jsonStringField(json, "localAddress", peer.localAddress);  // optional
    return true;
}

// ---------- Client flow ----------

bool SignalingClient::connectAsClient(const std::string& pin, uint16_t udpPort,
                                      const std::string& publicIp,
                                      const std::string& localIp,
                                      PeerEndpoint& host, std::string& error) {
    const std::string msg = "{\"type\":\"connect_client\",\"pin\":\"" + pin +
                            "\",\"udpPort\":" + std::to_string(udpPort) +
                            ",\"publicIp\":\"" + publicIp +
                            "\",\"localIp\":\"" + localIp + "\"}";
    if (!sendJson(msg, error)) return false;

    // Wait through waiting_for_host until host_details or a terminal message.
    for (;;) {
        std::string json;
        if (!receiveJson(json, error)) return false;
        const std::string type = jsonType(json);
        if (type == "host_details") {
            long long port = 0;
            if (!jsonStringField(json, "observedSignalAddress", host.address) ||
                !jsonIntField(json, "udpPort", port) || port <= 0 || port > 65535) {
                error = "Signaling server sent invalid host endpoint data.";
                return false;
            }
            host.udpPort = static_cast<uint16_t>(port);
            jsonStringField(json, "localAddress", host.localAddress);  // optional
            return true;
        }
        if (type == "request_rejected") {
            error = "The host rejected the connection request.";
            return false;
        }
        if (type == "session_ended") {
            error = "The host ended the session.";
            return false;
        }
        if (type == "error") {
            error = "Signaling server error: " + jsonErrorCode(json);
            return false;
        }
        // waiting_for_host, session_list: keep waiting.
    }
}

// ---------- NAT / port discovery ----------

bool discoverPublicIp(std::string& ip, std::string& error) {
    const char* overrideIp = std::getenv("REMOTE_DESKTOP_PUBLIC_IP");
    if (overrideIp && *overrideIp) {
        ip = overrideIp;
        return true;
    }

    CURL* handle = curl_easy_init();
    if (!handle) {
        error = "Could not initialize HTTP client for IP discovery.";
        return false;
    }
    ip.clear();
    curl_easy_setopt(handle, CURLOPT_URL, "https://api.ipify.org?format=text");
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, appendToString);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &ip);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(handle, CURLOPT_TIMEOUT, 12L);
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);

    const CURLcode result = curl_easy_perform(handle);
    curl_easy_cleanup(handle);
    if (result != CURLE_OK) {
        error = std::string("Public IP lookup failed: ") + curl_easy_strerror(result);
        return false;
    }
    while (!ip.empty() && (ip.back() == '\n' || ip.back() == '\r' || ip.back() == ' ')) {
        ip.pop_back();
    }
    if (ip.empty()) {
        error = "Public IP lookup returned an empty address.";
        return false;
    }
    return true;
}

// Returns the LAN IP of the default outbound interface without sending
// any traffic (UDP connect to a public IP only selects the route).
std::string discoverLocalIp() {
    const int sock = static_cast<int>(socket(AF_INET, SOCK_DGRAM, 0));
    if (sock < 0) return {};
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(80);
    inet_pton(AF_INET, "8.8.8.8", &dst.sin_addr);
    std::string ip;
    if (connect(sock, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) == 0) {
        sockaddr_in local{};
        socklen_t len = sizeof(local);
        if (getsockname(sock, reinterpret_cast<sockaddr*>(&local), &len) == 0) {
            char buf[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &local.sin_addr, buf, sizeof(buf));
            ip = buf;
        }
    }
#ifdef _WIN32
    closesocket(sock);
#else
    ::close(sock);
#endif
    return ip;
}

uint16_t findFreeUdpPort() {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;
#endif
    const int sock = static_cast<int>(socket(AF_INET, SOCK_DGRAM, 0));
    if (sock < 0) {
#ifdef _WIN32
        WSACleanup();
#endif
        return 0;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = 0;
    uint16_t port = 0;
    if (bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
        socklen_t len = sizeof(addr);
        if (getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
            port = ntohs(addr.sin_port);
        }
    }
#ifdef _WIN32
    closesocket(sock);
    WSACleanup();
#else
    ::close(sock);
#endif
    return port;
}
