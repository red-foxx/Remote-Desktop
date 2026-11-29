#pragma once

#include <cstdint>
#include <vector>
#include "common.h"

#ifdef _WIN32
    #include <d3d11.h>
    #include <dxgi1_2.h>
#elif defined(__linux__)
    #include <X11/Xlib.h>
    #include <X11/Xutil.h>
#else
    #error "Screen capture is supported only on Windows and Linux."
#endif

class ScreenCapture {
public:
    ScreenCapture();
    ~ScreenCapture();
    
    bool init();
    bool captureFrame(std::vector<uint8_t>& outBuffer, int& outWidth, int& outHeight);
    void cleanup();
    
    int getScreenWidth() const;
    int getScreenHeight() const;

private:
    bool initialized;
    int screenWidth;
    int screenHeight;
    
#ifdef _WIN32
    ID3D11Device* d3dDevice;
    ID3D11DeviceContext* d3dContext;
    IDXGIOutputDuplication* outputDuplication;
    ID3D11Texture2D* stagingTexture;
#elif defined(__linux__)
    Display* display;
    Window rootWindow;
#endif
};