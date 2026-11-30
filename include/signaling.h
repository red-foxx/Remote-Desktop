#pragma once

// signaling.h - WebSocket client for the /signal JSON protocol
// implemented by server/index.js. Used for session-code exchange and
// peer endpoint discovery prior to UDP hole punching.

#include <cstdint>
#include <string>

struct PeerEndpoint {
    std::string address;       // public IP observed/reported via signaling
    std::string localAddress;  // peer's LAN IP (same-NAT direct connect)
    uint16_t udpPort = 0;      // UDP port the peer asked us to punch toward

    bool valid() const { return !address.empty() && udpPort != 0; }
};

struct ClientRequest {
    std::string requestId;
    PeerEndpoint peer;
};

class SignalingClient {
public:
    explicit SignalingClient(std::string baseUrl);
    ~SignalingClient();

    SignalingClient(const SignalingClient&) = delete;
    SignalingClient& operator=(const SignalingClient&) = delete;

    // Connect the WebSocket to <baseUrl>/signal (http->ws, https->wss).
    bool connect(std::string& error);
    void disconnect();
    bool isConnected() const;

    // ---- Host flow ----
    // Sends {"type":"register_host","udpPort":...,"publicIp":...}; the
    // server generates the PIN. publicIp is this machine's public IP used
    // for UDP hole punching (may be empty if undiscoverable).
    bool registerHost(uint16_t udpPort, const std::string& publicIp,
                      const std::string& localIp,
                      std::string& pin, std::string& error);
    // Blocks until a client_request arrives (or the socket closes).
    bool waitForClientRequest(ClientRequest& request, std::string& error);
    bool respondToClientRequest(const std::string& requestId, bool approve,
                                std::string& error);
    // Blocks until client_connected arrives after approval.
    bool waitForClientConnected(PeerEndpoint& peer, std::string& error);

    // ---- Client flow ----
    // Sends connect_client, then waits through waiting_for_host until
    // host_details (approved) or an error/rejection arrives.
    bool connectAsClient(const std::string& pin, uint16_t udpPort,
                         const std::string& publicIp,
                         const std::string& localIp,
                         PeerEndpoint& host, std::string& error);

private:
    bool sendJson(const std::string& json, std::string& error);
    // Returns false on socket close/failure. Fills json with one complete
    // text message.
    bool receiveJson(std::string& json, std::string& error);
    // Receive messages until one has the given "type"; returns its JSON.
    // Returns false on close, error-type messages (error filled), or
    // messages in ignoreTypes are skipped.
    bool waitForType(const char* wantedType, std::string& json,
                     std::string& error);

    std::string baseUrl_;
    void* handle_ = nullptr;   // CURL*
    intptr_t socket_ = -1;     // curl_socket_t
    bool connected_ = false;
};

// Returns this machine's public IP via https://api.ipify.org.
// Override with the REMOTE_DESKTOP_PUBLIC_IP environment variable.
bool discoverPublicIp(std::string& ip, std::string& error);

// Returns this machine's LAN IP (e.g. 192.168.x.x) via a UDP connect trick.
// Empty string if undetectable.
std::string discoverLocalIp();

// Binds a temporary UDP socket to obtain a free local port for hole punching.
uint16_t findFreeUdpPort();
