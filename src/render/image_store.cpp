#include "render/image_store.h"
#include "render/skia_gpu.h"

#include "render/svg_image.h"
#include "util/log.h"
#include "util/main_loop_wake.h"

#include "render/image_codecs.h"

#include "broimage/codec.h"
#include "broimage/decode.h"

#include <include/codec/SkCodec.h>
#include <include/core/SkData.h>
#include <include/core/SkImageInfo.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <list>
#include <thread>
#include <unordered_map>

namespace bro::render {

uint64_t newPixelsId() {
    // Shares no range with anything else that mints SharedPixels ids: those
    // count up from 1, these from the top bit.
    static std::atomic<uint64_t> counter{1};
    return (uint64_t(1) << 62) | counter.fetch_add(1, std::memory_order_relaxed);
}

namespace {

uint64_t nextPixelsId() {
    return newPixelsId();
}

void orientInPlace(DecodedImage& out, int orientation) {
    if (orientation <= 1 || orientation > 8 || out.rgba.empty()) return;
    broimage::Image tmp;
    tmp.width = out.width;
    tmp.height = out.height;
    tmp.channels = 4;
    tmp.pixels = std::move(out.rgba);
    broimage::apply_exif_orientation(tmp, static_cast<broimage::ExifOrientation>(orientation));
    out.width = tmp.width;
    out.height = tmp.height;
    out.rgba = std::move(tmp.pixels);
}

int exifOrientationOf(const uint8_t* bytes, size_t len) {
    const int o = static_cast<int>(broimage::read_exif_orientation(bytes, len));
    return (o >= 1 && o <= 8) ? o : 1;
}

// Skia's codecs, straight into RGBA8 unpremultiplied. Whether this pinned
// Skia carries a given codec differs by platform; broimage is the fallback.
bool decodeWithSkCodec(const uint8_t* bytes, size_t len, DecodedImage& out) {
    sk_sp<SkData> data = SkData::MakeWithoutCopy(bytes, len);
    std::unique_ptr<SkCodec> codec = SkCodec::MakeFromData(data);
    if (!codec) return false;
    const SkImageInfo src = codec->getInfo();
    constexpr int kMaxDecodeDim = 16384;
    constexpr size_t kMaxDecodePixels = size_t{16384} * 16384;
    if (src.width() <= 0 || src.height() <= 0 ||
        src.width() > kMaxDecodeDim || src.height() > kMaxDecodeDim ||
        static_cast<size_t>(src.width()) * static_cast<size_t>(src.height()) > kMaxDecodePixels) {
        return false;
    }
    const SkImageInfo info = SkImageInfo::Make(src.width(), src.height(), kRGBA_8888_SkColorType,
                                               kUnpremul_SkAlphaType);
    std::vector<uint8_t> px(static_cast<size_t>(src.width()) * src.height() * 4);
    const SkCodec::Result r = codec->getPixels(info, px.data(), static_cast<size_t>(src.width()) * 4);
    if (r != SkCodec::kSuccess && r != SkCodec::kIncompleteInput) return false;
    out.width = src.width();
    out.height = src.height();
    out.rgba = std::move(px);
    return true;
}

}  // namespace

SharedPixels sharedPixelsOf(const std::shared_ptr<const DecodedImage>& img) {
    SharedPixels px;
    if (!img || img->rgba.empty() || img->width <= 0 || img->height <= 0) return px;
    px.id = img->id;
    px.width = img->width;
    px.height = img->height;
    px.rgba = img->rgba.data();
    px.owner = img;
    return px;
}

bool decodeImageData(const uint8_t* bytes, size_t len, bool orient, DecodedImage& out,
                     std::string& err, bool animate) {
    registerImageCodecs();
    out = DecodedImage{};
    out.id = nextPixelsId();
    if (!bytes || len == 0) {
        err = "empty image data";
        return false;
    }
    const char* chars = reinterpret_cast<const char*>(bytes);
    if (looksLikeSvg(chars, len)) {
        // Markup for the painter (it draws vectors at any size), and a raster
        // at the intrinsic size for the consumers that need pixels. An SVG
        // without an intrinsic size is still a usable image; it has no raster.
        out.isSvg = true;
        out.svgMarkup.assign(chars, len);
        // The raster is broimage's registered SVG codec (image_codecs.h).
        float sw = 0, sh = 0;
        svgIntrinsicSize(chars, len, sw, sh);
        broimage::Image raster;
        if (broimage::decode_memory(bytes, len, raster) && !raster.pixels.empty()) {
            out.width = raster.width;
            out.height = raster.height;
            out.rgba = std::move(raster.pixels);
        } else {
            out.width = (std::isfinite(sw) && sw > 0.0f && sw <= 8192.0f) ? static_cast<int>(std::lround(sw)) : 0;
            out.height = (std::isfinite(sh) && sh > 0.0f && sh <= 8192.0f) ? static_cast<int>(std::lround(sh)) : 0;
        }
        out.oriented = orient;
        return true;
    }

    // An animated GIF / WebP an element shows: its frames, decoded through
    // broimage (render/animated_image.h). Only those two can animate, and
    // only they are copied to be kept.
    const bool gif = len >= 6 && std::memcmp(bytes, "GIF8", 4) == 0;
    const bool webp = len >= 12 && std::memcmp(bytes, "RIFF", 4) == 0 && std::memcmp(bytes + 8, "WEBP", 4) == 0;
    if (animate && (gif || webp)) {
        auto dec = broimage::open_frames(std::make_shared<const std::vector<uint8_t>>(bytes, bytes + len));
        broimage::AnimationFrame first;
        if (dec && dec->frame_count() > 1 && dec->next(first)) {
            out.width = dec->width();
            out.height = dec->height();
            out.rgba = std::move(first.rgba);
            out.animation = AnimatedImage::make(std::move(dec));
            if (out.animation) return true;  // no EXIF turn: animations play as stored
            out = DecodedImage{};
            out.id = nextPixelsId();
        }
    }

    bool ok = false;
    // A format registered with broimage (WebP) through its codec, first, on
    // every platform: a Skia built with libwebp would otherwise take the
    // bytes on one OS and not another.
    if (const broimage::Codec* codec = broimage::find_registered_codec(bytes, len)) {
        broimage::Image decoded;
        if (codec->decode(bytes, len, decoded, nullptr) && !decoded.pixels.empty()) {
            out.width = decoded.width;
            out.height = decoded.height;
            out.rgba = std::move(decoded.pixels);
            ok = true;
        }
    }
    if (!ok) ok = decodeWithSkCodec(bytes, len, out);
    if (!ok) {
        broimage::Image decoded;
        std::string decErr;
        if (broimage::decode_memory(bytes, len, decoded, &decErr)) {
            out.width = decoded.width;
            out.height = decoded.height;
            out.rgba = std::move(decoded.pixels);
            ok = true;
        } else {
            // A failed decode is a BROKEN image: broimage's white fallback
            // pixel is not adopted.
            err = decErr.empty() ? std::string("no decoder accepted the bytes") : decErr;
            return false;
        }
    }
    out.orientation = exifOrientationOf(bytes, len);
    out.oriented = orient;
    if (orient) orientInPlace(out, out.orientation);
    return true;
}

bool probeImageData(const uint8_t* bytes, size_t len, bool orient, int& width, int& height,
                    int& orientation, bool& isSvg) {
    width = height = 0;
    orientation = 1;
    isSvg = false;
    if (!bytes || len == 0) return false;
    registerImageCodecs();
    const char* chars = reinterpret_cast<const char*>(bytes);
    if (looksLikeSvg(chars, len)) {
        float sw = 0, sh = 0;
        svgIntrinsicSize(chars, len, sw, sh);
        if (!std::isfinite(sw) || !std::isfinite(sh) || sw > 8192.0f || sh > 8192.0f) return false;
        width = sw > 0.0f ? static_cast<int>(std::lround(sw)) : 0;
        height = sh > 0.0f ? static_cast<int>(std::lround(sh)) : 0;
        isSvg = true;
        return true;
    }
    int w = 0, h = 0, c = 0;
    // WebP through its registered codec, like every other format here.
    if (!broimage::probe_dimensions_memory(bytes, len, &w, &h, &c)) return false;
    orientation = exifOrientationOf(bytes, len);
    if (orient && orientation >= 5) std::swap(w, h);
    width = w;
    height = h;
    return true;
}

// ---------------------------------------------------------------------------
// ImageRequest
// ---------------------------------------------------------------------------

bool ImageRequest::wait(double timeoutMs) const {
    if (settled()) return true;
    std::unique_lock<std::mutex> lk(mu_);
    return cv_.wait_for(lk, std::chrono::duration<double, std::milli>(timeoutMs),
                        [this] { return settled(); });
}

// ---------------------------------------------------------------------------
// ImageStore
// ---------------------------------------------------------------------------

struct ImageStore::Impl {
    struct Entry {
        std::shared_ptr<ImageRequest> req;
        uint64_t lastUse = 0;
        size_t bytes = 0;  // counted once Ready
    };
    struct Job {
        std::shared_ptr<ImageRequest> req;
        ImageWork work;
    };

