#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace bro::platform {

struct CameraDeviceInfo {
    uint32_t id = 0;
    std::string name;
    std::string position; // "front" | "back" | "unknown"
};

struct CameraConfig {
    bool live = true;        // false = virtual/dataset feed mode (no OS webcam required)
    uint32_t deviceId = 0;   // 0 = system default
    int width = 640;
    int height = 480;
    int fps = 30;
};

struct CameraFrame {
    uint64_t index = 0;
    int width = 0;
    int height = 0;
    double timestampMs = 0.0;
    std::vector<uint8_t> rgba; // RGBA8 tightly packed (width * height * 4)
};

struct CameraStats {
    uint64_t framesDelivered = 0;
    uint64_t framesDropped = 0;
    int width = 0;
    int height = 0;
    bool live = false;
    bool active = false;
    std::string deviceName;
};

class CameraCapture {
public:
    CameraCapture();
    ~CameraCapture();

    CameraCapture(const CameraCapture&) = delete;
    CameraCapture& operator=(const CameraCapture&) = delete;

    static std::vector<CameraDeviceInfo> enumerateDevices();
    static bool available();

    bool start(const CameraConfig& cfg, std::string* errOut = nullptr);
    void stop();
    bool isActive() const { return active_; }

    /// Polls hardware camera if live. Returns true if a new frame was captured.
    bool poll();

    /// Injects an RGBA8 frame (used in `live: false` open-dataset replay mode).
    bool feed(const uint8_t* rgba, int width, int height, double timestampMs = 0.0);

    bool hasFrame() const { return hasFrame_; }
    const CameraFrame& latestFrame() const { return latest_; }
    uint64_t latestFrameIndex() const { return latest_.index; }
    CameraStats stats() const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
    bool active_ = false;
    bool live_ = false;
    bool hasFrame_ = false;
    uint64_t nextIndex_ = 0;
    uint64_t dropped_ = 0;
    std::string deviceName_;
    CameraFrame latest_;
};

} // namespace bro::platform
