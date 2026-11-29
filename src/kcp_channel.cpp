#include "kcp_channel.h"
#include <iostream>
#include "ikcp.h"

#include <chrono>
#include <cstring>
#include <stdexcept>

#ifdef _WIN32
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #include <io.h>
#else
    #include <fcntl.h>
    #include <netinet/in.h>
    #include <sys/socket.h>
    #include <unistd.h>
    #include <arpa/inet.h>
#endif

namespace {

constexpr uint8_t TAG_HEARTBEAT = 'H';
constexpr uint8_t TAG_KCP = 'K';
constexpr uint8_t TAG_UNRELIABLE = 'V';

// Fixed KCP conversation id; both endpoints must agree on it.
constexpr IUINT32 KCP_CONV = 0x4B435031;  // "KCP1"

constexpr int KCP_MTU = 1400;
constexpr int KCP_SNDBUF = 256;
constexpr int KCP_RCVBUF = 256;

IUINT32 nowMs() {
    return static_cast<IUINT32>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

sockaddr_in makeAddr(const std::string& ip, uint16_t port) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, ip.c_str(), &addr.sin_addr);
    return addr;
}

} // namespace

KcpChannel::KcpChannel() = default;

KcpChannel::~KcpChannel() {
    stop();
#ifdef _WIN32
    if (socket_ >= 0) closesocket(socket_);
    WSACleanup();
#else
    if (socket_ >= 0) ::close(socket_);
#endif
}

bool KcpChannel::init(uint16_t localPort, std::string& error) {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        error = "WSAStartup failed.";
        return false;
    }
#endif
    socket_ = static_cast<int>(socket(AF_INET, SOCK_DGRAM, 0));
    if (socket_ < 0) {
        error = "Could not create UDP socket.";
        return false;
    }

    // Non-blocking so the network thread can poll without stalling.
#ifdef _WIN32
    u_long mode = 1;
    ioctlsocket(socket_, FIONBIO, &mode);
#else
    const int flags = fcntl(socket_, F_GETFL, 0);
    fcntl(socket_, F_SETFL, flags | O_NONBLOCK);
#endif

    sockaddr_in addr = makeAddr("0.0.0.0", localPort);
    if (bind(socket_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        error = "Could not bind UDP port " + std::to_string(localPort) +
                " (already in use?).";
#ifdef _WIN32
        closesocket(socket_);
        socket_ = -1;
        WSACleanup();
#else
        ::close(socket_);
        socket_ = -1;
#endif
        return false;
    }
    localPort_ = localPort;

    {
        std::lock_guard<std::mutex> lock(kcpMutex_);
        kcp_ = ikcp_create(KCP_CONV, this);
        if (!kcp_) {
            error = "ikcp_create failed.";
            return false;
        }
        ikcp_setoutput(kcp_, &KcpChannel::kcpOutputThunk);
        ikcp_wndsize(kcp_, KCP_SNDBUF, KCP_RCVBUF);
        ikcp_setmtu(kcp_, KCP_MTU);
        // Fast mode: nodelay=1, interval=10ms, resend=2, nc=1 (no congestion control)
        ikcp_nodelay(kcp_, 1, 10, 2, 1);
    }
    return true;
}

bool KcpChannel::setPeer(const std::string& ip, uint16_t port) {
    if (ip.empty() || port == 0) return false;
    std::lock_guard<std::mutex> lock(peerMutex_);
    peerIp_ = ip;
    peerPort_ = port;
    peerSet_ = true;
    return true;
}

void KcpChannel::start(int punchDurationMs) {
    if (running_.exchange(true)) return;
    thread_ = std::thread(&KcpChannel::networkLoop, this, punchDurationMs);
}

void KcpChannel::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    std::lock_guard<std::mutex> lock(kcpMutex_);
    if (kcp_) {
        ikcp_release(kcp_);
        kcp_ = nullptr;
    }
}

int KcpChannel::kcpOutputThunk(const char* buf, int len, ikcpcb* /*kcp*/,
                               void* user) {
    auto* self = static_cast<KcpChannel*>(user);
    // Prepend the KCP tag so the receiver can demultiplex channels.
    std::vector<uint8_t> packet(static_cast<size_t>(len) + 1);
    packet[0] = TAG_KCP;
    std::memcpy(packet.data() + 1, buf, static_cast<size_t>(len));
    if (!self->sendDatagram(packet.data(), packet.size(), TAG_KCP)) {
        return -1;
    }
    return 0;
}

