#pragma once

// stream_protocol.h - Wire formats for live video and input forwarding
// over the KcpChannel unreliable ('V') and reliable ('K') channels.

#include <cstdint>

namespace streamproto {

// ---- Video (unreliable channel) ----
// Each encoded H.264 Annex-B packet is split into chunks small enough to
// fit inside a single UDP datagram together with this header.

constexpr size_t VIDEO_CHUNK_PAYLOAD = 1100;  // bytes of Annex-B data per datagram
constexpr size_t VIDEO_PACKET_HEADER_SIZE = 12;
constexpr size_t VIDEO_MAX_CHUNKS = 256;       // ~281 KB per encoded packet

#pragma pack(push, 1)
struct VideoPacketHeader {
    uint32_t sequence;     // encoder packet sequence number
    uint16_t chunkIndex;   // 0-based chunk index within the packet
    uint16_t chunkTotal;   // total chunks in this packet
    uint8_t  keyframe;     // 1 if the encoded packet is a keyframe (IDR)
    uint8_t  reserved[3];
};
static_assert(sizeof(VideoPacketHeader) == VIDEO_PACKET_HEADER_SIZE,
              "VideoPacketHeader must stay 12 bytes");
#pragma pack(pop)

// ---- Input (reliable channel) ----

enum class InputType : uint8_t {
    MouseMove = 1,
    MouseClick = 2,
    MouseScroll = 3,
    KeyboardKey = 4,
    Disconnect = 5
};

#pragma pack(push, 1)
struct InputPacket {
    uint8_t  type;      // InputType
    uint8_t  button;    // 0=none, 1=left, 2=right, 3=middle (click only)
    uint8_t  state;     // 1=down/pressed, 0=up/released
    int32_t  x;         // absolute host-resolution X (move/click)
    int32_t  y;         // absolute host-resolution Y (move/click)
    int32_t  delta;     // scroll amount (scroll only)
    uint16_t virtualKey;// Windows VK code (keyboard only)
    uint32_t scanCode;  // SDL scancode (keyboard only, informational)
};
static_assert(sizeof(InputPacket) == 21, "InputPacket must stay 21 bytes");
#pragma pack(pop)

} // namespace streamproto