    mutable std::mutex mu;
    std::condition_variable workCv;   // a job queued, or stopping
    std::condition_variable idleCv;   // a job finished
    std::unordered_map<std::string, Entry> entries;
    std::deque<Job> queue;
    std::deque<std::function<void()>> tasks;  // post(): after the queued requests
    struct Worker {
        std::thread thread;
        bool done = false;  // its loop has returned: join it
    };
    std::list<Worker> workers;
    size_t maxWorkers = 2;
    size_t liveWorkers = 0;
    size_t idleWorkers = 0;
    size_t inFlight = 0;  // queued + running
    size_t budget = size_t(512) << 20;
    size_t cached = 0;
    uint64_t clock = 0;
    bool stopping = false;

    void evictLocked() {
        constexpr size_t kMaxEntries = 4096;
        while (cached > budget || entries.size() > kMaxEntries) {
            auto victim = entries.end();
            for (auto it = entries.begin(); it != entries.end(); ++it) {
                if (!it->second.req->settled()) continue;  // never a pending one
                if (victim == entries.end() || it->second.lastUse < victim->second.lastUse) victim = it;
            }
            if (victim == entries.end()) return;
            cached -= victim->second.bytes;
            entries.erase(victim);
        }
    }
};

ImageStore& ImageStore::instance() {
    static ImageStore store;
    return store;
}

ImageStore::ImageStore() : impl_(std::make_unique<Impl>()) {
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    impl_->maxWorkers = std::clamp(hw / 2, 2u, 4u);
}

void ImageStore::ensureDecoderLocked() {
    const size_t waiting = impl_->queue.size() + impl_->tasks.size();
    if (impl_->stopping || waiting <= impl_->idleWorkers || impl_->liveWorkers >= impl_->maxWorkers) return;
    // Join the decoders that went idle and ended; they hold no lock on the
    // way out, so joining under this one cannot wait on it.
    for (auto it = impl_->workers.begin(); it != impl_->workers.end();) {
        if (!it->done) { ++it; continue; }
        if (it->thread.joinable()) it->thread.join();
        it = impl_->workers.erase(it);
    }
    impl_->workers.emplace_back();
    Impl::Worker* w = &impl_->workers.back();
    ++impl_->liveWorkers;
    w->thread = std::thread([this, w] { decoderLoop(w); });
}

void ImageStore::decoderLoop(void* worker) {
    // An idle decoder ends after this long; a page that stops asking for
    // images keeps none of their threads.
    constexpr auto kIdleExit = std::chrono::seconds(10);
    auto* self = static_cast<Impl::Worker*>(worker);
    std::unique_lock<std::mutex> lk(impl_->mu);
    for (;;) {
        ++impl_->idleWorkers;
        const bool woke = impl_->workCv.wait_for(lk, kIdleExit, [this] {
            return impl_->stopping || !impl_->queue.empty() || !impl_->tasks.empty();
        });
        --impl_->idleWorkers;
        if (impl_->stopping || !woke) break;
        Impl::Job job;
        std::function<void()> task;
        if (!impl_->queue.empty()) {
            job = std::move(impl_->queue.front());
            impl_->queue.pop_front();
        } else {
            task = std::move(impl_->tasks.front());
            impl_->tasks.pop_front();
        }
        lk.unlock();
        if (task) task();
        else run(job.req, std::move(job.work));
        task = nullptr;
        job = {};
        lk.lock();
    }
    --impl_->liveWorkers;
    self->done = true;
}

size_t ImageStore::decoderThreads() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->liveWorkers;
}

