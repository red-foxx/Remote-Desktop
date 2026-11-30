#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "app_config.h"
#include "common.h"
#include "input_control.h"
#include "input_handler.h"
#include "kcp_channel.h"
#include "signaling.h"
#include "stream_protocol.h"
#include "video_pipeline.h"
#include "video_stream.h"
#include <SDL.h>
#include <SDL_main.h>

#ifdef _WIN32
#include <conio.h>
#include <windows.h>
#endif

namespace {

constexpr int INITIAL_WINDOW_WIDTH = 1280;
constexpr int INITIAL_WINDOW_HEIGHT = 720;
constexpr int TARGET_RENDER_FRAME_MS = 1000 / 60;
constexpr int REACHABILITY_TIMEOUT_MS = 12000;

bool sdlInitialized = false;

// Adds an inbound UDP firewall rule for this executable so hole punching
// works without a manual firewall prompt. Requires admin rights; silently
// skips when the rule already exists or elevation is missing.
void ensureFirewallRule() {
#ifdef _WIN32
    char exePath[MAX_PATH] = {};
    if (GetModuleFileNameA(nullptr, exePath, MAX_PATH) == 0) return;

    // Check whether the rule already exists.
    bool exists = false;
    if (FILE* check = _popen("netsh advfirewall firewall show rule name=\"RemoteDesktopCLI\"", "r")) {
        char line[512];
        while (std::fgets(line, sizeof(line), check)) {
            if (std::strstr(line, "RemoteDesktopCLI")) { exists = true; break; }
        }
        _pclose(check);
    }
    if (exists) return;

    const std::string cmd = std::string(
        "netsh advfirewall firewall add rule name=\"RemoteDesktopCLI\" "
        "dir=in action=allow protocol=UDP program=\"") + exePath + "\"";
    if (std::system(cmd.c_str()) == 0) {
        std::cout << "[INFO] Added Windows Firewall rule for UDP (RemoteDesktopCLI)." << std::endl;
    } else {
        std::cout << "[WARN] Could not add firewall rule (needs admin). If P2P fails, "
                     "run this once in an admin terminal:" << std::endl;
        std::cout << "       netsh advfirewall firewall add rule name=\"RemoteDesktopCLI\" "
                     "dir=in action=allow protocol=UDP program=\"" << exePath << "\""
                  << std::endl;
    }
#endif
}

void printBanner() {
    std::cout << "  ____    ___   _  __  _   _      _       ___   " << std::endl;
    std::cout << " |  _ \\  |_ _| | |/ / | | | |    / \\     / _ \\  " << std::endl;
    std::cout << " | | | |  | |  | ' /  | |_| |   / _ \\   | | | | " << std::endl;
    std::cout << " | |_| |  | |  | . \\  |  _  |  / ___ \\  | |_| | " << std::endl;
    std::cout << " |____/  |___| |_|\\_\\ |_| |_| /_/   \\_\\  \\___/  " << std::endl;
    std::cout << " " << std::endl;
    std::cout << "              By HUSSAINx             " << std::endl;
    std::cout << " " << std::endl;
}

std::string printLocalEndpoints(uint16_t udpPort) {
    std::string publicIp;
    std::string ipError;
    if (discoverPublicIp(publicIp, ipError)) {
        std::cout << "Public IP: " << publicIp << std::endl;
    } else {
        std::cout << "[WARN] Could not detect public IP (" << ipError << ")." << std::endl;
        std::cout << "       Set REMOTE_DESKTOP_PUBLIC_IP to override." << std::endl;
    }
    std::cout << "UDP port selected for hole punching: " << udpPort << std::endl;
    return publicIp;
}

bool prepareConfig(AppConfig& config) {
    loadAppConfig(config);
    if (config.apiUrl.empty()) {
        std::cout << "Signaling server URL (for example https://your-service.onrender.com): "
                  << std::flush;
        if (!(std::cin >> config.apiUrl)) return false;
        std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
    }
    if (config.apiUrl.rfind("https://", 0) != 0 &&
        config.apiUrl.rfind("http://", 0) != 0) {
        std::cerr << "[ERROR] Server URL must start with http:// or https://." << std::endl;
        return false;
    }
    saveAppConfig(config);
    std::cout << "[INFO] Signaling server: " << config.apiUrl << std::endl;
    return true;
}

// Establishes the P2P UDP channel: hole-punch heartbeats + KCP, waits for
// the first inbound datagram. Returns false when no path was found.
bool establishP2P(KcpChannel& channel, const PeerEndpoint& peer,
                  uint16_t localPort) {
    std::cout << std::endl;
    std::cout << "=== P2P CONNECTION (UDP hole punching + KCP) ===" << std::endl;
    std::cout << "Peer endpoint: " << peer.address << ":" << peer.udpPort << std::endl;

    std::string error;
    if (!channel.init(localPort, error)) {
        std::cerr << "[ERROR] UDP transport init failed: " << error << std::endl;
        return false;
    }
    if (!channel.setPeer(peer.address, peer.udpPort)) {
        std::cerr << "[ERROR] Invalid peer endpoint." << std::endl;
        return false;
    }
    channel.start(5000);

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(REACHABILITY_TIMEOUT_MS);
    while (!channel.isPeerReachable() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (channel.isPeerReachable()) {
        std::cout << "[INFO] P2P path established." << std::endl;
        return true;
    }
    std::cerr << "[ERROR] Hole punching failed: no inbound packets within "
              << REACHABILITY_TIMEOUT_MS / 1000 << "s. Check NAT/firewall." << std::endl;
    return false;
}

// When both peers share the same public IP they sit behind the same NAT/LAN;
// prefer the peer's LAN address for a direct connection (public-IP hole
// punching often fails due to NAT hairpin restrictions).
PeerEndpoint selectPeerEndpoint(const PeerEndpoint& peer,
                                const std::string& myPublicIp) {
    PeerEndpoint out = peer;
    if (!peer.localAddress.empty() && !myPublicIp.empty() &&
        peer.address == myPublicIp) {
        out.address = peer.localAddress;
    }
    return out;
}

// ============================ HOST ============================

void hostMode(const AppConfig& config) {
    std::cout << std::endl << "=== HOST MODE ===" << std::endl;

    const uint16_t udpPort = findFreeUdpPort();
    if (udpPort == 0) {
        std::cerr << "[ERROR] Could not allocate a UDP port." << std::endl;
        return;
    }
    const std::string publicIp = printLocalEndpoints(udpPort);
    const std::string localIp = discoverLocalIp();
    if (!localIp.empty()) std::cout << "LAN IP: " << localIp << std::endl;

    SignalingClient signaling(config.apiUrl);
    std::string error;
    if (!signaling.connect(error)) {
        std::cerr << "[ERROR] " << error << std::endl;
        return;
    }

    std::string pin;
    if (!signaling.registerHost(udpPort, publicIp, localIp, pin, error)) {
        std::cerr << "[ERROR] Host registration failed: " << error << std::endl;
        signaling.disconnect();
        return;
    }

    std::cout << std::endl;
    std::cout << "============================================" << std::endl;
    std::cout << "  Your six-digit session code:  " << pin << std::endl;
    std::cout << "  Share it with the client. It expires in 10 minutes." << std::endl;
    std::cout << "============================================" << std::endl;
    std::cout << std::endl;
    std::cout << "Waiting for a client request..." << std::endl;

    PeerEndpoint peer;
    for (;;) {
        ClientRequest request;
        if (!signaling.waitForClientRequest(request, error)) {
            std::cerr << "[ERROR] " << error << std::endl;
            signaling.disconnect();
            return;
        }

        std::cout << "Client request from " << request.peer.address
                  << ":" << request.peer.udpPort << std::endl;
        std::cout << "Approve this connection? [y/N]: " << std::flush;
        std::string answer;
        std::getline(std::cin, answer);
        const bool approve = !answer.empty() &&
                             (answer[0] == 'y' || answer[0] == 'Y');

        if (!signaling.respondToClientRequest(request.requestId, approve, error)) {
            std::cerr << "[ERROR] Could not send approval response: " << error << std::endl;
            signaling.disconnect();
            return;
        }
        if (!approve) {
            std::cout << "Request rejected. Waiting for another client..." << std::endl;
            continue;
        }

        if (!signaling.waitForClientConnected(peer, error)) {
            std::cerr << "[ERROR] " << error << std::endl;
            signaling.disconnect();
            return;
        }
        break;
    }

    std::cout << std::endl;
    std::cout << "============================================" << std::endl;
    std::cout << "  Client approved and connected!" << std::endl;
    std::cout << "  Peer address: " << peer.address << std::endl;
    std::cout << "  Peer UDP port: " << peer.udpPort << std::endl;
    std::cout << "============================================" << std::endl;

    KcpChannel channel;
    const PeerEndpoint effectivePeer = selectPeerEndpoint(peer, publicIp);
    if (effectivePeer.address != peer.address) {
        std::cout << "[INFO] Same public IP detected - using LAN address "
                  << effectivePeer.address << std::endl;
    }
    if (!establishP2P(channel, effectivePeer, udpPort)) {
        signaling.disconnect();
        return;
    }

    // Start input injection (client -> host) on its own thread.
    InputController input;
    if (!input.init()) {
        std::cerr << "[ERROR] Input controller init failed." << std::endl;
        channel.stop();
        signaling.disconnect();
        return;
    }
    std::atomic<bool> sessionRunning{true};
    std::atomic<bool> clientDisconnected{false};
    std::thread inputThread(InputHandler::hostInputLoop,
                            std::ref(channel), std::ref(input),
                            std::ref(sessionRunning), std::ref(clientDisconnected));

    // Start screen capture + H.264 encode + unreliable send.
    VideoSender sender;
    if (!sender.start(channel, config.fps, config.bitrateKbps, error)) {
        std::cerr << "[ERROR] Video sender failed: " << error << std::endl;
        sessionRunning = false;
        inputThread.join();
        channel.stop();
        signaling.disconnect();
        return;
    }

    std::cout << "SESSION ACTIVE. Press Enter to stop, or wait for the client to disconnect."
              << std::endl;
    std::cout << "Settings: " << config.fps << " fps, " << config.bitrateKbps
              << " kbps" << std::endl;

    uint64_t lastFrames = 0;
    auto lastStats = std::chrono::steady_clock::now();
    while (sessionRunning.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
#ifdef _WIN32
        // Enter key stops the host session.
        if (_kbhit() && _getch() == '\r') {
            sessionRunning = false;
            break;
        }
#endif
        const auto now = std::chrono::steady_clock::now();
        if (now - lastStats >= std::chrono::seconds(2)) {
            const double elapsed = std::chrono::duration<double>(now - lastStats).count();
            const uint64_t frames = sender.framesSent();
            const double sendFps = (frames - lastFrames) / elapsed;
            std::cout << "\r[HOST] Sent FPS: " << static_cast<int>(sendFps)
                      << " | frames: " << frames
                      << " | UDP packets: " << sender.packetsSent()
                      << "          " << std::flush;
            lastFrames = frames;
            lastStats = now;
        }
    }

    std::cout << std::endl;
    if (clientDisconnected.load()) {
        std::cout << "[INFO] Client disconnected; ending session." << std::endl;
    } else {
        std::cout << "[INFO] Host ended the session." << std::endl;
    }

    // Notify the client before tearing down.
    streamproto::InputPacket bye = {};
    bye.type = static_cast<uint8_t>(streamproto::InputType::Disconnect);
    InputHandler::sendInputPacket(channel, bye);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    sessionRunning = false;
    inputThread.join();
    sender.stop();
    input.cleanup();
    channel.stop();
    signaling.disconnect();
    std::cout << "Session ended." << std::endl;
}

// ============================ CLIENT ============================

SDL_Rect calculateRemoteViewport(int windowWidth, int windowHeight,
                                 int hostWidth, int hostHeight) {
    SDL_Rect viewport{0, 0, 0, 0};
    if (windowWidth <= 0 || windowHeight <= 0 || hostWidth <= 0 || hostHeight <= 0) {
        return viewport;
    }
    const double scale = std::min(static_cast<double>(windowWidth) / hostWidth,
                                  static_cast<double>(windowHeight) / hostHeight);
    viewport.w = std::max(1, static_cast<int>(hostWidth * scale));
    viewport.h = std::max(1, static_cast<int>(hostHeight * scale));
    viewport.x = (windowWidth - viewport.w) / 2;
    viewport.y = (windowHeight - viewport.h) / 2;
    return viewport;
}

void clientMode(const AppConfig& config) {
    std::cout << std::endl << "=== CLIENT MODE ===" << std::endl;

    std::string pin;
    std::cout << "Enter the six-digit session code: " << std::flush;
    if (!(std::cin >> pin)) {
        std::cerr << "[ERROR] Failed to read session code." << std::endl;
        return;
    }
    std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
    if (pin.size() != PIN_LENGTH ||
        !std::all_of(pin.begin(), pin.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        std::cerr << "[ERROR] Session code must be exactly " << PIN_LENGTH
                  << " digits." << std::endl;
        return;
    }

    const uint16_t udpPort = findFreeUdpPort();
    if (udpPort == 0) {
        std::cerr << "[ERROR] Could not allocate a UDP port." << std::endl;
        return;
    }
    const std::string publicIp = printLocalEndpoints(udpPort);
    const std::string localIp = discoverLocalIp();
    if (!localIp.empty()) std::cout << "LAN IP: " << localIp << std::endl;

    SignalingClient signaling(config.apiUrl);
    std::string error;
    if (!signaling.connect(error)) {
        std::cerr << "[ERROR] " << error << std::endl;
        return;
    }

    std::cout << "Requesting connection to session " << pin << "..." << std::endl;
    PeerEndpoint host;
    if (!signaling.connectAsClient(pin, udpPort, publicIp, localIp, host, error)) {
        std::cerr << "[ERROR] " << error << std::endl;
        signaling.disconnect();
        return;
    }

    std::cout << std::endl;
    std::cout << "============================================" << std::endl;
    std::cout << "  Host approved your request!" << std::endl;
    std::cout << "  Host address: " << host.address << std::endl;
    std::cout << "  Host UDP port: " << host.udpPort << std::endl;
    std::cout << "============================================" << std::endl;

    KcpChannel channel;
    const PeerEndpoint effectiveHost = selectPeerEndpoint(host, publicIp);
    if (effectiveHost.address != host.address) {
        std::cout << "[INFO] Same public IP detected - using LAN address "
                  << effectiveHost.address << std::endl;
    }
    if (!establishP2P(channel, effectiveHost, udpPort)) {
        signaling.disconnect();
        return;
    }

    // SDL window + renderer.
    if (!sdlInitialized) {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
            std::cerr << "[ERROR] SDL_Init failed: " << SDL_GetError() << std::endl;
            channel.stop();
            signaling.disconnect();
            return;
        }
        sdlInitialized = true;
    }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");

    SDL_Window* window = SDL_CreateWindow(
        "Remote Desktop - Connected",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        INITIAL_WINDOW_WIDTH, INITIAL_WINDOW_HEIGHT, SDL_WINDOW_RESIZABLE);
    if (!window) {
        std::cerr << "[ERROR] SDL_CreateWindow failed: " << SDL_GetError() << std::endl;
        channel.stop();
        signaling.disconnect();
        return;
    }

    SDL_Renderer* renderer = SDL_CreateRenderer(
        window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) {
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!renderer) {
        std::cerr << "[ERROR] SDL_CreateRenderer failed: " << SDL_GetError() << std::endl;
        SDL_DestroyWindow(window);
        channel.stop();
        signaling.disconnect();
        return;
    }

    VideoReceiver receiver;
    if (!receiver.start(channel, error)) {
        std::cerr << "[ERROR] Video receiver failed: " << error << std::endl;
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        channel.stop();
        signaling.disconnect();
        return;
    }

    std::cout << "SESSION ACTIVE. Press ESC or close the window to disconnect."
              << std::endl;

    SDL_Texture* texture = nullptr;
    int hostWidth = 0;
    int hostHeight = 0;
    bool sizedToHost = false;
    bool quitRequested = false;
    bool clientRunning = true;

    uint64_t lastDecoded = 0;
    auto lastStats = std::chrono::steady_clock::now();

    while (clientRunning) {
        const uint32_t frameStart = SDL_GetTicks();

        // Drain the reliable channel: the host's Disconnect packet ends the session.
        std::vector<uint8_t> reliableMsg;
        while (channel.recvReliable(reliableMsg)) {
            if (reliableMsg.size() == sizeof(streamproto::InputPacket)) {
                const auto* pkt = reinterpret_cast<const streamproto::InputPacket*>(
                    reliableMsg.data());
                if (pkt->type == static_cast<uint8_t>(streamproto::InputType::Disconnect)) {
                    std::cout << "[INFO] Host ended the session." << std::endl;
                    clientRunning = false;
                    quitRequested = true;
                }
            }
        }
        if (!clientRunning) break;

        int windowWidth = 0;
        int windowHeight = 0;
        SDL_GetWindowSize(window, &windowWidth, &windowHeight);
        const SDL_Rect inputViewport = calculateRemoteViewport(
            windowWidth, windowHeight, hostWidth, hostHeight);

        if (!InputHandler::pollClientEvents(window, channel, inputViewport,
                                            hostWidth, hostHeight,
                                            quitRequested)) {
            clientRunning = false;
            break;
        }
        if (quitRequested) {
            clientRunning = false;
            break;
        }

        // Decode -> render newest frame.
        std::vector<uint8_t> bgra;
        int frameW = 0;
        int frameH = 0;
        if (receiver.getLatestFrame(bgra, frameW, frameH) && !bgra.empty()) {
            if (texture == nullptr || frameW != hostWidth || frameH != hostHeight) {
                SDL_Texture* newTexture = SDL_CreateTexture(
                    renderer, SDL_PIXELFORMAT_BGRA8888, SDL_TEXTUREACCESS_STREAMING,
                    frameW, frameH);
                if (!newTexture) {
                    std::cerr << "[ERROR] SDL_CreateTexture failed: " << SDL_GetError()
                              << std::endl;
                    clientRunning = false;
                    break;
                }
                if (texture) SDL_DestroyTexture(texture);
                texture = newTexture;
                hostWidth = frameW;
                hostHeight = frameH;
                if (!sizedToHost) {
                    SDL_SetWindowSize(window, hostWidth, hostHeight);
                    sizedToHost = true;
                }
                std::cout << "[INFO] Remote resolution: " << hostWidth << "x"
                          << hostHeight << std::endl;
            }
            if (SDL_UpdateTexture(texture, nullptr, bgra.data(), hostWidth * 4) != 0) {
                std::cerr << "[ERROR] SDL_UpdateTexture failed: " << SDL_GetError()
                          << std::endl;
                clientRunning = false;
                break;
            }
        }

        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        if (texture && hostWidth > 0 && hostHeight > 0) {
            SDL_RenderCopy(renderer, texture, nullptr, &inputViewport);
        }
        SDL_RenderPresent(renderer);

        // Stats overlay via window title.
        const auto now = std::chrono::steady_clock::now();
        if (now - lastStats >= std::chrono::seconds(2)) {
            const double elapsed = std::chrono::duration<double>(now - lastStats).count();
            const uint64_t decoded = receiver.framesDecoded();
            const double decodeFps = (decoded - lastDecoded) / elapsed;
            char title[128];
            std::snprintf(title, sizeof(title),
                          "Remote Desktop - %.0f fps | dropped chunks: %llu",
                          decodeFps,
                          static_cast<unsigned long long>(receiver.chunksDropped()));
            SDL_SetWindowTitle(window, title);
            lastDecoded = decoded;
            lastStats = now;
        }

        const uint32_t elapsed = SDL_GetTicks() - frameStart;
        if (elapsed < TARGET_RENDER_FRAME_MS) {
            SDL_Delay(TARGET_RENDER_FRAME_MS - elapsed);
        }
    }

    // Notify host before leaving.
    streamproto::InputPacket bye = {};
    bye.type = static_cast<uint8_t>(streamproto::InputType::Disconnect);
    InputHandler::sendInputPacket(channel, bye);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    if (texture) SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    receiver.stop();
    channel.stop();
    signaling.disconnect();
    std::cout << std::endl << "[INFO] Client disconnected; returning to menu." << std::endl;
}

} // namespace

extern "C" int main(int argc, char* argv[]) {
    if (argc >= 2 && std::string(argv[1]) == "--video-test") {
        const int frameLimit = argc >= 3 ? std::max(1, std::atoi(argv[2])) : 120;
        const std::string h264Path = argc >= 4 ? argv[3] : "capture.h264";
        const std::string rawPath = argc >= 5 ? argv[4] : "decoded.bgra";
        return runLocalVideoPipeline(frameLimit, h264Path, rawPath);
    }

    AppConfig config;
    if (!prepareConfig(config)) return 1;
    ensureFirewallRule();

    bool appRunning = true;
    while (appRunning) {
        printBanner();
        std::cout << "1. Host Mode (Share Screen)" << std::endl;
        std::cout << "2. Client Mode (View & Control)" << std::endl;
        std::cout << "3. Exit" << std::endl;
        std::cout << "Enter your choice: " << std::flush;

        int choice = 0;
        if (!(std::cin >> choice)) {
            if (std::cin.eof()) {
                std::cout << std::endl << "[INFO] Input closed; exiting." << std::endl;
                break;
            }
            std::cin.clear();
            std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
            std::cerr << "[ERROR] Enter 1, 2, or 3." << std::endl;
            continue;
        }
        std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');

        switch (choice) {
            case 1:
                hostMode(config);
                break;
            case 2:
                clientMode(config);
                break;
            case 3:
                appRunning = false;
                break;
            default:
                std::cout << "Invalid choice." << std::endl;
        }
    }

    if (sdlInitialized) {
        SDL_Quit();
        sdlInitialized = false;
    }
    std::cout << "Exiting..." << std::endl;
    return 0;
}
