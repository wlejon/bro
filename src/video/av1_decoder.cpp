// AV1 by dav1d, on the CPU's threads.

#include "video/video_decoder.h"

#include <algorithm>
#include <cerrno>
#include <deque>
#include <thread>

#include <dav1d/dav1d.h>

#include "util/log.h"

namespace bro::video {
namespace {

class Av1Decoder final : public VideoDecoder {
public:
    explicit Av1Decoder(const PictureColour& container, bool lowLatency = false)
        : container_(container), lowLatency_(lowLatency) {}

    ~Av1Decoder() override {
        drop();
        if (ctx_) dav1d_close(&ctx_);
    }

    bool open() {
        Dav1dSettings s;
        dav1d_default_settings(&s);
        s.n_threads = static_cast<int>(std::clamp(std::thread::hardware_concurrency(), 1u, 16u));
        if (lowLatency_) {
            // Each picture comes out of the call that brought it.
            s.max_frame_delay = 1;
            s.n_threads = std::min(s.n_threads, 4);
        }
        s.all_layers = 0;
        s.logger.callback = nullptr;
        return dav1d_open(&ctx_, &s) == 0;
    }

    bool decode(const MediaPacket& pkt) override {
        if (!pkt.data || pkt.data->empty()) return true;
        Dav1dData data{};
        uint8_t* to = dav1d_data_create(&data, pkt.data->size());
        if (!to) return false;
        std::copy(pkt.data->begin(), pkt.data->end(), to);
        data.m.timestamp = pkt.pts;
        draining_ = false;
        for (int tries = 0; data.sz > 0; ++tries) {
            const int res = dav1d_send_data(ctx_, &data);
            if (res == 0) continue;
            // It is full: asking for a picture moves it on, one to be had yet or not.
            if (res == DAV1D_ERR(EAGAIN) && tries < 1000) {
                take();
                continue;
            }
            dav1d_data_unref(&data);
            needsKey_ = true;
            return false;
        }
        // Asked once a packet and no more: asked again with nothing sent
        // between, dav1d takes the stream to be over and waits for every
        // picture it has begun, which leaves its frame threads idle.
        take();
        return true;
    }

    bool nextFrame(VideoFrame& out) override {
        if (shown_.p.w) dav1d_picture_unref(&shown_);
        while (ready_.empty() && draining_ && take()) {}
        if (ready_.empty()) return false;
        shown_ = ready_.front();
        ready_.pop_front();

        out.width = static_cast<uint32_t>(shown_.p.w);
        out.height = static_cast<uint32_t>(shown_.p.h);
        out.pts = shown_.m.timestamp;
        out.y = static_cast<const uint8_t*>(shown_.data[0]);
        out.strideY = static_cast<int>(shown_.stride[0]);
        const PlanarChroma chroma{static_cast<const uint8_t*>(shown_.data[1]), static_cast<const uint8_t*>(shown_.data[2]),
                                  static_cast<int>(shown_.stride[1]), shown_.p.layout != DAV1D_PIXEL_LAYOUT_I444,
                                  shown_.p.layout == DAV1D_PIXEL_LAYOUT_I420 || shown_.p.layout == DAV1D_PIXEL_LAYOUT_I400};
        setChroma420(out, chroma, shown_.p.bpc, chroma_);
        const Dav1dSequenceHeader& seq = *shown_.seq_hdr;
        PictureColour said;
        said.primaries = static_cast<uint8_t>(seq.pri);
        said.transfer = static_cast<uint8_t>(seq.trc);
        said.matrix = static_cast<uint8_t>(seq.mtrx);
        said.fullRange = seq.color_range != 0;
        out.colour = yuvColourOf(said, container_, shown_.p.w, shown_.p.h, shown_.p.bpc);
        out.storage.reset();
        needsKey_ = false;
        return true;
    }

    void flush() override {
        drop();
        dav1d_flush(ctx_);
        draining_ = false;
    }

    void drain() override { draining_ = true; }

    bool needsKeyframe() const override { return needsKey_; }

private:
    // One picture out of the decoder, when it has one.
    bool take() {
        Dav1dPicture pic{};
        for (;;) {
            const int res = dav1d_get_picture(ctx_, &pic);
            if (res == 0) {
                ready_.push_back(pic);
                return true;
            }
            if (res == DAV1D_ERR(EAGAIN)) return false;
            // A picture that could not be decoded; the ones after it may be.
            needsKey_ = true;
            if (!draining_) return false;
        }
    }

    void drop() {
        if (shown_.p.w) dav1d_picture_unref(&shown_);
        for (Dav1dPicture& p : ready_) dav1d_picture_unref(&p);
        ready_.clear();
    }

    PictureColour container_;
    bool lowLatency_ = false;
    Dav1dContext* ctx_ = nullptr;
    std::deque<Dav1dPicture> ready_;
    Dav1dPicture shown_{};      // the planes the last nextFrame gave
    std::vector<uint8_t> chroma_;
    bool draining_ = false;
    bool needsKey_ = false;
};

}  // namespace

namespace {
std::unique_ptr<VideoDecoder> opened(std::unique_ptr<Av1Decoder> d) {
    if (d->open()) return d;
    LOG_ERROR("video: the AV1 decoder could not start");
    return nullptr;
}
}  // namespace

std::unique_ptr<VideoDecoder> createAv1Decoder(const PictureColour& container) {
    return opened(std::make_unique<Av1Decoder>(container));
}

std::unique_ptr<VideoDecoder> createCallAv1Decoder() {
    return opened(std::make_unique<Av1Decoder>(PictureColour{}, /*lowLatency=*/true));
}

}  // namespace bro::video
