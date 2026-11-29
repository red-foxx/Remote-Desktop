#pragma once

#include <curl/curl.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "common.h"

class NetworkManager {
public:
    NetworkManager();
    ~NetworkManager();

    NetworkManager(const NetworkManager&) = delete;
    NetworkManager& operator=(const NetworkManager&) = delete;

    bool init();
    bool connectRelay(const std::string& apiBaseUrl, const std::string& role,
                      const std::string& sessionCode, const std::string& uniqueId);
    bool sendPacket(const PacketHeader& header, const void* payload, size_t payloadSize);
    bool receivePacket(PacketHeader& header, void* payload, size_t maxPayloadSize,
                       size_t& actualSize);

    bool isConnected() const;
    void shutdownConnection();
    void disconnect();
    void cleanup();

private:
    CURL* relayHandle_;
    curl_socket_t relaySocket_;
    std::atomic<bool> connected_;
    std::mutex websocketMutex_;

    bool waitForSocket(bool readable) const;
    bool sendWebSocketMessage(const void* data, size_t size, unsigned int flags);
    bool receiveWebSocketMessage(std::vector<uint8_t>& message,
                                 unsigned int& messageFlags, size_t maxSize);
};
