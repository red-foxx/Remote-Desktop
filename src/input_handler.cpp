#include "input_handler.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <thread>

#include "input_control.h"

namespace {

streamproto::InputPacket makePacket(streamproto::InputType type) {
    streamproto::InputPacket packet{};
    packet.type = static_cast<uint8_t>(type);
    return packet;
}

uint8_t sdlButtonToWire(int sdlButton) {
    switch (sdlButton) {
        case SDL_BUTTON_LEFT: return 1;
        case SDL_BUTTON_RIGHT: return 2;
        case SDL_BUTTON_MIDDLE: return 3;
        default: return 0;
    }
}

} // namespace

uint16_t InputHandler::sdlScancodeToVirtualKey(SDL_Scancode scancode) {
    if (scancode >= SDL_SCANCODE_A && scancode <= SDL_SCANCODE_Z) {
        return static_cast<uint16_t>('A' + (scancode - SDL_SCANCODE_A));
    }
    if (scancode >= SDL_SCANCODE_1 && scancode <= SDL_SCANCODE_9) {
        return static_cast<uint16_t>('1' + (scancode - SDL_SCANCODE_1));
    }
    if (scancode >= SDL_SCANCODE_F1 && scancode <= SDL_SCANCODE_F12) {
        return static_cast<uint16_t>(0x70 + (scancode - SDL_SCANCODE_F1));
    }

    switch (scancode) {
        case SDL_SCANCODE_0: return '0';
        case SDL_SCANCODE_RETURN: return 0x0d;
        case SDL_SCANCODE_ESCAPE: return 0x1b;
        case SDL_SCANCODE_BACKSPACE: return 0x08;
        case SDL_SCANCODE_TAB: return 0x09;
        case SDL_SCANCODE_SPACE: return 0x20;
        case SDL_SCANCODE_MINUS: return 0xbd;
        case SDL_SCANCODE_EQUALS: return 0xbb;
        case SDL_SCANCODE_LEFTBRACKET: return 0xdb;
        case SDL_SCANCODE_RIGHTBRACKET: return 0xdd;
        case SDL_SCANCODE_BACKSLASH: return 0xdc;
        case SDL_SCANCODE_NONUSHASH: return 0xe2;
        case SDL_SCANCODE_SEMICOLON: return 0xba;
        case SDL_SCANCODE_APOSTROPHE: return 0xde;
        case SDL_SCANCODE_GRAVE: return 0xc0;
        case SDL_SCANCODE_COMMA: return 0xbc;
        case SDL_SCANCODE_PERIOD: return 0xbe;
        case SDL_SCANCODE_SLASH: return 0xbf;
        case SDL_SCANCODE_CAPSLOCK: return 0x14;
        case SDL_SCANCODE_PRINTSCREEN: return 0x2c;
        case SDL_SCANCODE_SCROLLLOCK: return 0x91;
        case SDL_SCANCODE_PAUSE: return 0x13;
        case SDL_SCANCODE_INSERT: return 0x2d;
        case SDL_SCANCODE_HOME: return 0x24;
        case SDL_SCANCODE_PAGEUP: return 0x21;
        case SDL_SCANCODE_DELETE: return 0x2e;
        case SDL_SCANCODE_END: return 0x23;
        case SDL_SCANCODE_PAGEDOWN: return 0x22;
        case SDL_SCANCODE_RIGHT: return 0x27;
        case SDL_SCANCODE_LEFT: return 0x25;
        case SDL_SCANCODE_DOWN: return 0x28;
        case SDL_SCANCODE_UP: return 0x26;
        case SDL_SCANCODE_NUMLOCKCLEAR: return 0x90;
        case SDL_SCANCODE_KP_DIVIDE: return 0x6f;
        case SDL_SCANCODE_KP_MULTIPLY: return 0x6a;
        case SDL_SCANCODE_KP_MINUS: return 0x6d;
        case SDL_SCANCODE_KP_PLUS: return 0x6b;
        case SDL_SCANCODE_KP_ENTER: return 0x0d;
        case SDL_SCANCODE_KP_1: return 0x61;
        case SDL_SCANCODE_KP_2: return 0x62;
        case SDL_SCANCODE_KP_3: return 0x63;
        case SDL_SCANCODE_KP_4: return 0x64;
        case SDL_SCANCODE_KP_5: return 0x65;
        case SDL_SCANCODE_KP_6: return 0x66;
        case SDL_SCANCODE_KP_7: return 0x67;
        case SDL_SCANCODE_KP_8: return 0x68;
        case SDL_SCANCODE_KP_9: return 0x69;
        case SDL_SCANCODE_KP_0: return 0x60;
        case SDL_SCANCODE_KP_PERIOD: return 0x6e;
        case SDL_SCANCODE_LCTRL: return 0xa2;
        case SDL_SCANCODE_LSHIFT: return 0xa0;
        case SDL_SCANCODE_LALT: return 0xa4;
        case SDL_SCANCODE_LGUI: return 0x5b;
        case SDL_SCANCODE_RCTRL: return 0xa3;
        case SDL_SCANCODE_RSHIFT: return 0xa1;
        case SDL_SCANCODE_RALT: return 0xa5;
        case SDL_SCANCODE_RGUI: return 0x5c;
        case SDL_SCANCODE_MENU: return 0x5d;
        default: return 0;
    }
}