bool KcpChannel::sendDatagram(const void* data, size_t size, uint8_t /*tag*/) {
    sockaddr_in dest;
    {
        std::lock_guard<std::mutex> lock(peerMutex_);
        if (!peerSet_) return false;
        dest = makeAddr(peerIp_, peerPort_);
    }
    const int sent = sendto(socket_, static_cast<const char*>(data),
                            static_cast<int>(size), 0,
                            reinterpret_cast<const sockaddr*>(&dest),
                            sizeof(dest));
    return sent == static_cast<int>(size);
}

void KcpChannel::handleDatagram(const uint8_t* data, size_t len,
                                const sockaddr_in& from) {
    peerReachable_ = true;

    // Adopt the actual source address: NATs may rewrite the mapping
    // observed by the signaling server.
    char ipStr[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &from.sin_addr, ipStr, sizeof(ipStr));
    {
        std::lock_guard<std::mutex> lock(peerMutex_);
        peerIp_ = ipStr;
        peerPort_ = ntohs(from.sin_port);
        peerSet_ = true;
    }

    if (len == 0) return;
    switch (data[0]) {
        case TAG_HEARTBEAT:
            break;  // reachability already recorded
        case TAG_KCP:
            // Caller (networkLoop) already holds kcpMutex_.
            if (len > 1 && kcp_) {
                ikcp_input(kcp_, reinterpret_cast<const char*>(data + 1),
                           static_cast<long>(len - 1));
            }
            break;
        case TAG_UNRELIABLE:
            if (len > 1) {
                std::lock_guard<std::mutex> lock(queueMutex_);
                unreliableQueue_.emplace_back(data + 1, data + len);
            }
            break;
        default:
            break;
    }
}

void KcpChannel::networkLoop(int /*punchDurationMs*/) {
    IUINT32 lastPunchMs = 0;
    uint8_t heartbeat[1] = {TAG_HEARTBEAT};
    uint8_t recvBuf[2048];

    while (running_) {
        const IUINT32 current = nowMs();

        {
            std::lock_guard<std::mutex> lock(kcpMutex_);
            if (kcp_) {
                ikcp_update(kcp_, current);

                // Drain all pending inbound datagrams.
                for (;;) {
                    sockaddr_in from{};
                    socklen_t fromLen = sizeof(from);
                    const int n = recvfrom(socket_, reinterpret_cast<char*>(recvBuf),
                                           sizeof(recvBuf), 0,
                                           reinterpret_cast<sockaddr*>(&from),
                                           &fromLen);
                    if (n <= 0) break;
                    handleDatagram(recvBuf, static_cast<size_t>(n), from);
                }

                // Drain complete KCP messages into the reliable queue.
                for (;;) {
                    const int peek = ikcp_peeksize(kcp_);
                    if (peek <= 0) break;
                    std::vector<uint8_t> msg(static_cast<size_t>(peek));
                    const int n = ikcp_recv(kcp_, reinterpret_cast<char*>(msg.data()), peek);
                    if (n <= 0) break;
                    msg.resize(static_cast<size_t>(n));
                    std::lock_guard<std::mutex> qlock(queueMutex_);
                    reliableQueue_.push_back(std::move(msg));
                }
            }
        }

        // Keep punching until the peer answers; KCP traffic then maintains
        // the NAT mapping. Heartbeats are tiny (~1 byte every 200ms).
        if (!peerReachable_ && current - lastPunchMs >= 200) {
            lastPunchMs = current;
            sendDatagram(heartbeat, sizeof(heartbeat), TAG_HEARTBEAT);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

bool KcpChannel::sendReliable(const void* data, size_t size) {
    if (!data || size == 0 || size > 0xFFFFFFFFu) return false;
    std::lock_guard<std::mutex> lock(kcpMutex_);
    if (!kcp_) return false;
    return ikcp_send(kcp_, static_cast<const char*>(data),
                     static_cast<int>(size)) >= 0;
}

bool KcpChannel::recvReliable(std::vector<uint8_t>& out) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (reliableQueue_.empty()) return false;
    out = std::move(reliableQueue_.front());
    reliableQueue_.erase(reliableQueue_.begin());
    return true;
}

bool KcpChannel::sendUnreliable(const void* data, size_t size) {
    if (!data || size == 0) return false;
    // Tag + payload in a single datagram.
    std::vector<uint8_t> packet(size + 1);
    packet[0] = TAG_UNRELIABLE;
    std::memcpy(packet.data() + 1, data, size);
    return sendDatagram(packet.data(), packet.size(), TAG_UNRELIABLE);
}

bool KcpChannel::recvUnreliable(std::vector<uint8_t>& out) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (unreliableQueue_.empty()) return false;
    out = std::move(unreliableQueue_.front());
    unreliableQueue_.erase(unreliableQueue_.begin());
    return true;
}
