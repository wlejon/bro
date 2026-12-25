#include "video/hw/hardware_decoder.h"

#include "video/device_decoder.h"

#include "util/log.h"
#include "video/hw/stream.h"

#include <cstddef>
#include <cstring>
#include <deque>

namespace bro::video::hw {
namespace {

// Of what came since the last key frame, how much is kept for the software to
// begin with. Past it, a stream the GPU gives up goes on at its next key frame.
constexpr size_t kMostKept = size_t(64) << 20;

// A frame whose planes are its own.
VideoFrame owned(const VideoFrame& from) {
    VideoFrame to = from;
    const size_t b = size_t(from.colour.bytes()), w = size_t(from.width) * b, h = from.height;
    const size_t cw = size_t((from.width + 1) / 2) * b, ch = (from.height + 1) / 2;
    to.storage = std::make_shared<std::vector<uint8_t>>(w * h + cw * ch * 2);
    uint8_t* at = to.storage->data();
    const auto plane = [&](const uint8_t* rows, int stride, size_t wide, size_t high) {
        const uint8_t* const start = at;
        for (size_t y = 0; y < high; ++y, at += wide) std::memcpy(at, rows + ptrdiff_t(y) * stride, wide);
        return start;
    };
    to.y = plane(from.y, from.strideY, w, h);
    to.u = plane(from.u, from.strideU, cw, ch);
    to.v = plane(from.v, from.strideV, cw, ch);
    to.strideY = int(w);
    to.strideU = to.strideV = int(cw);
    return to;
}

class HardwareDecoder final : public VideoDecoder {
public:
    HardwareDecoder(std::unique_ptr<Stream> stream, std::function<std::unique_ptr<VideoDecoder>()> software)
        : stream_(std::move(stream)), makeSoftware_(std::move(software)) {}

    bool decode(const MediaPacket& packet) override {
        if (software_) return bySoftware(packet);
        if (!packet.data || packet.data->empty()) return true;
        if (packet.keyframe) {
            kept_.clear();
            keptBytes_ = 0;
            whole_ = true;
            handed_ = -int64_t(stream_->showing.size());
        }
        if (whole_ && keptBytes_ + packet.data->size() > kMostKept) {
            kept_.clear();
            whole_ = false;
        }
        if (whole_) {
            kept_.push_back(packet);
            keptBytes_ += packet.data->size();
        }
        const size_t before = stream_->showing.size();
        if (stream_->decode(*packet.data, packet.pts)) return true;
        stream_->showing.resize(before);   // of a packet that failed, nothing: the software has it whole
        return toSoftware();
    }

    bool nextFrame(VideoFrame& out) override {
        while (stream_ && !stream_->showing.empty()) {
            const ShownPicture shown = std::move(stream_->showing.front());
            stream_->showing.pop_front();
            ++handed_;
            if (give(shown, out)) return true;
        }
        if (!software_) return false;
        stream_.reset();
        if (!made_.empty()) {
            out = std::move(made_.front());
            made_.pop_front();
            return true;
        }
        while (software_->nextFrame(out)) {
            if (skip_ <= 0) return true;
            --skip_;
        }
        return false;
    }

    void flush() override {
        if (stream_) stream_->flush();
        if (software_) {
            stream_.reset();
            software_->flush();
        }
        made_.clear();
        kept_.clear();
        keptBytes_ = 0;
        whole_ = true;
        awaitsKey_ = false;
        handed_ = skip_ = 0;
    }

    void drain() override {
        if (software_) software_->drain();
    }

    bool needsKeyframe() const override {
        return awaitsKey_ || (software_ ? software_->needsKeyframe() : stream_->needsKeyframe());
    }

    void keepOnDevice(bool keep) override { onDevice_ = keep; }

private:
    bool give(const ShownPicture& shown, VideoFrame& out) {
        const render::DevicePlanes& p = *shown.picture;
        out = {};
        out.width = uint32_t(p.width());
        out.height = uint32_t(p.height());
        out.pts = shown.pts;
        out.colour = p.colour();
        if (onDevice_) {
            out.device = shown.picture;
            return true;
        }
        out.storage = std::make_shared<std::vector<uint8_t>>(p.read());
        if (out.storage->empty()) return false;
        const size_t b = size_t(out.colour.bytes()), cw = (size_t(out.width) + 1) / 2, ch = (size_t(out.height) + 1) / 2;
        out.y = out.storage->data();
        out.u = out.y + size_t(out.width) * out.height * b;
        out.v = out.u + cw * ch * b;
        out.strideY = int(out.width * b);
        out.strideU = out.strideV = int(cw * b);
        return true;
    }

    bool bySoftware(const MediaPacket& packet) {
        if (awaitsKey_ && !packet.keyframe) return true;
        awaitsKey_ = false;
        return software_->decode(packet);
    }

    // What the GPU has made is still handed out; the software makes it again,
    // from the key frame on, and those pictures are passed over.
    bool toSoftware() {
        software_ = makeSoftware_();
        if (!software_) return false;
        LOG_INFO("video: decoded on the CPU from here on");
        skip_ = handed_ + int64_t(stream_->showing.size());
        std::vector<MediaPacket> packets = std::move(kept_);
        kept_.clear();
        keptBytes_ = 0;
        if (!whole_) {
            awaitsKey_ = true;
            skip_ = 0;
            return true;
        }
        bool ok = true;
        for (size_t i = 0; i < packets.size(); ++i) {
            ok = software_->decode(packets[i]);
            if (i + 1 == packets.size()) break;
            for (VideoFrame f; software_->nextFrame(f);) {
                if (skip_ > 0) --skip_;
                else made_.push_back(owned(f));
            }
        }
        return ok || !made_.empty() || !stream_->showing.empty();
    }

    std::unique_ptr<Stream> stream_;
    std::function<std::unique_ptr<VideoDecoder>()> makeSoftware_;
    std::unique_ptr<VideoDecoder> software_;
    bool onDevice_ = false;

    std::vector<MediaPacket> kept_;   // since the last key frame, it the first
    size_t keptBytes_ = 0;
    bool whole_ = true;               // all of them are
    int64_t handed_ = 0;              // pictures of those packets handed out

    std::deque<VideoFrame> made_;     // by the software while it caught up
    int64_t skip_ = 0;                // of its pictures, those already handed out
    bool awaitsKey_ = false;
};

} // namespace

std::unique_ptr<VideoDecoder> createHardwareDecoder(Codec codec, std::span<const uint8_t> configuration, const PictureColour& container,
                                                    std::function<std::unique_ptr<VideoDecoder>()> software) {
    const Device device = deviceFor(codec);
    if (!device.vulkan) return nullptr;
    std::unique_ptr<Stream> stream = codec == Codec::AV1 ? createAv1Stream(device, configuration, container) : createVp9Stream(device, container);
    if (!stream) return nullptr;
    return whileDeviceLives(std::make_unique<HardwareDecoder>(std::move(stream), std::move(software)));
}

} // namespace bro::video::hw
