#include "screen_capture.h"
#include <iostream>
#include <limits>
#include <cstring>

#if defined(__linux__)
namespace {
uint8_t extractColorComponent(unsigned long pixel, unsigned long mask) {
    if (mask == 0) return 0;
    unsigned int shift = 0;
    while (((mask >> shift) & 1UL) == 0UL) ++shift;
    const unsigned long componentMask = mask >> shift;
    const unsigned long value = (pixel & mask) >> shift;
    return static_cast<uint8_t>((value * 255UL) / componentMask);
}
}
#endif

ScreenCapture::ScreenCapture() 
    : initialized(false), screenWidth(0), screenHeight(0) {
#ifdef _WIN32
    d3dDevice = nullptr;
    d3dContext = nullptr;
    outputDuplication = nullptr;
    stagingTexture = nullptr;
#elif defined(__linux__)
    display = nullptr;
    rootWindow = 0;
#endif
}

ScreenCapture::~ScreenCapture() {
    cleanup();
}

bool ScreenCapture::init() {
#ifdef _WIN32
    IDXGIFactory1* factory = nullptr;
    IDXGIAdapter1* adapter = nullptr;
    IDXGIOutput* output = nullptr;
    IDXGIOutput1* output1 = nullptr;
    HRESULT result = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory));
    if (FAILED(result)) {
        std::cerr << "[ERROR] CreateDXGIFactory1 failed (0x" << std::hex << result << std::dec << ")." << std::endl;
        return false;
    }
    result = factory->EnumAdapters1(0, &adapter);
    if (SUCCEEDED(result)) {
        result = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                   D3D11_SDK_VERSION, &d3dDevice, nullptr, &d3dContext);
    }
    if (SUCCEEDED(result)) result = adapter->EnumOutputs(0, &output);
    if (SUCCEEDED(result)) result = output->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void**>(&output1));
    if (SUCCEEDED(result)) result = output1->DuplicateOutput(d3dDevice, &outputDuplication);
    if (output1) output1->Release();
    if (output) output->Release();
    if (adapter) adapter->Release();
    if (factory) factory->Release();
    if (FAILED(result)) {
        std::cerr << "[ERROR] Could not initialize DXGI Desktop Duplication (0x"
                  << std::hex << result << std::dec << ")." << std::endl;
        cleanup();
        return false;
    }

    DXGI_OUTDUPL_DESC duplicationDesc{};
    outputDuplication->GetDesc(&duplicationDesc);
    screenWidth = static_cast<int>(duplicationDesc.ModeDesc.Width);
    screenHeight = static_cast<int>(duplicationDesc.ModeDesc.Height);
    D3D11_TEXTURE2D_DESC stagingDesc{};
    stagingDesc.Width = static_cast<UINT>(screenWidth);
    stagingDesc.Height = static_cast<UINT>(screenHeight);
    stagingDesc.MipLevels = 1;
    stagingDesc.ArraySize = 1;
    stagingDesc.Format = duplicationDesc.ModeDesc.Format;
    stagingDesc.SampleDesc.Count = 1;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    result = d3dDevice->CreateTexture2D(&stagingDesc, nullptr, &stagingTexture);
    if (FAILED(result)) {
        std::cerr << "[ERROR] Could not create DXGI readback texture (0x"
                  << std::hex << result << std::dec << ")." << std::endl;
        cleanup();
        return false;
    }
    initialized = true;
    std::cout << "[INFO] DXGI Desktop Duplication initialized at " << screenWidth
              << "x" << screenHeight << "." << std::endl;
    return true;
#elif defined(__linux__)
    std::cout << "[DEBUG] Opening X11 display for screen capture." << std::endl;
    if (!XInitThreads()) {
        std::cerr << "[ERROR] XInitThreads failed; cannot safely use X11 from multiple threads." << std::endl;
        return false;
    }
    display = XOpenDisplay(nullptr);
    if (!display) {
        std::cerr << "[ERROR] XOpenDisplay failed. An X11 display is required; "
                     "if you are using Wayland, log in to an X11 session for now." << std::endl;
        return false;
    }

    const int screen = DefaultScreen(display);
    rootWindow = XDefaultRootWindow(display);
    screenWidth = DisplayWidth(display, screen);
    screenHeight = DisplayHeight(display, screen);
    if (rootWindow == 0 || screenWidth <= 0 || screenHeight <= 0) {
        std::cerr << "[ERROR] X11 returned invalid root-window dimensions ("
                  << screenWidth << "x" << screenHeight << ")." << std::endl;
        cleanup();
        return false;
    }

    initialized = true;
    std::cout << "[DEBUG] X11 screen capture initialized at " << screenWidth
              << "x" << screenHeight << "." << std::endl;
    return true;
