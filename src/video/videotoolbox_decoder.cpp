// VideoToolbox decoding. A CodecStream reads the headers and says which picture
// is shown when; the session is given each picture's slices, and keeps what
// pictures are made from itself.

#include "video/videotoolbox_decoder.h"

#include "video/packet_units.h"

#include "util/log.h"

#include <VideoToolbox/VideoToolbox.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <utility>

namespace bro::video {
namespace {

template <class T>
class Cf {
public:
    Cf() = default;
    explicit Cf(T ref) : ref_(ref) {}
    Cf(Cf&& o) noexcept : ref_(std::exchange(o.ref_, nullptr)) {}
    Cf& operator=(Cf&& o) noexcept {
        std::swap(ref_, o.ref_);
        return *this;
    }
    ~Cf() {
        if (ref_) CFRelease(ref_);
    }
    T get() const { return ref_; }
    T* out() { return &ref_; }
    explicit operator bool() const { return ref_ != nullptr; }

private:
    T ref_ = nullptr;
};

class VideoToolboxDecoder final : public VideoDecoder, PictureSink {
public:
    VideoToolboxDecoder(Codec codec, const PictureColour& container) : codec_(codec), container_(container) {
        stream_ = codec == Codec::H264 ? createH264Stream(*this) : createH265Stream(*this);
    }
    ~VideoToolboxDecoder() override { endSession(); }

    bool init(std::span<const uint8_t> configuration) { return units_.configure(codec_, configuration, *stream_); }

    bool decode(const MediaPacket& packet) override {
        // (A picture nothing can be made of is passed over, as after a jump.)
        return !packet.data || units_.feed(packet, *stream_) || !failed_;
    }

    bool nextFrame(VideoFrame& out) override {
        while (!showing_.empty()) {
            Picture p;
            {
                std::unique_lock lock(mutex_);
                const auto it = made_.find(showing_.front());
                came_.wait(lock, [&] { return it->second.done; });
                p = std::move(it->second);
                made_.erase(it);
            }
            showing_.pop_front();
            if (p.image && hand(p, out)) return true;
        }
        return false;
    }

    void flush() override {
        stream_->reset();
        for (const uint64_t id : showing_) drop(id);
        showing_.clear();
        failed_ = false;
    }
    void drain() override { stream_->drain(); }
    bool needsKeyframe() const override { return stream_->needsKeyframe(); }

private:
    struct Picture {
        Cf<CVPixelBufferRef> image;   // none: it could not be decoded
        bool done = false, dropped = false;
        TimeNs pts = 0;
        int cropX = 0, cropY = 0, width = 0, height = 0, depth = 8;
        PictureColour colour;
    };

    // --- PictureSink ---

    bool begin(const SequenceInfo& info) override {
        endSession();
        info_ = info;
        failed_ = info.bitDepth != 8 && info.bitDepth != 10;
        if (failed_) LOG_WARN("video: VideoToolbox does not decode %d bits", info.bitDepth);
        return !failed_;
    }

    bool parameters(const ParameterSets& sets) override {
        // A session that has begun is told of the change with the next picture:
        // another one would not have the pictures that is made from.
        for (const std::span<const uint8_t> s : sets.units)
            if (session_ && std::none_of(sets_.begin(), sets_.end(), [&](const auto& had) { return std::ranges::equal(had, s); })) addUnit(news_, s);
        sets_.clear();
        for (const std::span<const uint8_t> s : sets.units) sets_.emplace_back(s.begin(), s.end());
        return session_ || beginSession();
    }

    static void addUnit(std::vector<uint8_t>& to, std::span<const uint8_t> unit) {
        const size_t n = unit.size();
        to.insert(to.end(), {uint8_t(n >> 24), uint8_t(n >> 16), uint8_t(n >> 8), uint8_t(n)});
        to.insert(to.end(), unit.begin(), unit.end());
    }

