#pragma once

// common.h - Shared Protocol & Data Structures
// This file defines the communication protocol between Host and Client.
// Both machines must use the same packet structure to understand each other.

#include <cstdint>      // For uint8_t, uint32_t, etc.
#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>       // For std::string
#include <array>        // For std::array

// CONSTANTS - Configuration Values

constexpr int DEFAULT_PORT = 55555;          // Default TCP port for communication
constexpr int PIN_LENGTH = 6;                // Length of cloud-issued session code
constexpr int ID_LENGTH = 4;                 // Length of session ID
constexpr size_t MAX_PAYLOAD_SIZE = 32ULL * 1024 * 1024;  // 32 MiB; enough for common 4K RGB frames
constexpr int SCREEN_FPS = 15;               // Target frames per second
constexpr int FRAME_INTERVAL_MS = 1000 / SCREEN_FPS;  // Delay between frames

// Default screen dimensions (will be detected dynamically at runtime)
constexpr int DEFAULT_SCREEN_WIDTH = 1920;
constexpr int DEFAULT_SCREEN_HEIGHT = 1080;

// ENUMS - Packet Types

/**
 * @brief Defines all types of packets that can be sent between Host and Client
 * 
 * Each packet starts with a type field so the receiver knows how to interpret
 * the payload data.
 */
enum class PacketType : uint32_t {
    // Authentication packets
    AUTH_REQUEST = 1,        // Client sends PIN to Host for verification
    AUTH_RESPONSE,           // Host accepts or rejects the PIN
    
    // Screen data packets
    SCREEN_FRAME,            // Raw pixel data from Host to Client
    
    // Input control packets (Client to Host)
    MOUSE_MOVE,              // Mouse position update
    MOUSE_CLICK,             // Mouse button press/release
    MOUSE_SCROLL,            // Mouse wheel scroll
    KEYBOARD_KEY,            // Keyboard key press/release
    
    // Session control
    DISCONNECT,              // End the session
    HEARTBEAT                // Keep connection alive
};

/**
 * @brief Authentication response status
 */
enum class AuthStatus : uint32_t {
    ACCEPTED = 1,            // PIN correct, connection allowed
    REJECTED                 // PIN incorrect, connection denied
};

/**
 * @brief Mouse button types
 */
enum class MouseButton : uint32_t {
    LEFT = 1,
    RIGHT,
    MIDDLE
};

// STRUCTURES - Data Packets

/**
 * @brief Base packet header - present in every packet
 * 
 * This header is sent first, followed by the payload data.
 * The receiver reads the header to know:
 * - What type of packet it is
 * - How many bytes of payload to expect
 */
struct PacketHeader {
    uint32_t type;           // PacketType enum value
    uint32_t payload_size;   // Size of payload in bytes
    
    PacketHeader() : type(0), payload_size(0) {}
    PacketHeader(PacketType t, uint32_t size) 
        : type(static_cast<uint32_t>(t)), payload_size(size) {}
};

/**
 * @brief Authentication request packet (Client -> Host)
 */
struct AuthRequestPayload {
    char pin[PIN_LENGTH + 1];  // +1 for null terminator
    
    AuthRequestPayload() {
        std::fill(std::begin(pin), std::end(pin), '\0');
    }
};

/**
 * @brief Authentication response packet (Host -> Client)
 */
struct AuthResponsePayload {
    uint32_t status;  // AuthStatus enum value
    
    AuthResponsePayload() : status(0) {}
    AuthResponsePayload(AuthStatus s) : status(static_cast<uint32_t>(s)) {}
};

/**
 * @brief Screen frame metadata (sent before pixel data)
 */
struct ScreenFrameHeader {
    uint32_t width;
    uint32_t height;
    uint32_t bytes_per_pixel;  // Usually 3 (RGB) or 4 (RGBA)
    
    ScreenFrameHeader() : width(0), height(0), bytes_per_pixel(3) {}
    ScreenFrameHeader(uint32_t w, uint32_t h, uint32_t bpp = 3)
        : width(w), height(h), bytes_per_pixel(bpp) {}
};

/**
 * @brief Mouse move event (Client -> Host)
 */
struct MouseMovePayload {
    int32_t x;  // X coordinate (absolute position)
    int32_t y;  // Y coordinate (absolute position)
    
    MouseMovePayload() : x(0), y(0) {}
    MouseMovePayload(int32_t x_pos, int32_t y_pos) : x(x_pos), y(y_pos) {}
};

/**
 * @brief Mouse click event (Client -> Host)
 */
struct MouseClickPayload {
    uint32_t button;  // MouseButton enum value
    uint32_t is_down; // 1 = pressed, 0 = released
    int32_t x;        // X coordinate at click time
    int32_t y;        // Y coordinate at click time
    
    MouseClickPayload() : button(0), is_down(0), x(0), y(0) {}
    MouseClickPayload(MouseButton btn, bool down, int32_t x_pos, int32_t y_pos)
        : button(static_cast<uint32_t>(btn)), is_down(down ? 1 : 0), x(x_pos), y(y_pos) {}
};

/**
 * @brief Mouse scroll event (Client -> Host)
 */
struct MouseScrollPayload {
    int32_t delta;  // Scroll amount (positive = up, negative = down)
    
    MouseScrollPayload() : delta(0) {}
    MouseScrollPayload(int32_t d) : delta(d) {}
};

/**
 * @brief Keyboard key event (Client -> Host)
 */
struct KeyboardKeyPayload {
    uint16_t virtual_key;  // Virtual key code (Windows VK_* codes)
    uint32_t is_down;      // 1 = pressed, 0 = released
    uint32_t scan_code;    // Hardware scan code (optional)
    
    KeyboardKeyPayload() : virtual_key(0), is_down(0), scan_code(0) {}
    KeyboardKeyPayload(uint16_t vk, bool down, uint32_t sc = 0)
        : virtual_key(vk), is_down(down ? 1 : 0), scan_code(sc) {}
};

// UTILITY FUNCTIONS

/**
 * @brief Get string name of packet type (for debugging/logging)
 */
inline const char* getPacketTypeName(PacketType type) {
    switch (type) {
        case PacketType::AUTH_REQUEST:  return "AUTH_REQUEST";
        case PacketType::AUTH_RESPONSE: return "AUTH_RESPONSE";
        case PacketType::SCREEN_FRAME:  return "SCREEN_FRAME";
        case PacketType::MOUSE_MOVE:    return "MOUSE_MOVE";
        case PacketType::MOUSE_CLICK:   return "MOUSE_CLICK";
        case PacketType::MOUSE_SCROLL:  return "MOUSE_SCROLL";
        case PacketType::KEYBOARD_KEY:  return "KEYBOARD_KEY";
        case PacketType::DISCONNECT:    return "DISCONNECT";
        case PacketType::HEARTBEAT:     return "HEARTBEAT";
        default:                        return "UNKNOWN";
    }
}

/**
 * @brief Calculate total packet size (header + payload)
 */
inline size_t calculatePacketSize(uint32_t payload_size) {
    return sizeof(PacketHeader) + payload_size;
}

// PLATFORM DETECTION

#ifdef _WIN32
    #define PLATFORM_WINDOWS 1
    #define PLATFORM_LINUX 0
#elif defined(__linux__)
    #define PLATFORM_WINDOWS 0
    #define PLATFORM_LINUX 1
#else
    #error "Unsupported platform! This code only supports Windows and Linux."
#endif
