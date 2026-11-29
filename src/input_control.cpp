#include "input_control.h"
#include <iostream>
#include <algorithm>
#include <cstdint>
#include <cstdlib>

#ifdef _WIN32
    #include <windows.h>
#elif defined(__linux__)
    #include <X11/keysym.h>
    #include <X11/extensions/XTest.h>
#endif

#if defined(__linux__)
namespace {
KeySym virtualKeyToKeySym(uint16_t virtualKey) {
    if (virtualKey >= 0x41 && virtualKey <= 0x5a) {
        return static_cast<KeySym>('a' + (virtualKey - 0x41));
    }
    if (virtualKey >= 0x30 && virtualKey <= 0x39) {
        return static_cast<KeySym>('0' + (virtualKey - 0x30));
    }
    if (virtualKey >= 0x70 && virtualKey <= 0x7b) {
        return XK_F1 + (virtualKey - 0x70);
    }

    switch (virtualKey) {
        case 0x08: return XK_BackSpace;
        case 0x09: return XK_Tab;
        case 0x0d: return XK_Return;
        case 0x10: return XK_Shift_L;
        case 0x11: return XK_Control_L;
        case 0x12: return XK_Alt_L;
        case 0x1b: return XK_Escape;
        case 0x20: return XK_space;
        case 0x21: return XK_Page_Up;
        case 0x22: return XK_Page_Down;
        case 0x23: return XK_End;
        case 0x24: return XK_Home;
        case 0x25: return XK_Left;
        case 0x26: return XK_Up;
        case 0x27: return XK_Right;
        case 0x28: return XK_Down;
        case 0x2d: return XK_Insert;
        case 0x2e: return XK_Delete;
        case 0x5b: return XK_Super_L;
        case 0x5c: return XK_Super_R;
        case 0xBA: return XK_semicolon;
        case 0xBB: return XK_equal;
        case 0xBC: return XK_comma;
        case 0xBD: return XK_minus;
        case 0xBE: return XK_period;
        case 0xBF: return XK_slash;
        case 0xC0: return XK_grave;
        case 0xDB: return XK_bracketleft;
        case 0xDC: return XK_backslash;
        case 0xDD: return XK_bracketright;
        case 0xDE: return XK_apostrophe;
        default: return NoSymbol;
    }
}
}
#endif

InputController::InputController() 
    : initialized(false), screenWidth(0), screenHeight(0)
#ifdef __linux__
    , display(nullptr)
#endif
    {}

InputController::~InputController() {
    cleanup();
}

bool InputController::init() {
#ifdef _WIN32
    std::cout << "[DEBUG] Initializing input controller." << std::endl;
    screenWidth = GetSystemMetrics(SM_CXSCREEN);
    screenHeight = GetSystemMetrics(SM_CYSCREEN);
    
    if (screenWidth == 0 || screenHeight == 0) {
        std::cerr << "[ERROR] Input initialization failed: GetSystemMetrics returned zero." << std::endl;
        return false;
    }
    
    initialized = true;
    std::cout << "[DEBUG] Input controller initialized for " << screenWidth << "x" << screenHeight << "." << std::endl;
    return true;
#elif defined(__linux__)
    std::cout << "[DEBUG] Opening X11 display for input injection." << std::endl;
    display = XOpenDisplay(nullptr);
    if (!display) {
        std::cerr << "[ERROR] XOpenDisplay failed for input. An X11 session is required; "
                     "if you are using Wayland, log in to an X11 session for now." << std::endl;
        return false;
    }

    int eventBase = 0;
    int errorBase = 0;
    int majorVersion = 0;
    int minorVersion = 0;
    if (!XTestQueryExtension(display, &eventBase, &errorBase, &majorVersion, &minorVersion)) {
        std::cerr << "[ERROR] XTest extension is unavailable on this X11 server." << std::endl;
        cleanup();
        return false;
    }

    const int screen = DefaultScreen(display);
    screenWidth = DisplayWidth(display, screen);
    screenHeight = DisplayHeight(display, screen);
    if (screenWidth <= 0 || screenHeight <= 0) {
        std::cerr << "[ERROR] X11 returned invalid input screen dimensions." << std::endl;
        cleanup();
        return false;
    }

    initialized = true;
    std::cout << "[DEBUG] XTest input initialized for " << screenWidth << "x"
              << screenHeight << " (extension " << majorVersion << "."
              << minorVersion << ")." << std::endl;
    return true;
#else
    std::cerr << "[ERROR] Input control is supported only on Windows and Linux." << std::endl;
    return false;
#endif
}

void InputController::moveMouse(int x, int y) {
    if (!initialized) {
        std::cerr << "[ERROR] moveMouse called before successful initialization." << std::endl;
        return;
    }
    
#ifdef _WIN32
    normalizeCoordinates(x, y);
    
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
    input.mi.dx = x;
    input.mi.dy = y;
    
    if (SendInput(1, &input, sizeof(INPUT)) != 1) {
        std::cerr << "[ERROR] SendInput(mouse move) failed (Windows error " << GetLastError() << ")." << std::endl;
    }
#elif defined(__linux__)
    x = std::clamp(x, 0, screenWidth - 1);
    y = std::clamp(y, 0, screenHeight - 1);
    if (!XTestFakeMotionEvent(display, DefaultScreen(display), x, y, CurrentTime)) {
        std::cerr << "[ERROR] XTestFakeMotionEvent failed." << std::endl;
        return;
    }
    XFlush(display);
#endif
}