    bool decode(const CodedPicture& picture, uint64_t id) override {
        // After an error a session may decode nothing more, whatever it is given.
        if (picture.references.empty() && broken_.exchange(false)) {
            endSession();
            beginSession();
        }
        if (!session_) return false;
        std::vector<uint8_t> bytes = std::exchange(news_, {});
        bytes.reserve(bytes.size() + picture.bytes.size() + 64);
        eachNalAnnexB(picture.bytes, [&](std::span<const uint8_t> unit) { addUnit(bytes, unit); });
        Cf<CMBlockBufferRef> block;
        OSStatus r = CMBlockBufferCreateWithMemoryBlock(nullptr, nullptr, bytes.size(), nullptr, nullptr, 0, bytes.size(),
                                                        kCMBlockBufferAssureMemoryNowFlag, block.out());
        if (r == noErr) r = CMBlockBufferReplaceDataBytes(bytes.data(), block.get(), 0, bytes.size());
        Cf<CMSampleBufferRef> sample;
        const size_t size = bytes.size();
        if (r == noErr) r = CMSampleBufferCreateReady(nullptr, block.get(), format_.get(), 1, 0, nullptr, 1, &size, sample.out());
        if (r != noErr) return refuse("a picture could not be given to the decoder", r);
        {
            const std::lock_guard lock(mutex_);
            Picture& p = made_[id];
            p.pts = picture.pts;
            p.cropX = info_.cropX;
            p.cropY = info_.cropY;
            p.width = info_.width;
            p.height = info_.height;
            p.depth = info_.bitDepth;
            p.colour = info_.colour;
        }
        r = VTDecompressionSessionDecodeFrame(session_, sample.get(), kVTDecodeFrame_EnableAsynchronousDecompression,
                                              reinterpret_cast<void*>(uintptr_t(id)), nullptr);
        if (r == noErr) return true;
        {
            const std::lock_guard lock(mutex_);
            made_.erase(id);
        }
        return refuse("a picture could not be decoded", r);
    }

    void show(uint64_t id) override { showing_.push_back(id); }
    void drop(uint64_t id) override {
        const std::lock_guard lock(mutex_);
        const auto it = made_.find(id);
        if (it == made_.end()) return;
        if (it->second.done) made_.erase(it);
        else it->second.dropped = true;
    }

    bool refuse(const char* what, OSStatus r) {
        LOG_WARN("video: %s (VideoToolbox: %d)", what, int(r));
        failed_ = true;
        return false;
    }

    // --- The session ---

