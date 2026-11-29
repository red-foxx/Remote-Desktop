#pragma once

#include <cstdint>
#include "common.h"

#ifdef _WIN32
    #include <windows.h>
#elif defined(__linux__)
    #include <X11/Xlib.h>
#else
    #error "Input control is supported only on Windows and Linux."
#endif

class InputController {
public:
    InputController();
    ~InputController();
    
    bool init();
    void moveMouse(int x, int y);
    void clickMouse(MouseButton button, bool isDown);
    void scrollMouse(int delta);
    void pressKey(uint16_t virtualKey, bool isDown);
    void cleanup();

private:
    bool initialized;
    int screenWidth;
    int screenHeight;
#ifdef __linux__
    Display* display;
#endif
    
    void normalizeCoordinates(int& x, int& y);
};