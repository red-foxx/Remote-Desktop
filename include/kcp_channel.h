#pragma once

// kcp_channel.h - P2P UDP transport with KCP reliability and hole punching.
//
// Wire format (first byte tags every datagram):
//   'H' - hole-punch heartbeat (no payload)
//   'K' - KCP reliable-channel payload
//   'V' - unreliable-channel payload (raw UDP, no KCP)
//
// The reliable channel uses a single ikcp instance in "fast mode"
// (nodelay=1, interval=10ms, resend=2, nc=1). The unreliable channel
// bypasses KCP entirely for minimal latency video packets.

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

typedef struct IKCPCB ikcpcb;

class KcpChannel {
public:
    KcpChannel();
    ~KcpChannel();

    KcpChannel(const KcpChannel&) = delete;
    KcpChannel& operator=(const KcpChannel&) = delete;

    // Bind the local UDP socket to localPort (the port advertised via
    // signaling). Must be called before setPeer/start.
    bool init(uint16_t localPort, std::string& error);
    uint16_t localPort() const { return localPort_; }

    // Set the peer's public IP/port learned from the signaling server.
    // Updated automatically to the source address of inbound packets,
    // which handles NAT address/port remapping.
    bool setPeer(const std::string& ip, uint16_t port);

    // Start the background network thread. For the first
    // punchDurationMs it also emits 'H' heartbeats every 200ms to
    // open the NAT mapping on both sides.
    void start(int punchDurationMs = 5000);
    void stop();

    // True once any datagram has been received from the peer.
    bool isPeerReachable() const { return peerReachable_.load(); }

    // Reliable channel (KCP). sendReliable is thread-safe.
    bool sendReliable(const void* data, size_t size);
    // Pops one complete reliable message; false when the queue is empty.
    bool recvReliable(std::vector<uint8_t>& out);

    // Unreliable channel (raw UDP, intended for video). Not retransmitted.
    bool sendUnreliable(const void* data, size_t size);
    bool recvUnreliable(std::vector<uint8_t>& out);

private:
    static int kcpOutputThunk(const char* buf, int len, ikcpcb* kcp, void* user);
    void networkLoop(int punchDurationMs);
    void handleDatagram(const uint8_t* data, size_t len,
                        const struct sockaddr_in& from);
    bool sendDatagram(const void* data, size_t size, uint8_t tag);

    int socket_ = -1;
    uint16_t localPort_ = 0;
    std::atomic<bool> running_{false};
    std::thread thread_;

    std::mutex kcpMutex_;
    ikcpcb* kcp_ = nullptr;
    bool peerSet_ = false;

    std::mutex queueMutex_;
    std::vector<std::vector<uint8_t>> reliableQueue_;
    std::vector<std::vector<uint8_t>> unreliableQueue_;

    std::atomic<bool> peerReachable_{false};
    // Peer endpoint is guarded by kcpMutex_ (written in networkLoop,
    // read in sendDatagram under the same mutex for KCP sends; raw
    // sends take a snapshot under queueMutex_-free atomic-friendly path).
    std::string peerIp_;
    uint16_t peerPort_ = 0;
    std::mutex peerMutex_;
};