bool InputHandler::scaleWindowPointToHost(int windowX, int windowY,
                                          const SDL_Rect& viewport,
                                          int hostWidth, int hostHeight,
                                          int& hostX, int& hostY) {
    if (viewport.w <= 0 || viewport.h <= 0 || windowX < viewport.x ||
        windowY < viewport.y || windowX >= viewport.x + viewport.w ||
        windowY >= viewport.y + viewport.h) {
        return false;
    }
    hostX = (windowX - viewport.x) * hostWidth / viewport.w;
    hostY = (windowY - viewport.y) * hostHeight / viewport.h;
    hostX = std::clamp(hostX, 0, hostWidth - 1);
    hostY = std::clamp(hostY, 0, hostHeight - 1);
    return true;
}

bool InputHandler::sendInputPacket(KcpChannel& channel,
                                   const streamproto::InputPacket& packet) {
    return channel.sendReliable(&packet, sizeof(packet));
}

bool InputHandler::pollClientEvents(SDL_Window* window, KcpChannel& channel,
                                    const SDL_Rect& viewport, int hostWidth,
                                    int hostHeight, bool& quitRequested) {
    bool disconnect = false;
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_QUIT) {
            quitRequested = true;
            disconnect = true;
            break;
        }
        if (event.type == SDL_WINDOWEVENT &&
            event.window.windowID == SDL_GetWindowID(window) &&
            event.window.event == SDL_WINDOWEVENT_CLOSE) {
            quitRequested = true;
            disconnect = true;
            break;
        }

        const bool windowFocused = SDL_GetKeyboardFocus() == window;
        if ((event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) &&
            event.key.windowID == SDL_GetWindowID(window) && windowFocused) {
            if (event.type == SDL_KEYDOWN && event.key.repeat == 0 &&
                event.key.keysym.scancode == SDL_SCANCODE_ESCAPE) {
                quitRequested = true;
                disconnect = true;
                break;
            }
            if (event.type == SDL_KEYDOWN && event.key.repeat == 0 &&
                event.key.keysym.scancode == SDL_SCANCODE_F11) {
                const Uint32 flags = SDL_GetWindowFlags(window);
                const Uint32 mode = (flags & SDL_WINDOW_FULLSCREEN_DESKTOP)
                                        ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP;
                SDL_SetWindowFullscreen(window, mode);
                continue;
            }
            if (event.type == SDL_KEYDOWN && event.key.repeat != 0) continue;

            const uint16_t vk = sdlScancodeToVirtualKey(event.key.keysym.scancode);
            if (vk == 0) continue;
            auto packet = makePacket(streamproto::InputType::KeyboardKey);
            packet.state = event.type == SDL_KEYDOWN ? 1 : 0;
            packet.virtualKey = vk;
            packet.scanCode = static_cast<uint32_t>(event.key.keysym.scancode);
            if (!sendInputPacket(channel, packet)) return false;
            continue;
        }

        if (!windowFocused || hostWidth == 0 || hostHeight == 0) continue;

        if (event.type == SDL_MOUSEMOTION &&
            event.motion.windowID == SDL_GetWindowID(window)) {
            int hostX = 0, hostY = 0;
            if (scaleWindowPointToHost(event.motion.x, event.motion.y, viewport,
                                       hostWidth, hostHeight, hostX, hostY)) {
                auto packet = makePacket(streamproto::InputType::MouseMove);
                packet.x = hostX;
                packet.y = hostY;
                if (!sendInputPacket(channel, packet)) return false;
            }
        } else if ((event.type == SDL_MOUSEBUTTONDOWN ||
                    event.type == SDL_MOUSEBUTTONUP) &&
                   event.button.windowID == SDL_GetWindowID(window)) {
            const uint8_t button = sdlButtonToWire(event.button.button);
            if (button == 0) continue;
            int hostX = 0, hostY = 0;
            const bool inside = scaleWindowPointToHost(
                event.button.x, event.button.y, viewport, hostWidth, hostHeight,
                hostX, hostY);
            const bool isDown = event.type == SDL_MOUSEBUTTONDOWN;
            if (inside || !isDown) {
                auto packet = makePacket(streamproto::InputType::MouseClick);
                packet.button = button;
                packet.state = isDown ? 1 : 0;
                packet.x = hostX;
                packet.y = hostY;
                if (!sendInputPacket(channel, packet)) return false;
            }
        } else if (event.type == SDL_MOUSEWHEEL &&
                   event.wheel.windowID == SDL_GetWindowID(window)) {
            int delta = event.wheel.y;
            if (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) delta = -delta;
            if (delta != 0) {
                auto packet = makePacket(streamproto::InputType::MouseScroll);
                packet.delta = delta;
                if (!sendInputPacket(channel, packet)) return false;
            }
        }
    }
    return !disconnect;
}

void InputHandler::hostInputLoop(KcpChannel& channel, InputController& controller,
                                 std::atomic<bool>& running,
                                 std::atomic<bool>& clientDisconnected) {
    std::vector<uint8_t> raw;
    while (running.load()) {
        if (!channel.recvReliable(raw)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        if (raw.size() != sizeof(streamproto::InputPacket)) continue;
        const auto* packet = reinterpret_cast<const streamproto::InputPacket*>(raw.data());
        switch (static_cast<streamproto::InputType>(packet->type)) {
            case streamproto::InputType::MouseMove:
                controller.moveMouse(packet->x, packet->y);
                break;
            case streamproto::InputType::MouseClick:
                controller.clickMouse(static_cast<MouseButton>(packet->button),
                                      packet->state != 0);
                break;
            case streamproto::InputType::MouseScroll:
                controller.scrollMouse(packet->delta);
                break;
            case streamproto::InputType::KeyboardKey:
                controller.pressKey(packet->virtualKey, packet->state != 0);
                break;
            case streamproto::InputType::Disconnect:
                clientDisconnected = true;
                running = false;
                break;
        }
    }
}
