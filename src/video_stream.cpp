#include "video_stream.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>

#include "stream_protocol.h"

namespace {

using Clock = std::chrono::steady_clock;

uint64_t nowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now().time_since_epoch()).count());
}

} // namespace

// ============================ VideoSender ============================

VideoSender::VideoSender() = default;

VideoSender::~VideoSender() {
    stop();
}

bool VideoSender::start(KcpChannel& channel, int fps, int bitrateKbps,
                        std::string& error) {
    if (running_.load()) return true;
    channel_ = &channel;
    frameIntervalMs_ = fps > 0 ? 1000 / fps : 16;

    if (!capture_.init()) {
        error = "DXGI/X11 screen capture initialization failed.";
        return false;
    }
    const int width = capture_.getScreenWidth();
    const int height = capture_.getScreenHeight();
    if (width <= 0 || height <= 0) {
        error = "Screen capture reported invalid dimensions.";
        capture_.cleanup();
        return false;
    }
    if (!encoder_.openStream(width, height, fps, bitrateKbps,
        [this](const uint8_t* data, size_t size, bool keyframe) {
            sendEncodedPacket(data, size, keyframe);
        })) {
        error = "H.264 encoder initialization failed.";
        capture_.cleanup();
        return false;
    }

    running_ = true;
    thread_ = std::thread(&VideoSender::captureLoop, this);
    std::cout << "[INFO] Video sender started: " << width << "x" << height
              << " @ " << fps << " fps, " << bitrateKbps << " kbps, encoder="
              << encoder_.encoderName() << std::endl;
    return true;
}

void VideoSender::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    encoder_.finish();
    capture_.cleanup();
    channel_ = nullptr;
}

void VideoSender::sendEncodedPacket(const uint8_t* data, size_t size, bool keyframe) {
    if (!channel_ || !data || size == 0) return;

    const uint32_t seq = sequence_++;
    const size_t chunkCount =
        (size + streamproto::VIDEO_CHUNK_PAYLOAD - 1) / streamproto::VIDEO_CHUNK_PAYLOAD;
    if (chunkCount == 0 || chunkCount > streamproto::VIDEO_MAX_CHUNKS) {
        return;  // encoded packet too large for the chunking scheme
    }

    for (size_t i = 0; i < chunkCount; ++i) {
        streamproto::VideoPacketHeader header{};
        header.sequence = seq;
        header.chunkIndex = static_cast<uint16_t>(i);
        header.chunkTotal = static_cast<uint16_t>(chunkCount);
        header.keyframe = keyframe ? 1 : 0;

        const size_t offset = i * streamproto::VIDEO_CHUNK_PAYLOAD;
        const size_t chunkSize = std::min(streamproto::VIDEO_CHUNK_PAYLOAD, size - offset);

        std::vector<uint8_t> packet(streamproto::VIDEO_PACKET_HEADER_SIZE + chunkSize);
        std::memcpy(packet.data(), &header, streamproto::VIDEO_PACKET_HEADER_SIZE);
        std::memcpy(packet.data() + streamproto::VIDEO_PACKET_HEADER_SIZE,
                    data + offset, chunkSize);

        if (channel_->sendUnreliable(packet.data(), packet.size())) {
            ++packetsSent_;
        }
    }
}

void VideoSender::captureLoop() {
    std::vector<uint8_t> frame;
    int width = 0;
    int height = 0;
    const auto interval = std::chrono::milliseconds(frameIntervalMs_);

    while (running_) {
        const auto frameStart = Clock::now();
        if (capture_.captureFrame(frame, width, height) && !frame.empty()) {
            encoder_.encodeBGRA(frame.data(), width * 4);
            ++framesSent_;
        }
        const auto elapsed = Clock::now() - frameStart;
        if (elapsed < interval) {
            std::this_thread::sleep_for(interval - elapsed);
        }
    }
}

// ============================ VideoReceiver ============================

VideoReceiver::VideoReceiver() = default;

VideoReceiver::~VideoReceiver() {
    stop();
}

bool VideoReceiver::start(KcpChannel& channel, std::string& error) {
    if (running_.load()) return true;
    channel_ = &channel;
    if (!decoder_.open()) {
        error = "H.264 decoder initialization failed.";
        return false;
    }
    running_ = true;
    thread_ = std::thread(&VideoReceiver::receiveLoop, this);
    std::cout << "[INFO] Video receiver started." << std::endl;
    return true;
}

void VideoReceiver::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    decoder_.flush();
    channel_ = nullptr;
}

