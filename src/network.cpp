// DEPRECATED: relay-based prototype kept for reference only.
// The active transport is src/kcp_channel.cpp (UDP + KCP) with
// src/signaling.cpp (/signal WebSocket) for peer discovery.
#include "network.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/select.h>
#endif

namespace {
constexpr size_t WEBSOCKET_READ_CHUNK = 16 * 1024;
constexpr auto SOCKET_POLL_INTERVAL = std::chrono::milliseconds(200);

bool sendJsonText(CURL* handle, const std::string& text) {
    size_t offset = 0;
    while (offset < text.size()) {
        size_t sent = 0;
        const CURLcode result = curl_ws_send(handle, text.data() + offset,
                                             text.size() - offset, &sent, 0, CURLWS_TEXT);
        offset += sent;
        if (result == CURLE_OK) continue;
        if (result == CURLE_AGAIN) {
            curl_socket_t socket = CURL_SOCKET_BAD;
            if (curl_easy_getinfo(handle, CURLINFO_ACTIVESOCKET, &socket) != CURLE_OK ||
                socket == CURL_SOCKET_BAD) return false;
            fd_set writable;
            FD_ZERO(&writable);
            FD_SET(socket, &writable);
            timeval timeout{0, 200000};
#ifdef _WIN32
            const int ready = select(0, nullptr, &writable, nullptr, &timeout);
#else
            const int ready = select(socket + 1, nullptr, &writable, nullptr, &timeout);
#endif
            if (ready < 0) return false;
            continue;
        }
        std::cerr << "[ERROR] WebSocket handshake send failed: "
                  << curl_easy_strerror(result) << std::endl;
        return false;
    }
    return true;
}
}

NetworkManager::NetworkManager()
    : relayHandle_(nullptr), relaySocket_(CURL_SOCKET_BAD), connected_(false) {}

NetworkManager::~NetworkManager() {
    cleanup();
}

bool NetworkManager::init() {
    if (curl_version_info(CURLVERSION_NOW)->version_num < 0x075600) {
        std::cerr << "[ERROR] libcurl 7.86.0 or newer is required for WebSocket relay support." << std::endl;
        return false;
    }
    return true;
}

