#pragma once

// video_stream.h - Live H.264 streaming over KcpChannel.
//
// VideoSender (host): DXGI capture -> FFmpeg encode -> chunk -> unreliable UDP.
// VideoReceiver (client): unreliable UDP -> reassemble -> FFmpeg decode ->
// BGRA frame queue with a small jitter buffer.

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "kcp_channel.h"
#include "screen_capture.h"
#include "video_codec.h"

class VideoSender {
public:
    VideoSender();
    ~VideoSender();

    VideoSender(const VideoSender&) = delete;
    VideoSender& operator=(const VideoSender&) = delete;

    // Captures the full screen; fps/bitrateKbps come from config.
    bool start(KcpChannel& channel, int fps, int bitrateKbps,
               std::string& error);
    void stop();

    uint64_t framesSent() const { return framesSent_.load(); }
    uint64_t packetsSent() const { return packetsSent_.load(); }

private:
    void captureLoop();
    void sendEncodedPacket(const uint8_t* data, size_t size, bool keyframe);

    KcpChannel* channel_ = nullptr;
    ScreenCapture capture_;
    VideoEncoderFFmpeg encoder_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> framesSent_{0};
    std::atomic<uint64_t> packetsSent_{0};
    std::atomic<uint32_t> sequence_{0};
    int frameIntervalMs_ = 16;
};

class VideoReceiver {
public:
    VideoReceiver();
    ~VideoReceiver();

    VideoReceiver(const VideoReceiver&) = delete;
    VideoReceiver& operator=(const VideoReceiver&) = delete;

    bool start(KcpChannel& channel, std::string& error);
    void stop();

    // Returns the newest decoded BGRA frame (jitter buffer keeps up to 3).
    // Returns false when no frame is available yet.
    bool getLatestFrame(std::vector<uint8_t>& bgra, int& width, int& height);

    uint64_t framesDecoded() const { return framesDecoded_.load(); }
    uint64_t chunksDropped() const { return chunksDropped_.load(); }

private:
    struct PartialPacket {
        uint16_t total = 0;
        uint8_t  keyframe = 0;
        size_t   lastChunkSize = 0;      // payload size of the final chunk
        std::vector<uint8_t> received;   // bitmap of received chunks
        std::vector<uint8_t> data;       // reassembled payload
        uint64_t lastSeenMs = 0;
    };

    void receiveLoop();
    void handleChunk(const uint8_t* data, size_t size);
    void expirePartials(uint64_t nowMs);
    void pushDecodedFrame(std::vector<uint8_t>&& bgra, int width, int height);

    KcpChannel* channel_ = nullptr;
    VideoDecoderStream decoder_;
    std::thread thread_;
    std::atomic<bool> running_{false};

    std::mutex partialMutex_;
    std::unordered_map<uint32_t, PartialPacket> partials_;

    std::mutex frameMutex_;
    std::vector<std::vector<uint8_t>> frameQueue_;  // jitter buffer, max 3
    std::vector<int> frameWidths_;
    std::vector<int> frameHeights_;

    std::atomic<uint64_t> framesDecoded_{0};
    std::atomic<uint64_t> chunksDropped_{0};
};
