#include "video/device_decoder.h"

#include <mutex>
#include <unordered_set>
#include <utility>

namespace bro::video {
namespace {

class DeviceDecoder;

// Taken before a decoder's own lock, never while holding one.
std::mutex g_mutex;

std::unordered_set<DeviceDecoder*>& live() {
    // Never destroyed: a decoder may be held until the process ends.
    static auto& decoders = *new std::unordered_set<DeviceDecoder*>;
    return decoders;
}

class DeviceDecoder final : public VideoDecoder {
public:
    explicit DeviceDecoder(std::unique_ptr<VideoDecoder> decoder) : decoder_(std::move(decoder)) {
        std::lock_guard lock(g_mutex);
        live().insert(this);
    }
    ~DeviceDecoder() override {
        std::lock_guard lock(g_mutex);
        live().erase(this);
    }

    void release() {
        std::lock_guard lock(mutex_);
        decoder_.reset();
    }

    bool decode(const MediaPacket& packet) override {
        std::lock_guard lock(mutex_);
        return decoder_ && decoder_->decode(packet);
    }
    bool nextFrame(VideoFrame& out) override {
        std::lock_guard lock(mutex_);
        return decoder_ && decoder_->nextFrame(out);
    }
    void flush() override {
        std::lock_guard lock(mutex_);
        if (decoder_) decoder_->flush();
    }
    void drain() override {
        std::lock_guard lock(mutex_);
        if (decoder_) decoder_->drain();
    }
    bool needsKeyframe() const override {
        std::lock_guard lock(mutex_);
        return decoder_ && decoder_->needsKeyframe();
    }
    void keepOnDevice(bool keep) override {
        std::lock_guard lock(mutex_);
        if (decoder_) decoder_->keepOnDevice(keep);
    }

private:
    mutable std::mutex mutex_;
    std::unique_ptr<VideoDecoder> decoder_;
};

} // namespace

std::unique_ptr<VideoDecoder> whileDeviceLives(std::unique_ptr<VideoDecoder> decoder) {
    if (!decoder) return nullptr;
    return std::make_unique<DeviceDecoder>(std::move(decoder));
}

void releaseDeviceDecoders() {
    std::lock_guard lock(g_mutex);
    for (DeviceDecoder* d : live()) d->release();
}

} // namespace bro::video
