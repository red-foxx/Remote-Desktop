#include "video_codec.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <memory>
#include <utility>

namespace {
bool writePacket(FILE* output, const AVPacket* packet) {
    return packet->size <= 0 || std::fwrite(packet->data, 1, static_cast<size_t>(packet->size), output) ==
                                      static_cast<size_t>(packet->size);
}

struct FormatCloser {
    void operator()(AVFormatContext* context) const {
        if (context) avformat_close_input(&context);
    }
};
}

VideoEncoderFFmpeg::VideoEncoderFFmpeg()
    : context_(nullptr), softwareFrame_(nullptr), hardwareFrame_(nullptr), packet_(nullptr),
      deviceContext_(nullptr), scaler_(nullptr), output_(nullptr), frameIndex_(0), hardware_(false) {}

VideoEncoderFFmpeg::~VideoEncoderFFmpeg() {
    closeEncoder();
}

bool VideoEncoderFFmpeg::openEncoder(const AVCodec* codec, int width, int height, int fps,
                                     int bitrateKbps, bool hardware) {
    AVCodecContext* candidate = avcodec_alloc_context3(codec);
    if (!candidate) return false;
    candidate->width = width;
    candidate->height = height;
    candidate->time_base = AVRational{1, fps};
    candidate->framerate = AVRational{fps, 1};
    candidate->gop_size = fps;
    candidate->max_b_frames = 0;
    candidate->bit_rate = static_cast<int64_t>(bitrateKbps) * 1000;
    candidate->flags |= AV_CODEC_FLAG_LOW_DELAY;
    candidate->pix_fmt = AV_PIX_FMT_NV12;

    AVBufferRef* device = nullptr;
    AVBufferRef* frames = nullptr;
    AVPixelFormat hardwareFormat = AV_PIX_FMT_NONE;
    if (hardware) {
        for (int index = 0;; ++index) {
            const AVCodecHWConfig* config = avcodec_get_hw_config(codec, index);
            if (!config) break;
            if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_FRAMES_CTX) == 0) continue;
            if (av_hwdevice_ctx_create(&device, config->device_type, nullptr, nullptr, 0) < 0) continue;
            hardwareFormat = config->pix_fmt;
            AVBufferRef* framesRef = av_hwframe_ctx_alloc(device);
            if (!framesRef) {
                av_buffer_unref(&device);
                continue;
            }
            auto* framesContext = reinterpret_cast<AVHWFramesContext*>(framesRef->data);
            framesContext->format = hardwareFormat;
            framesContext->sw_format = AV_PIX_FMT_NV12;
            framesContext->width = width;
            framesContext->height = height;
            framesContext->initial_pool_size = 8;
            if (av_hwframe_ctx_init(framesRef) < 0) {
                av_buffer_unref(&framesRef);
                av_buffer_unref(&device);
                continue;
            }
            frames = framesRef;
            candidate->hw_frames_ctx = av_buffer_ref(frames);
            break;
        }
        if (!frames) {
            avcodec_free_context(&candidate);
            return false;
        }
        candidate->pix_fmt = hardwareFormat;
    }

    AVDictionary* options = nullptr;
    const std::string codecName = codec->name ? codec->name : "";
    if (codecName.find("nvenc") != std::string::npos) {
        av_dict_set(&options, "preset", "p1", 0);
        av_dict_set(&options, "tune", "ull", 0);
        av_dict_set(&options, "rc", "cbr", 0);
        av_dict_set(&options, "zerolatency", "1", 0);
    } else if (codecName.find("qsv") != std::string::npos) {
        av_dict_set(&options, "preset", "veryfast", 0);
        av_dict_set(&options, "async_depth", "1", 0);
        av_dict_set(&options, "low_delay_brc", "1", 0);
        av_dict_set(&options, "look_ahead", "0", 0);
    } else if (codecName.find("amf") != std::string::npos) {
        av_dict_set(&options, "usage", "ultralowlatency", 0);
        av_dict_set(&options, "quality", "speed", 0);
        av_dict_set(&options, "rc", "cbr", 0);
    } else {
        av_dict_set(&options, "preset", "veryfast", 0);
        av_dict_set(&options, "tune", "zerolatency", 0);
        av_dict_set(&options, "rc-lookahead", "0", 0);
        av_dict_set(&options, "sync-lookahead", "0", 0);
    }
    av_dict_set(&options, "bf", "0", 0);
    av_dict_set(&options, "g", std::to_string(fps).c_str(), 0);
    const int openResult = avcodec_open2(candidate, codec, &options);
    av_dict_free(&options);
    av_buffer_unref(&frames);
    if (openResult < 0) {
        av_buffer_unref(&device);
        avcodec_free_context(&candidate);
        return false;
    }

    context_ = candidate;
    deviceContext_ = device;
    hardware_ = hardware;
    encoderName_ = codec->name ? codec->name : "unknown";
    return true;
}

