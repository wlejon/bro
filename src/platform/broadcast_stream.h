#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace bro::platform {

struct BroadcastConfig {
    std::string name = "bro-vtuber";
    int width = 1280;
    int height = 720;
    int fps = 60;
    bool alpha = true; // RGBA premultiplied alpha when true
};

struct BroadcastStats {
    std::string backend;      // "pipewire" | "spout" | "syphon" | "virtual"
    std::string streamName;
    bool active = false;
    bool connected = false;   // true when an external consumer (e.g. OBS) is streaming
    uint32_t nodeId = 0;      // PipeWire node id when available
    uint64_t framesPublished = 0;
    uint64_t framesDropped = 0;
    int width = 0;
    int height = 0;
};

/// Cross-platform outbound video stream publisher for OBS / streaming tools.
/// On Linux with PipeWire, creates a real PipeWire Video/Source node carrying
/// SPA_VIDEO_FORMAT_RGBA (alpha-capable) frames discoverable by OBS Studio.
/// When no compositor/daemon is present (e.g. headless CI), runs cleanly in
/// virtual loopback stats mode.
class BroadcastStream {
public:
    BroadcastStream();
    ~BroadcastStream();

    BroadcastStream(const BroadcastStream&) = delete;
    BroadcastStream& operator=(const BroadcastStream&) = delete;

    static const char* backendName();
    static bool nativeAvailable();

    bool start(const BroadcastConfig& cfg, std::string* errOut = nullptr);
    void stop();
    bool isActive() const;

    /// Publishes one tightly-packed RGBA8 frame (width * height * 4 bytes).
    bool pushFrame(const uint8_t* rgba, int width, int height);

    BroadcastStats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace bro::platform
