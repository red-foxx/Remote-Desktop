#pragma once

// input_handler.h - Mouse/keyboard forwarding over the reliable KCP channel.
//
// Client side: SDL2 events -> InputPacket -> KcpChannel::sendReliable.
// Host side:   KcpChannel::recvReliable -> InputPacket -> InputController
//              (SendInput on Windows / XTest on Linux).

#include <atomic>

#include <SDL.h>

#include "kcp_channel.h"
#include "stream_protocol.h"

class InputController;

class InputHandler {
public:
    // Polls all pending SDL events for the client window, forwards them to
    // the host, and reports whether the user asked to disconnect.
    // viewport/hostWidth/hostHeight map window pixels to host screen pixels.
    static bool pollClientEvents(SDL_Window* window, KcpChannel& channel,
                                 const SDL_Rect& viewport, int hostWidth,
                                 int hostHeight, bool& quitRequested);

    static bool sendInputPacket(KcpChannel& channel,
                                const streamproto::InputPacket& packet);

    // Host side: blocks until `running` is cleared or the client disconnects.
    // Runs on its own thread.
    static void hostInputLoop(KcpChannel& channel, InputController& controller,
                              std::atomic<bool>& running,
                              std::atomic<bool>& clientDisconnected);

    // Maps an SDL scancode to a Windows virtual-key code (also used as the
    // generic key identifier on Linux via InputController's mapping).
    static uint16_t sdlScancodeToVirtualKey(SDL_Scancode scancode);

    // Maps a window-relative point into host screen coordinates.
    // Returns false when the point is outside the remote image area.
    static bool scaleWindowPointToHost(int windowX, int windowY,
                                       const SDL_Rect& viewport,
                                       int hostWidth, int hostHeight,
                                       int& hostX, int& hostY);
};