void InputController::clickMouse(MouseButton button, bool isDown) {
    if (!initialized) {
        std::cerr << "[ERROR] clickMouse called before successful initialization." << std::endl;
        return;
    }
    
#ifdef _WIN32
    INPUT input{};
    input.type = INPUT_MOUSE;
    
    DWORD flags = 0;
    if (button == MouseButton::LEFT) {
        flags = isDown ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
    } else if (button == MouseButton::RIGHT) {
        flags = isDown ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
    } else if (button == MouseButton::MIDDLE) {
        flags = isDown ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
    }
    if (flags == 0) {
        std::cerr << "[ERROR] clickMouse received an unsupported mouse button." << std::endl;
        return;
    }
    
    input.mi.dwFlags = flags;
    if (SendInput(1, &input, sizeof(INPUT)) != 1) {
        std::cerr << "[ERROR] SendInput(mouse click) failed (Windows error " << GetLastError() << ")." << std::endl;
    }
#elif defined(__linux__)
    unsigned int xButton = 0;
    if (button == MouseButton::LEFT) xButton = 1;
    else if (button == MouseButton::MIDDLE) xButton = 2;
    else if (button == MouseButton::RIGHT) xButton = 3;
    else {
        std::cerr << "[ERROR] clickMouse received an unsupported mouse button." << std::endl;
        return;
    }
    if (!XTestFakeButtonEvent(display, xButton, isDown ? True : False, CurrentTime)) {
        std::cerr << "[ERROR] XTestFakeButtonEvent failed." << std::endl;
        return;
    }
    XFlush(display);
#endif
}

void InputController::scrollMouse(int delta) {
    if (!initialized) {
        std::cerr << "[ERROR] scrollMouse called before successful initialization." << std::endl;
        return;
    }
    
#ifdef _WIN32
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_WHEEL;
    const int64_t wheelDelta = static_cast<int64_t>(delta) * WHEEL_DELTA;
    input.mi.mouseData = static_cast<DWORD>(std::clamp<int64_t>(wheelDelta, -0x80000000LL, 0x7fffffffLL));
    
    if (SendInput(1, &input, sizeof(INPUT)) != 1) {
        std::cerr << "[ERROR] SendInput(mouse wheel) failed (Windows error " << GetLastError() << ")." << std::endl;
    }
#elif defined(__linux__)
    if (delta == 0) return;
    const unsigned int button = delta > 0 ? 4U : 5U;
    const int steps = std::clamp(std::abs(delta), 1, 20);
    for (int step = 0; step < steps; ++step) {
        if (!XTestFakeButtonEvent(display, button, True, CurrentTime) ||
            !XTestFakeButtonEvent(display, button, False, CurrentTime)) {
            std::cerr << "[ERROR] XTestFakeButtonEvent(mouse wheel) failed." << std::endl;
            return;
        }
    }
    XFlush(display);
#endif
}

void InputController::pressKey(uint16_t virtualKey, bool isDown) {
    if (!initialized) {
        std::cerr << "[ERROR] pressKey called before successful initialization." << std::endl;
        return;
    }
    
#ifdef _WIN32
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = virtualKey;
    input.ki.dwFlags = isDown ? 0 : KEYEVENTF_KEYUP;
    
    if (SendInput(1, &input, sizeof(INPUT)) != 1) {
        std::cerr << "[ERROR] SendInput(keyboard) failed (Windows error " << GetLastError() << ")." << std::endl;
    }
#elif defined(__linux__)
    const KeySym keySym = virtualKeyToKeySym(virtualKey);
    if (keySym == NoSymbol) {
        std::cerr << "[ERROR] Unsupported virtual key code for Linux X11: " << virtualKey << "." << std::endl;
        return;
    }
    const KeyCode keyCode = XKeysymToKeycode(display, keySym);
    if (keyCode == 0) {
        std::cerr << "[ERROR] X11 has no keycode for virtual key " << virtualKey << "." << std::endl;
        return;
    }
    if (!XTestFakeKeyEvent(display, keyCode, isDown ? True : False, CurrentTime)) {
        std::cerr << "[ERROR] XTestFakeKeyEvent failed." << std::endl;
        return;
    }
    XFlush(display);
#endif
}

void InputController::cleanup() {
#ifdef __linux__
    if (display) {
        XCloseDisplay(display);
        display = nullptr;
    }
#endif
    initialized = false;
}

void InputController::normalizeCoordinates(int& x, int& y) {
    if (screenWidth <= 1 || screenHeight <= 1) return;
    
    // Convert to 0-65535 range required by MOUSEEVENTF_ABSOLUTE
    x = static_cast<int>((static_cast<int64_t>(x) * 65535) / (screenWidth - 1));
    y = static_cast<int>((static_cast<int64_t>(y) * 65535) / (screenHeight - 1));
    
    // Clamp values
    if (x < 0) x = 0;
    if (x > 65535) x = 65535;
    if (y < 0) y = 0;
    if (y > 65535) y = 65535;
}