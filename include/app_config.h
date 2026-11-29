#pragma once

// app_config.h - config.json persistence for signaling URL and stream settings.

#include <string>

struct AppConfig {
    std::string apiUrl;       // e.g. https://your-service.onrender.com
    int bitrateKbps = 5000;   // H.264 target bitrate
    int fps = 60;             // capture/encode target frame rate
};

// Loads config.json; falls back to legacy config.txt apiUrl, then prompts
// handled by the caller when apiUrl is still empty.
bool loadAppConfig(AppConfig& config);
bool saveAppConfig(const AppConfig& config);