bool VideoEncoderFFmpeg::initEncoder(int width, int height, int fps, int bitrateKbps) {
    if (width <= 0 || height <= 0 || fps <= 0) return false;
    const char* candidates[] = {"h264_nvenc", "h264_qsv", "h264_amf"};
    for (const char* name : candidates) {
        const AVCodec* codec = avcodec_find_encoder_by_name(name);
        if (codec && openEncoder(codec, width, height, fps, bitrateKbps, true)) {
            std::cout << "[INFO] Using hardware H.264 encoder: " << encoderName_ << std::endl;
            break;
        }
    }
    if (!context_) {
        const AVCodec* software = avcodec_find_encoder_by_name("libx264");
        if (!software) software = avcodec_find_encoder(AV_CODEC_ID_H264);
        if (!software || !openEncoder(software, width, height, fps, bitrateKbps, false)) {
            std::cerr << "[ERROR] No usable H.264 encoder found (hardware or libx264)." << std::endl;
            return false;
        }
        std::cerr << "[WARN] No usable H.264 hardware encoder; using " << encoderName_
                  << ". CPU encoding may exceed the latency target." << std::endl;
    }

    softwareFrame_ = av_frame_alloc();
    packet_ = av_packet_alloc();
    if (!softwareFrame_ || !packet_) return false;
    softwareFrame_->format = AV_PIX_FMT_NV12;
    softwareFrame_->width = width;
    softwareFrame_->height = height;
    if (av_frame_get_buffer(softwareFrame_, 32) < 0) return false;
    if (hardware_) {
        hardwareFrame_ = av_frame_alloc();
        if (!hardwareFrame_) return false;
    }
    scaler_ = sws_getContext(width, height, AV_PIX_FMT_BGRA, width, height,
                             AV_PIX_FMT_NV12, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    return scaler_ != nullptr;
}

bool VideoEncoderFFmpeg::open(int width, int height, int fps, FILE* output) {
    if (!output) return false;
    output_ = output;
    return initEncoder(width, height, fps, 5000);
}

bool VideoEncoderFFmpeg::openStream(int width, int height, int fps, int bitrateKbps,
                                    PacketCallback callback) {
    if (!callback) return false;
    packetCallback_ = std::move(callback);
    return initEncoder(width, height, fps, bitrateKbps);
}

bool VideoEncoderFFmpeg::writeAvailablePackets() {
    while (true) {
        const int result = avcodec_receive_packet(context_, packet_);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return true;
        if (result < 0) return false;
        if (output_) {
            if (!writePacket(output_, packet_)) {
                av_packet_unref(packet_);
                return false;
            }
        } else if (packetCallback_) {
            const bool keyframe = (packet_->flags & AV_PKT_FLAG_KEY) != 0;
            packetCallback_(packet_->data, static_cast<size_t>(packet_->size), keyframe);
        }
        av_packet_unref(packet_);
    }
}

bool VideoEncoderFFmpeg::encodeBGRA(const uint8_t* pixels, int stride) {
    if (!context_ || !pixels || stride < context_->width * 4) return false;
    if (av_frame_make_writable(softwareFrame_) < 0) return false;
    const uint8_t* source[] = {pixels};
    const int sourceStride[] = {stride};
    if (sws_scale(scaler_, source, sourceStride, 0, context_->height,
                  softwareFrame_->data, softwareFrame_->linesize) != context_->height) return false;
    softwareFrame_->pts = frameIndex_++;

    AVFrame* submittedFrame = softwareFrame_;
    if (hardware_) {
        if (av_hwframe_get_buffer(context_->hw_frames_ctx, hardwareFrame_, 0) < 0 ||
            av_hwframe_transfer_data(hardwareFrame_, softwareFrame_, 0) < 0) return false;
        hardwareFrame_->pts = softwareFrame_->pts;
        submittedFrame = hardwareFrame_;
    }
    if (avcodec_send_frame(context_, submittedFrame) < 0) return false;
    return writeAvailablePackets();
}

bool VideoEncoderFFmpeg::finish() {
    if (!context_) return false;
    const int result = avcodec_send_frame(context_, nullptr);
    return (result >= 0 || result == AVERROR_EOF) && writeAvailablePackets() && std::fflush(output_) == 0;
}

const std::string& VideoEncoderFFmpeg::encoderName() const {
    return encoderName_;
}

void VideoEncoderFFmpeg::closeEncoder() {
    if (scaler_) { sws_freeContext(scaler_); scaler_ = nullptr; }
    av_frame_free(&softwareFrame_);
    av_frame_free(&hardwareFrame_);
    av_packet_free(&packet_);
    avcodec_free_context(&context_);
    av_buffer_unref(&deviceContext_);
}

// ---------- VideoDecoderStream ----------

VideoDecoderStream::VideoDecoderStream()
    : context_(nullptr), frame_(nullptr), cpuFrame_(nullptr), packet_(nullptr),
      scaler_(nullptr), width_(0), height_(0),
      consecutiveErrors_(0), softwareFallback_(false) {}

VideoDecoderStream::~VideoDecoderStream() {
    flush();
    if (scaler_) sws_freeContext(scaler_);
    av_frame_free(&frame_);
    av_frame_free(&cpuFrame_);
    av_packet_free(&packet_);
    avcodec_free_context(&context_);
}

bool VideoDecoderStream::openDecoderContext(bool softwareOnly) {
    if (!softwareOnly) {
        const char* candidates[] = {"h264_cuvid", "h264_qsv", "h264_amf"};
        for (const char* name : candidates) {
            const AVCodec* codec = avcodec_find_decoder_by_name(name);
            if (!codec || codec->id != AV_CODEC_ID_H264) continue;
            AVCodecContext* candidate = avcodec_alloc_context3(codec);
            if (candidate && avcodec_open2(candidate, codec, nullptr) >= 0) {
                context_ = candidate;
                std::cout << "[INFO] Using hardware H.264 decoder: " << codec->name << "." << std::endl;
                return true;
            }
            avcodec_free_context(&candidate);
        }
    }
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) return false;
    context_ = avcodec_alloc_context3(codec);
    if (!context_ || avcodec_open2(context_, codec, nullptr) < 0) {
        avcodec_free_context(&context_);
        return false;
    }
    std::cout << "[INFO] Using software H.264 decoder: " << codec->name << "." << std::endl;
    return true;
}