bool NetworkManager::connectRelay(const std::string& apiBaseUrl, const std::string& role,
                                  const std::string& sessionCode, const std::string& uniqueId) {
    if (role != "HOST" && role != "CLIENT") {
        std::cerr << "[ERROR] Relay role must be HOST or CLIENT." << std::endl;
        return false;
    }
    if (sessionCode.size() != PIN_LENGTH || uniqueId.empty()) {
        std::cerr << "[ERROR] Relay session code or registered user ID is invalid." << std::endl;
        return false;
    }
    if (relayHandle_) disconnect();

    std::string relayUrl = apiBaseUrl;
    while (!relayUrl.empty() && relayUrl.back() == '/') relayUrl.pop_back();
    if (relayUrl.rfind("https://", 0) == 0) relayUrl.replace(0, 5, "wss");
    else if (relayUrl.rfind("http://", 0) == 0) relayUrl.replace(0, 4, "ws");
    else {
        std::cerr << "[ERROR] Relay URL must begin with http:// or https://." << std::endl;
        return false;
    }
    relayUrl += "/relay";

    relayHandle_ = curl_easy_init();
    if (!relayHandle_) {
        std::cerr << "[ERROR] Could not initialize relay WebSocket." << std::endl;
        return false;
    }
    curl_easy_setopt(relayHandle_, CURLOPT_URL, relayUrl.c_str());
    curl_easy_setopt(relayHandle_, CURLOPT_CONNECT_ONLY, 2L);
    curl_easy_setopt(relayHandle_, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(relayHandle_, CURLOPT_TIMEOUT, 0L);
    curl_easy_setopt(relayHandle_, CURLOPT_NOSIGNAL, 1L);

    const CURLcode result = curl_easy_perform(relayHandle_);
    if (result != CURLE_OK ||
        curl_easy_getinfo(relayHandle_, CURLINFO_ACTIVESOCKET, &relaySocket_) != CURLE_OK ||
        relaySocket_ == CURL_SOCKET_BAD) {
        std::cerr << "[ERROR] Could not connect to relay " << relayUrl << ": "
                  << curl_easy_strerror(result) << std::endl;
        disconnect();
        return false;
    }

    const std::string handshake = "{\"role\":\"" + role + "\",\"sessionCode\":\"" +
                                  sessionCode + "\",\"uniqueId\":\"" + uniqueId + "\"}";
    if (!sendJsonText(relayHandle_, handshake)) {
        std::cerr << "[ERROR] Could not send relay handshake." << std::endl;
        disconnect();
        return false;
    }

    connected_ = true;
    while (connected_) {
        std::vector<uint8_t> response;
        unsigned int flags = 0;
        if (!receiveWebSocketMessage(response, flags, 4096) || !(flags & CURLWS_TEXT)) {
            std::cerr << "[ERROR] Relay did not return a pairing response." << std::endl;
            disconnect();
            return false;
        }
        const std::string responseText(response.begin(), response.end());
        if (responseText == "WAITING") {
            std::cout << "[INFO] Relay connected; waiting for the other participant." << std::endl;
            continue;
        }
        if (responseText != "PAIRED") {
            std::cerr << "[ERROR] Relay rejected connection: " << responseText << std::endl;
            disconnect();
            return false;
        }
        break;
    }
    if (!connected_) return false;
    std::cout << "[INFO] Paired through the cloud relay." << std::endl;
    return true;
}

bool NetworkManager::waitForSocket(bool readable) const {
    if (relaySocket_ == CURL_SOCKET_BAD) return false;
    fd_set readSet;
    fd_set writeSet;
    FD_ZERO(&readSet);
    FD_ZERO(&writeSet);
    if (readable) FD_SET(relaySocket_, &readSet);
    else FD_SET(relaySocket_, &writeSet);
    timeval timeout{0, static_cast<long>(SOCKET_POLL_INTERVAL.count() * 1000)};
#ifdef _WIN32
    return select(0, readable ? &readSet : nullptr, readable ? nullptr : &writeSet,
                  nullptr, &timeout) > 0;
#else
    return select(relaySocket_ + 1, readable ? &readSet : nullptr,
                  readable ? nullptr : &writeSet, nullptr, &timeout) > 0;
#endif
}

bool NetworkManager::sendWebSocketMessage(const void* data, size_t size, unsigned int flags) {
    const char* bytes = static_cast<const char*>(data);
    size_t offset = 0;
    while (offset < size && connected_) {
        size_t sent = 0;
        CURLcode result;
        {
            std::lock_guard<std::mutex> lock(websocketMutex_);
            result = curl_ws_send(relayHandle_, bytes + offset, size - offset,
                                  &sent, 0, flags);
        }
        offset += sent;
        if (result == CURLE_OK) continue;
        if (result == CURLE_AGAIN) {
            waitForSocket(false);
            continue;
        }
        std::cerr << "[ERROR] Relay send failed: " << curl_easy_strerror(result) << std::endl;
        return false;
    }
    return offset == size;
}

bool NetworkManager::receiveWebSocketMessage(std::vector<uint8_t>& message,
                                             unsigned int& messageFlags, size_t maxSize) {
    message.clear();
    messageFlags = 0;
    bool frameComplete = false;
    bool messageComplete = false;
    uint8_t chunk[WEBSOCKET_READ_CHUNK];

    while (connected_ && !messageComplete) {
        if (!waitForSocket(true)) continue;
        size_t received = 0;
        const struct curl_ws_frame* metadata = nullptr;
        CURLcode result;
        {
            std::lock_guard<std::mutex> lock(websocketMutex_);
            result = curl_ws_recv(relayHandle_, chunk, sizeof(chunk), &received, &metadata);
        }
        if (result == CURLE_AGAIN) continue;
        if (result != CURLE_OK || !metadata) {
            if (result != CURLE_GOT_NOTHING && connected_) {
                std::cerr << "[ERROR] Relay receive failed: " << curl_easy_strerror(result) << std::endl;
            }
            return false;
        }

        if (metadata->flags & CURLWS_PING) {
            size_t sent = 0;
            std::lock_guard<std::mutex> lock(websocketMutex_);
            curl_ws_send(relayHandle_, chunk, received, &sent, 0, CURLWS_PONG);
            continue;
        }
        if (metadata->flags & (CURLWS_CLOSE | CURLWS_PONG)) continue;
        if (message.empty()) messageFlags = static_cast<unsigned int>(metadata->flags);
        if (message.size() + received > maxSize) {
            std::cerr << "[ERROR] Relay WebSocket message exceeds allowed size." << std::endl;
            return false;
        }
        message.insert(message.end(), chunk, chunk + received);
        frameComplete = metadata->bytesleft == 0;
        messageComplete = frameComplete && !(metadata->flags & CURLWS_CONT);
    }
    return messageComplete;
}

bool NetworkManager::sendPacket(const PacketHeader& header, const void* payload, size_t payloadSize) {
    if (!connected_) return false;
    if (payloadSize != header.payload_size || payloadSize > MAX_PAYLOAD_SIZE ||
        (payloadSize > 0 && payload == nullptr)) {
        std::cerr << "[ERROR] Invalid packet payload size or pointer." << std::endl;
        return false;
    }
    std::vector<uint8_t> message(sizeof(PacketHeader) + payloadSize);
    std::memcpy(message.data(), &header, sizeof(PacketHeader));
    if (payloadSize > 0) {
        std::memcpy(message.data() + sizeof(PacketHeader), payload, payloadSize);
    }
    if (!sendWebSocketMessage(message.data(), message.size(), CURLWS_BINARY)) {
        connected_ = false;
        return false;
    }
    return true;
}

bool NetworkManager::receivePacket(PacketHeader& header, void* payload,
                                   size_t maxPayloadSize, size_t& actualSize) {
    actualSize = 0;
    if (!connected_) return false;

    std::vector<uint8_t> message;
    unsigned int flags = 0;
    if (!receiveWebSocketMessage(message, flags, MAX_PAYLOAD_SIZE + sizeof(PacketHeader))) {
        connected_ = false;
        return false;
    }
    if (!(flags & CURLWS_BINARY) || message.size() < sizeof(PacketHeader)) {
        std::cerr << "[ERROR] Relay sent a non-binary or incomplete application packet." << std::endl;
        connected_ = false;
        return false;
    }
    std::memcpy(&header, message.data(), sizeof(PacketHeader));
    actualSize = header.payload_size;
    if (actualSize > maxPayloadSize || actualSize > MAX_PAYLOAD_SIZE ||
        message.size() != sizeof(PacketHeader) + actualSize ||
        (actualSize > 0 && payload == nullptr)) {
        std::cerr << "[ERROR] Relay packet length does not match its header." << std::endl;
        connected_ = false;
        return false;
    }
    if (actualSize > 0) std::memcpy(payload, message.data() + sizeof(PacketHeader), actualSize);
    return true;
}

bool NetworkManager::isConnected() const {
    return connected_;
}

void NetworkManager::shutdownConnection() {
    connected_ = false;
}

void NetworkManager::disconnect() {
    connected_ = false;
    if (relayHandle_) {
        curl_easy_cleanup(relayHandle_);
        relayHandle_ = nullptr;
    }
    relaySocket_ = CURL_SOCKET_BAD;
}

void NetworkManager::cleanup() {
    disconnect();
}