void VideoReceiver::handleChunk(const uint8_t* data, size_t size) {
    if (size < streamproto::VIDEO_PACKET_HEADER_SIZE + 1) return;

    streamproto::VideoPacketHeader header;
    std::memcpy(&header, data, streamproto::VIDEO_PACKET_HEADER_SIZE);
    if (header.chunkTotal == 0 || header.chunkTotal > streamproto::VIDEO_MAX_CHUNKS ||
        header.chunkIndex >= header.chunkTotal) {
        ++chunksDropped_;
        return;
    }

    const size_t payloadSize = size - streamproto::VIDEO_PACKET_HEADER_SIZE;
    const uint64_t now = nowMs();

    PartialPacket* partial = nullptr;
    {
        std::lock_guard<std::mutex> lock(partialMutex_);
        expirePartials(now);
        auto& entry = partials_[header.sequence];
        if (entry.total != header.chunkTotal) {
            // New or restarted packet: (re)initialize the assembly buffer.
            entry.total = header.chunkTotal;
            entry.keyframe = header.keyframe;
            entry.lastChunkSize = 0;
            entry.received.assign(header.chunkTotal, 0);
            entry.data.assign(static_cast<size_t>(header.chunkTotal) *
                             streamproto::VIDEO_CHUNK_PAYLOAD, 0);
        }
        entry.lastSeenMs = now;
        partial = &entry;
    }

    if (partial->received[header.chunkIndex]) {
        ++chunksDropped_;  // duplicate chunk
        return;
    }

    const size_t destOffset = static_cast<size_t>(header.chunkIndex) *
                              streamproto::VIDEO_CHUNK_PAYLOAD;
    // Guard against a corrupt chunkTotal producing an out-of-bounds write.
    if (destOffset + payloadSize > partial->data.size()) {
        ++chunksDropped_;
        return;
    }
    std::memcpy(partial->data.data() + destOffset,
                data + streamproto::VIDEO_PACKET_HEADER_SIZE, payloadSize);
    partial->received[header.chunkIndex] = 1;
    if (header.chunkIndex == header.chunkTotal - 1) {
        partial->lastChunkSize = payloadSize;
    }

    const bool complete = std::all_of(partial->received.begin(),
                                      partial->received.end(),
                                      [](uint8_t v) { return v != 0; });
    if (!complete) return;

    // Exact encoded size = all full chunks + the final (possibly short) chunk.
    const size_t encodedSize =
        (static_cast<size_t>(header.chunkTotal - 1) * streamproto::VIDEO_CHUNK_PAYLOAD) +
        partial->lastChunkSize;

    std::vector<uint8_t> encoded;
    int width = 0;
    int height = 0;
    {
        std::lock_guard<std::mutex> lock(partialMutex_);
        encoded.assign(partials_[header.sequence].data.begin(),
                      partials_[header.sequence].data.begin() + encodedSize);
        partials_.erase(header.sequence);
    }

    std::vector<uint8_t> bgra;
    if (decoder_.decodePacket(encoded.data(), encoded.size(), bgra, width, height) &&
        !bgra.empty()) {
        pushDecodedFrame(std::move(bgra), width, height);
        ++framesDecoded_;
    }
}

void VideoReceiver::expirePartials(uint64_t now) {
    // Called with partialMutex_ held. Drop assemblies older than 500ms.
    for (auto it = partials_.begin(); it != partials_.end();) {
        if (now - it->second.lastSeenMs > 500) {
            it = partials_.erase(it);
        } else {
            ++it;
        }
    }
}

void VideoReceiver::pushDecodedFrame(std::vector<uint8_t>&& bgra, int width, int height) {
    std::lock_guard<std::mutex> lock(frameMutex_);
    // Jitter buffer: keep at most 3 frames, drop the oldest.
    if (frameQueue_.size() >= 3) {
        frameQueue_.erase(frameQueue_.begin());
        frameWidths_.erase(frameWidths_.begin());
        frameHeights_.erase(frameHeights_.begin());
    }
    frameQueue_.push_back(std::move(bgra));
    frameWidths_.push_back(width);
    frameHeights_.push_back(height);
}

bool VideoReceiver::getLatestFrame(std::vector<uint8_t>& bgra, int& width, int& height) {
    std::lock_guard<std::mutex> lock(frameMutex_);
    if (frameQueue_.empty()) return false;
    // Render the newest frame; discard older queued frames.
    bgra = std::move(frameQueue_.back());
    width = frameWidths_.back();
    height = frameHeights_.back();
    frameQueue_.clear();
    frameWidths_.clear();
    frameHeights_.clear();
    return true;
}

void VideoReceiver::receiveLoop() {
    std::vector<uint8_t> packet;
    while (running_) {
        if (channel_->recvUnreliable(packet)) {
            handleChunk(packet.data(), packet.size());
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
}