bool VideoDecoderStream::open() {
    if (!openDecoderContext(false)) return false;
    frame_ = av_frame_alloc();
    cpuFrame_ = av_frame_alloc();
    packet_ = av_packet_alloc();
    return frame_ && cpuFrame_ && packet_;
}

void VideoDecoderStream::noteDecodeError() {
    ++consecutiveErrors_;
    // Some hardware decoders (e.g. h264_qsv inside VMs) open fine but fail
    // on every frame. After enough errors, switch to the software decoder.
    if (!softwareFallback_ && consecutiveErrors_ >= 30) {
        reopenSoftware();
    }
}

void VideoDecoderStream::reopenSoftware() {
    softwareFallback_ = true;
    consecutiveErrors_ = 0;
    avcodec_free_context(&context_);
    context_ = nullptr;
    if (scaler_) { sws_freeContext(scaler_); scaler_ = nullptr; }
    width_ = 0;
    height_ = 0;
    av_frame_unref(frame_);
    av_frame_unref(cpuFrame_);
    if (openDecoderContext(true)) {
        std::cout << "[WARN] Hardware decoder failed; switched to software decoding."
                  << std::endl;
    }
}

int VideoDecoderStream::receiveFrames(std::vector<uint8_t>& bgra, int& width, int& height) {
    while (true) {
        const int result = avcodec_receive_frame(context_, frame_);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return 0;
        if (result < 0) return -1;

        AVFrame* source = frame_;
        if (frame_->hw_frames_ctx) {
            if (av_hwframe_transfer_data(cpuFrame_, frame_, 0) < 0) {
                av_frame_unref(frame_);
                continue;
            }
            source = cpuFrame_;
        }
        const int w = source->width;
        const int h = source->height;
        if (w <= 0 || h <= 0) {
            av_frame_unref(frame_);
            continue;
        }
        if (!scaler_ || w != width_ || h != height_) {
            if (scaler_) sws_freeContext(scaler_);
            scaler_ = sws_getContext(w, h, static_cast<AVPixelFormat>(source->format),
                                     w, h, AV_PIX_FMT_BGRA, SWS_FAST_BILINEAR,
                                     nullptr, nullptr, nullptr);
            width_ = w;
            height_ = h;
            if (!scaler_) {
                av_frame_unref(frame_);
                return -1;
            }
        }
        bgra.resize(static_cast<size_t>(w) * h * 4);
        uint8_t* dest[] = {bgra.data()};
        int destStride[] = {w * 4};
        if (sws_scale(scaler_, source->data, source->linesize, 0, h,
                      dest, destStride) != h) {
            av_frame_unref(frame_);
            return -1;
        }
        width = w;
        height = h;
        av_frame_unref(frame_);
        return 1;
    }
}

