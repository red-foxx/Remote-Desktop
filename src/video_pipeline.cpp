#include "video_pipeline.h"

#include "screen_capture.h"
#include "video_codec.h"

#include <chrono>
#include <cstdio>
#include <iostream>
#include <thread>
#include <vector>

int runLocalVideoPipeline(int frameLimit, const std::string& h264Path,
                          const std::string& rawPath) {
    if (frameLimit <= 0) {
        std::cerr << "Frame count must be a positive integer." << std::endl;
        return 2;
    }
    FILE* encodedOutput = std::fopen(h264Path.c_str(), "wb");
    if (!encodedOutput) {
        std::cerr << "Could not open H.264 output file: " << h264Path << std::endl;
        return 1;
    }

    ScreenCapture capture;
    if (!capture.init()) {
        std::fclose(encodedOutput);
        return 1;
    }
    VideoEncoderFFmpeg encoder;
    if (!encoder.open(capture.getScreenWidth(), capture.getScreenHeight(), 60, encodedOutput)) {
        capture.cleanup();
        std::fclose(encodedOutput);
        return 1;
    }

    std::vector<uint8_t> pixels;
    int width = 0;
    int height = 0;
    int encodedFrames = 0;
    auto nextFrame = std::chrono::steady_clock::now();
    auto lastCapturedFrame = nextFrame;
    while (encodedFrames < frameLimit) {
        nextFrame += std::chrono::microseconds(1'000'000 / 60);
        if (capture.captureFrame(pixels, width, height)) {
            lastCapturedFrame = std::chrono::steady_clock::now();
            if (!encoder.encodeBGRA(pixels.data(), width * 4)) {
                std::cerr << "FFmpeg failed to encode captured frame " << encodedFrames << "." << std::endl;
                capture.cleanup();
                std::fclose(encodedOutput);
                return 1;
            }
            ++encodedFrames;
        } else if (std::chrono::steady_clock::now() - lastCapturedFrame > std::chrono::seconds(3)) {
            std::cerr << "DXGI has not produced a frame for 3 seconds; capture may be unavailable or lost."
                      << std::endl;
            capture.cleanup();
            std::fclose(encodedOutput);
            return 1;
        }
        std::this_thread::sleep_until(nextFrame);
    }
    const bool flushed = encoder.finish();
    capture.cleanup();
    std::fclose(encodedOutput);
    if (!flushed) {
        std::cerr << "FFmpeg failed while flushing encoder output." << std::endl;
        return 1;
    }

    FILE* rawOutput = std::fopen(rawPath.c_str(), "wb");
    if (!rawOutput) {
        std::cerr << "Could not open decoded raw output file: " << rawPath << std::endl;
        return 1;
    }
    VideoDecoderFFmpeg decoder;
    uint64_t decodedFrames = 0;
    int decodedWidth = 0;
    int decodedHeight = 0;
    const bool decoded = decoder.decodeFile(h264Path, rawOutput, decodedFrames,
                                            decodedWidth, decodedHeight);
    std::fclose(rawOutput);
    if (!decoded) {
        std::cerr << "Could not decode the generated H.264 stream." << std::endl;
        return 1;
    }
    std::cout << "[INFO] Captured and encoded " << encodedFrames << " frames; decoded "
              << decodedFrames << " frames at " << decodedWidth << "x" << decodedHeight << "."
              << std::endl;
    std::cout << "[INFO] H.264: " << h264Path << " | BGRA raw frames: " << rawPath
              << " (frame size " << (static_cast<uint64_t>(decodedWidth) * decodedHeight * 4)
              << " bytes; no per-frame header)." << std::endl;
    return 0;
}