ImageStore::~ImageStore() {
    std::list<Impl::Worker> workers;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->stopping = true;
        impl_->queue.clear();
        impl_->tasks.clear();
        workers.swap(impl_->workers);
    }
    impl_->workCv.notify_all();
    for (auto& w : workers)
        if (w.thread.joinable()) w.thread.join();
}

void ImageStore::run(const std::shared_ptr<ImageRequest>& req, ImageWork work) {
    auto img = std::make_shared<DecodedImage>();
    std::string err;
    bool ok = false;
    try {
        ok = work && work(*img, err);
    } catch (const std::exception& e) {
        err = e.what();
        ok = false;
    }
    if (ok && img->id == 0) img->id = nextPixelsId();
    // A big picture an element will show starts its texture upload now, off
    // the page thread, so the frame that first paints it finds the texture
    // (gpu_image_upload.h). Queued before the request settles, so a painter
    // that sees it Ready finds the upload too. Not for createImageBitmap's
    // keyless requests: the bitmap made of them starts its own.
    if (ok && !req->key_.empty() && !img->isSvg &&
        int64_t(img->width) * img->height >= kEagerUploadMinPixels)
        SkiaGpu::preloadOnTarget(sharedPixelsOf(img));
    {
        std::lock_guard<std::mutex> lk(req->mu_);
        if (ok) {
            req->image_ = std::move(img);
            req->state_.store(ImageRequest::State::Ready, std::memory_order_release);
        } else {
            req->error_ = err.empty() ? std::string("the image could not be decoded") : err;
            req->state_.store(ImageRequest::State::Failed, std::memory_order_release);
        }
    }
    req->cv_.notify_all();
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (!req->key_.empty()) {
            auto it = impl_->entries.find(req->key_);
            if (it != impl_->entries.end() && it->second.req == req) {
                if (req->image_) {
                    it->second.bytes = req->image_->bytes();
                    impl_->cached += it->second.bytes;
                }
                impl_->evictLocked();
            }
        }
        --impl_->inFlight;
        settled_.fetch_add(1, std::memory_order_acq_rel);
    }
    impl_->idleCv.notify_all();
    util::wakeMainLoop();
}