bool VideoDecoderStream::decodePacket(const uint8_t* data, size_t size,
                                      std::vector<uint8_t>& bgra, int& width, int& height) {
    if (!context_ || !data || size == 0) return false;
    av_packet_unref(packet_);
    if (av_new_packet(packet_, static_cast<int>(size)) < 0) return false;
    std::memcpy(packet_->data, data, size);
    const int sendResult = avcodec_send_packet(context_, packet_);
    av_packet_unref(packet_);
    if (sendResult < 0 && sendResult != AVERROR(EAGAIN)) {
        noteDecodeError();
        return false;
    }
    const int recvResult = receiveFrames(bgra, width, height);
    if (recvResult < 0) {
        noteDecodeError();
        return false;
    }
    if (recvResult > 0) consecutiveErrors_ = 0;
    return recvResult > 0;
}

void VideoDecoderStream::flush() {
    if (!context_) return;
    avcodec_send_packet(context_, nullptr);
    std::vector<uint8_t> discard;
    int w = 0, h = 0;
    while (receiveFrames(discard, w, h) > 0) {}
}

VideoDecoderFFmpeg::VideoDecoderFFmpeg() = default;
VideoDecoderFFmpeg::~VideoDecoderFFmpeg() = default;

bool VideoDecoderFFmpeg::writeDecodedFrames(AVFormatContext*, AVCodecContext* decoder,
                                            int, AVFrame* frame, AVPacket* packet,
                                            SwsContext*& scaler, FILE* output,
                                            uint64_t& decodedFrames, int& width, int& height) {
    int result = avcodec_send_packet(decoder, packet);
    if (result < 0 && result != AVERROR(EAGAIN)) return false;
    while (true) {
        result = avcodec_receive_frame(decoder, frame);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return true;
        if (result < 0) return false;
        AVFrame* cpuFrame = frame;
        AVFrame* transferredFrame = nullptr;
        if (frame->hw_frames_ctx) {
            transferredFrame = av_frame_alloc();
            if (!transferredFrame || av_hwframe_transfer_data(transferredFrame, frame, 0) < 0) {
                av_frame_free(&transferredFrame);
                av_frame_unref(frame);
                return false;
            }
            cpuFrame = transferredFrame;
        }
        if (!scaler || width != cpuFrame->width || height != cpuFrame->height) {
            if (scaler) sws_freeContext(scaler);
            width = cpuFrame->width;
            height = cpuFrame->height;
            scaler = sws_getContext(width, height, static_cast<AVPixelFormat>(cpuFrame->format),
                                    width, height, AV_PIX_FMT_BGRA, SWS_FAST_BILINEAR,
                                    nullptr, nullptr, nullptr);
            if (!scaler) {
                av_frame_free(&transferredFrame);
                return false;
            }
        }
        std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4);
        uint8_t* destination[] = {pixels.data()};
        int destinationStride[] = {width * 4};
        if (sws_scale(scaler, cpuFrame->data, cpuFrame->linesize, 0, height,
                      destination, destinationStride) != height ||
            std::fwrite(pixels.data(), 1, pixels.size(), output) != pixels.size()) {
            av_frame_free(&transferredFrame);
            return false;
        }
        ++decodedFrames;
        av_frame_free(&transferredFrame);
        av_frame_unref(frame);
    }
}