    bool beginSession() {
        std::vector<const uint8_t*> at;
        std::vector<size_t> sizes;
        for (const std::vector<uint8_t>& s : sets_) {
            at.push_back(s.data());
            sizes.push_back(s.size());
        }
        Cf<CMVideoFormatDescriptionRef> format;
        OSStatus r = codec_ == Codec::H264
                         ? CMVideoFormatDescriptionCreateFromH264ParameterSets(nullptr, at.size(), at.data(), sizes.data(), 4, format.out())
                         : CMVideoFormatDescriptionCreateFromHEVCParameterSets(nullptr, at.size(), at.data(), sizes.data(), 4, nullptr, format.out());
        if (r != noErr) return refuse("the stream's parameters were refused", r);
        format_ = std::move(format);

        const bool deep = info_.bitDepth > 8, full = info_.colour.fullRange;   // (Another range, and it would convert.)
        const int32_t kind = deep ? (full ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange)
                                  : (full ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
        const Cf<CFNumberRef> number(CFNumberCreate(nullptr, kCFNumberSInt32Type, &kind));
        const void* keys[] = {kCVPixelBufferPixelFormatTypeKey};
        const void* values[] = {number.get()};
        const Cf<CFDictionaryRef> wanted(
            CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
        const VTDecompressionOutputCallbackRecord callback{&VideoToolboxDecoder::decoded, this};
        r = VTDecompressionSessionCreate(nullptr, format_.get(), nullptr, wanted.get(), &callback, &session_);
        if (r == noErr) return true;
        session_ = nullptr;
        return refuse("this Mac does not decode a stream of this kind", r);
    }

    void endSession() {
        news_.clear();
        if (!session_) return;
        VTDecompressionSessionWaitForAsynchronousFrames(session_);
        VTDecompressionSessionInvalidate(session_);
        CFRelease(session_);
        session_ = nullptr;
    }

    // On a thread of VideoToolbox's.
    static void decoded(void* self, void* id, OSStatus status, VTDecodeInfoFlags, CVImageBufferRef image, CMTime, CMTime) {
        auto& d = *static_cast<VideoToolboxDecoder*>(self);
        if (status != noErr) d.broken_ = true;
        const std::lock_guard lock(d.mutex_);
        if (status != noErr && !std::exchange(d.saidError_, true)) LOG_WARN("video: a picture was not decoded (VideoToolbox: %d)", int(status));
        const auto it = d.made_.find(uint64_t(reinterpret_cast<uintptr_t>(id)));
        if (it == d.made_.end()) return;
        if (it->second.dropped) {
            d.made_.erase(it);
            return;
        }
        if (status == noErr && image) it->second.image = Cf<CVPixelBufferRef>(CVPixelBufferRetain(image));
        it->second.done = true;
        d.came_.notify_all();
    }

    bool hand(const Picture& p, VideoFrame& out) {
        CVPixelBufferRef const image = p.image.get();
        // It is said to be the part that is shown, but begins where the coded
        // picture does, of which the rest is there beside it.
        size_t left = 0, right = 0, above = 0, below = 0;
        CVPixelBufferGetExtendedPixels(image, &left, &right, &above, &below);
        const size_t w = CVPixelBufferGetWidth(image), h = CVPixelBufferGetHeight(image);
        const size_t cropX = size_t(p.cropX), cropY = size_t(p.cropY), width = size_t(p.width), height = size_t(p.height);
        if (w < width || h < height) return false;
        const bool whole = cropX >= left && cropY >= above && cropX + width <= left + w + right && cropY + height <= above + h + below;
        const size_t x = whole ? cropX - left : 0, y = whole ? cropY - above : 0;
        if (CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return false;
        out.colour = yuvColourOf(p.colour, container_, p.width, p.height, p.depth);
        const size_t b = size_t(out.colour.bytes());
        SemiPlanar in;
        in.lumaStride = CVPixelBufferGetBytesPerRowOfPlane(image, 0);
        in.chromaStride = CVPixelBufferGetBytesPerRowOfPlane(image, 1);
        in.luma = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(image, 0)) + y * in.lumaStride + x * b;
        in.chroma = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(image, 1)) + y / 2 * in.chromaStride + x / 2 * 2 * b;
        in.width = p.width;
        in.height = p.height;
        toI420(in, planes_, out);
        out.pts = p.pts;
        CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
        return true;
    }

    const Codec codec_;
    const PictureColour container_;
    std::unique_ptr<CodecStream> stream_;
    PacketUnits units_;
    SequenceInfo info_;
    std::vector<std::vector<uint8_t>> sets_;   // the parameter sets there are
    std::vector<uint8_t> news_;                // those the session has not been told of
    Cf<CMVideoFormatDescriptionRef> format_;
    VTDecompressionSessionRef session_ = nullptr;
    bool failed_ = false;
    std::atomic<bool> broken_{false};
    std::deque<uint64_t> showing_;
    std::vector<uint8_t> planes_;

    std::mutex mutex_;
    std::condition_variable came_;
    bool saidError_ = false;
    std::map<uint64_t, Picture> made_;   // given to the session, and neither handed out nor dropped
};

} // namespace

std::unique_ptr<VideoDecoder> createVideoToolboxDecoder(Codec codec, std::span<const uint8_t> configuration, const PictureColour& container) {
    if (codec != Codec::H264 && codec != Codec::H265) return nullptr;
    auto decoder = std::make_unique<VideoToolboxDecoder>(codec, container);
    if (!decoder->init(configuration)) return nullptr;
    return decoder;
}

} // namespace bro::video