std::shared_ptr<ImageRequest> ImageStore::request(const std::string& key, ImageWork work) {
    std::shared_ptr<ImageRequest> req;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        auto it = impl_->entries.find(key);
        if (it != impl_->entries.end()) {
            it->second.lastUse = ++impl_->clock;
            return it->second.req;
        }
        req = std::make_shared<ImageRequest>();
        if (impl_->stopping) {
            req->error_ = "image store stopping";
            req->state_.store(ImageRequest::State::Failed, std::memory_order_release);
            return req;
        }
        req->key_ = key;
        Impl::Entry e;
        e.req = req;
        e.lastUse = ++impl_->clock;
        impl_->entries.emplace(key, std::move(e));
        impl_->queue.push_back(Impl::Job{req, std::move(work)});
        ensureDecoderLocked();
        ++impl_->inFlight;
    }
    impl_->workCv.notify_one();
    return req;
}

std::shared_ptr<ImageRequest> ImageStore::find(const std::string& key) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto it = impl_->entries.find(key);
    if (it == impl_->entries.end()) return nullptr;
    it->second.lastUse = ++impl_->clock;
    return it->second.req;
}

std::shared_ptr<ImageRequest> ImageStore::submit(ImageWork work) {
    auto req = std::make_shared<ImageRequest>();
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (impl_->stopping) {
            req->error_ = "image store stopping";
            req->state_.store(ImageRequest::State::Failed, std::memory_order_release);
            return req;
        }
        impl_->queue.push_back(Impl::Job{req, std::move(work)});
        ensureDecoderLocked();
        ++impl_->inFlight;
    }
    impl_->workCv.notify_one();
    return req;
}

void ImageStore::post(std::function<void()> task) {
    if (!task) return;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (impl_->stopping) return;
        impl_->tasks.push_back(std::move(task));
        ensureDecoderLocked();
    }
    impl_->workCv.notify_one();
}

size_t ImageStore::pendingCount() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->inFlight;
}

bool ImageStore::waitIdle(double timeoutMs) {
    std::unique_lock<std::mutex> lk(impl_->mu);
    return impl_->idleCv.wait_for(lk, std::chrono::duration<double, std::milli>(timeoutMs),
                                  [this] { return impl_->inFlight == 0; });
}

size_t ImageStore::budgetBytes() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->budget;
}

void ImageStore::setBudgetBytes(size_t bytes) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->budget = bytes;
    impl_->evictLocked();
}

size_t ImageStore::cachedBytes() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->cached;
}

size_t ImageStore::cachedCount() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->entries.size();
}

}  // namespace bro::render