bool VideoDecoderFFmpeg::decodeFile(const std::string& inputPath, FILE* rawOutput,
                                    uint64_t& decodedFrames, int& width, int& height) {
    decodedFrames = 0;
    width = 0;
    height = 0;
    AVFormatContext* rawFormat = nullptr;
    if (avformat_open_input(&rawFormat, inputPath.c_str(), nullptr, nullptr) < 0) return false;
    std::unique_ptr<AVFormatContext, FormatCloser> format(rawFormat);
    if (avformat_find_stream_info(format.get(), nullptr) < 0) return false;
    const int streamIndex = av_find_best_stream(format.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (streamIndex < 0) return false;
    const AVCodecParameters* parameters = format->streams[streamIndex]->codecpar;
    const AVCodec* codec = nullptr;
    AVCodecContext* decoder = nullptr;
    const char* hardwareDecoders[] = {"h264_cuvid", "h264_qsv", "h264_amf"};
    for (const char* decoderName : hardwareDecoders) {
        const AVCodec* candidateCodec = avcodec_find_decoder_by_name(decoderName);
        if (!candidateCodec || candidateCodec->id != parameters->codec_id) continue;
        AVCodecContext* candidate = avcodec_alloc_context3(candidateCodec);
        if (candidate && avcodec_parameters_to_context(candidate, parameters) >= 0 &&
            avcodec_open2(candidate, candidateCodec, nullptr) >= 0) {
            codec = candidateCodec;
            decoder = candidate;
            break;
        }
        avcodec_free_context(&candidate);
    }
    if (!decoder) {
        codec = avcodec_find_decoder(parameters->codec_id);
        if (!codec) return false;
        decoder = avcodec_alloc_context3(codec);
        if (!decoder || avcodec_parameters_to_context(decoder, parameters) < 0 ||
            avcodec_open2(decoder, codec, nullptr) < 0) {
            avcodec_free_context(&decoder);
            return false;
        }
    }
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    SwsContext* scaler = nullptr;
    if (!decoder || !packet || !frame) {
        avcodec_free_context(&decoder);
        av_packet_free(&packet);
        av_frame_free(&frame);
        return false;
    }
    std::cout << "[INFO] Decoding H.264 with " << codec->name << "." << std::endl;

    bool ok = true;
    while (av_read_frame(format.get(), packet) >= 0) {
        if (packet->stream_index == streamIndex &&
            !writeDecodedFrames(format.get(), decoder, streamIndex, frame, packet,
                                scaler, rawOutput, decodedFrames, width, height)) {
            ok = false;
            av_packet_unref(packet);
            break;
        }
        av_packet_unref(packet);
    }
    if (ok) {
        ok = writeDecodedFrames(format.get(), decoder, streamIndex, frame, nullptr,
                                scaler, rawOutput, decodedFrames, width, height);
    }
    if (scaler) sws_freeContext(scaler);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    return ok && decodedFrames > 0 && std::fflush(rawOutput) == 0;
}