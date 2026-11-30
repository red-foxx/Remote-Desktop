#pragma once

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}

class VideoEncoderFFmpeg {
public:
    using PacketCallback = std::function<void(const uint8_t* data, size_t size,
                                              bool keyframe)>;

    VideoEncoderFFmpeg();
    ~VideoEncoderFFmpeg();
    VideoEncoderFFmpeg(const VideoEncoderFFmpeg&) = delete;
    VideoEncoderFFmpeg& operator=(const VideoEncoderFFmpeg&) = delete;

    bool open(int width, int height, int fps, FILE* output);
    // Streaming variant: encoded Annex-B packets are delivered to callback
    // instead of being written to a file. bitrateKbps controls the target.
    bool openStream(int width, int height, int fps, int bitrateKbps,
                    PacketCallback callback);
    bool encodeBGRA(const uint8_t* pixels, int stride);
    bool finish();
    const std::string& encoderName() const;

private:
    bool writeAvailablePackets();
    bool openEncoder(const AVCodec* codec, int width, int height, int fps,
                     int bitrateKbps, bool hardware);
    bool initEncoder(int width, int height, int fps, int bitrateKbps);
    void closeEncoder();

    AVCodecContext* context_;
    AVFrame* softwareFrame_;
    AVFrame* hardwareFrame_;
    AVPacket* packet_;
    AVBufferRef* deviceContext_;
    SwsContext* scaler_;
    FILE* output_;
    PacketCallback packetCallback_;
    int64_t frameIndex_;
    bool hardware_;
    std::string encoderName_;
};

// Streaming H.264 decoder: feed encoded Annex-B packets, pull BGRA frames.
class VideoDecoderStream {
public:
    VideoDecoderStream();
    ~VideoDecoderStream();
    VideoDecoderStream(const VideoDecoderStream&) = delete;
    VideoDecoderStream& operator=(const VideoDecoderStream&) = delete;

    bool open();
    // Returns true when a complete BGRA frame was produced by this packet.
    bool decodePacket(const uint8_t* data, size_t size,
                      std::vector<uint8_t>& bgra, int& width, int& height);
    void flush();

private:
    // receiveFrames: 1 = frame produced, 0 = need more input, -1 = decoder error
    int receiveFrames(std::vector<uint8_t>& bgra, int& width, int& height);
    bool openDecoderContext(bool softwareOnly);
    void reopenSoftware();
    void noteDecodeError();

    AVCodecContext* context_;
    AVFrame* frame_;
    AVFrame* cpuFrame_;
    AVPacket* packet_;
    SwsContext* scaler_;
    int width_;
    int height_;
    int consecutiveErrors_;
    bool softwareFallback_;
};

class VideoDecoderFFmpeg {
public:
    VideoDecoderFFmpeg();
    ~VideoDecoderFFmpeg();
    VideoDecoderFFmpeg(const VideoDecoderFFmpeg&) = delete;
    VideoDecoderFFmpeg& operator=(const VideoDecoderFFmpeg&) = delete;

    bool decodeFile(const std::string& inputPath, FILE* rawOutput,
                    uint64_t& decodedFrames, int& width, int& height);

private:
    bool writeDecodedFrames(AVFormatContext* format, AVCodecContext* decoder,
                            int streamIndex, AVFrame* frame, AVPacket* packet,
                            SwsContext*& scaler, FILE* output,
                            uint64_t& decodedFrames, int& width, int& height);
};

// (VideoDecoderStream is declared above.)