#else
    std::cerr << "[ERROR] Screen capture is supported only on Windows and Linux." << std::endl;
    return false;
#endif
}

bool ScreenCapture::captureFrame(std::vector<uint8_t>& outBuffer, int& outWidth, int& outHeight) {
    if (!initialized) {
        std::cerr << "[ERROR] captureFrame called before successful initialization." << std::endl;
        return false;
    }
    
#ifdef _WIN32
    DXGI_OUTDUPL_FRAME_INFO frameInfo{};
    IDXGIResource* desktopResource = nullptr;
    const HRESULT acquireResult = outputDuplication->AcquireNextFrame(16, &frameInfo, &desktopResource);
    if (acquireResult == DXGI_ERROR_WAIT_TIMEOUT) return false;
    if (FAILED(acquireResult)) {
        std::cerr << "[ERROR] AcquireNextFrame failed (0x" << std::hex << acquireResult << std::dec << ")." << std::endl;
        return false;
    }
    ID3D11Texture2D* desktopTexture = nullptr;
    const HRESULT textureResult = desktopResource->QueryInterface(
        __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&desktopTexture));
    desktopResource->Release();
    if (FAILED(textureResult)) {
        outputDuplication->ReleaseFrame();
        return false;
    }
    d3dContext->CopyResource(stagingTexture, desktopTexture);
    desktopTexture->Release();
    outputDuplication->ReleaseFrame();

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT mapResult = d3dContext->Map(stagingTexture, 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(mapResult)) return false;
    const size_t bytesPerPixel = 4;
    const size_t bufferSize = static_cast<size_t>(screenWidth) *
                              static_cast<size_t>(screenHeight) * bytesPerPixel;
    outBuffer.resize(bufferSize);
    for (int row = 0; row < screenHeight; ++row) {
        std::memcpy(outBuffer.data() + static_cast<size_t>(row) * screenWidth * bytesPerPixel,
                    static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(row) * mapped.RowPitch,
                    static_cast<size_t>(screenWidth) * bytesPerPixel);
    }
    d3dContext->Unmap(stagingTexture, 0);
    outWidth = screenWidth;
    outHeight = screenHeight;
    return true;
#elif defined(__linux__)
    const size_t bufferSize = static_cast<size_t>(screenWidth) *
                              static_cast<size_t>(screenHeight) * 4;
    XImage* image = XGetImage(display, rootWindow, 0, 0,
                              static_cast<unsigned int>(screenWidth),
                              static_cast<unsigned int>(screenHeight),
                              AllPlanes, ZPixmap);
    if (!image) {
        std::cerr << "[ERROR] XGetImage failed while capturing the root window." << std::endl;
        return false;
    }

    outBuffer.resize(bufferSize);
    for (int y = 0; y < screenHeight; ++y) {
        for (int x = 0; x < screenWidth; ++x) {
            const unsigned long pixel = XGetPixel(image, x, y);
            const size_t offset = (static_cast<size_t>(y) * screenWidth + x) * 4;
            outBuffer[offset] = extractColorComponent(pixel, image->blue_mask);
            outBuffer[offset + 1] = extractColorComponent(pixel, image->green_mask);
            outBuffer[offset + 2] = extractColorComponent(pixel, image->red_mask);
            outBuffer[offset + 3] = 0;
        }
    }
    XDestroyImage(image);
    outWidth = screenWidth;
    outHeight = screenHeight;
    return true;
#else
    std::cerr << "[ERROR] Screen capture is supported only on Windows and Linux." << std::endl;
    return false;
#endif
}

void ScreenCapture::cleanup() {
#ifdef _WIN32
    if (stagingTexture) { stagingTexture->Release(); stagingTexture = nullptr; }
    if (outputDuplication) { outputDuplication->Release(); outputDuplication = nullptr; }
    if (d3dContext) { d3dContext->Release(); d3dContext = nullptr; }
    if (d3dDevice) { d3dDevice->Release(); d3dDevice = nullptr; }
#elif defined(__linux__)
    if (display) {
        XCloseDisplay(display);
        display = nullptr;
    }
    rootWindow = 0;
#endif
    
    initialized = false;
}

int ScreenCapture::getScreenWidth() const {
    return screenWidth;
}

int ScreenCapture::getScreenHeight() const {
    return screenHeight;
}