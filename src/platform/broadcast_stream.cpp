#include "platform/broadcast_stream.h"
#include "util/log.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

#if defined(__linux__) && defined(BRO_HAVE_PIPEWIRE) && BRO_HAVE_PIPEWIRE
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#define BRO_PW_VIDEO 1
#else
#define BRO_PW_VIDEO 0
#endif

namespace bro::platform {

struct BroadcastStream::Impl {
    BroadcastConfig cfg;
    std::atomic<bool> active{false};
    std::atomic<bool> connected{false};
    std::atomic<uint32_t> nodeId{0};
    std::atomic<uint64_t> published{0};
    std::atomic<uint64_t> dropped{0};
    std::string backend = "virtual";

    std::mutex frameMu;
    std::vector<uint8_t> staging;
    int frameW = 0;
    int frameH = 0;

#if BRO_PW_VIDEO
    pw_thread_loop* loop = nullptr;
    pw_stream* stream = nullptr;
    pw_stream_events events{};
    spa_hook streamListener{};
    bool pwReady = false;

    static void onStreamStateChanged(void* userdata, pw_stream_state /*old*/, pw_stream_state state,
                                     const char* /*error*/) {
        auto* impl = static_cast<Impl*>(userdata);
        if (!impl) return;
        impl->connected.store(state == PW_STREAM_STATE_STREAMING, std::memory_order_relaxed);
        if (impl->stream && state >= PW_STREAM_STATE_PAUSED) {
            impl->nodeId.store(pw_stream_get_node_id(impl->stream), std::memory_order_relaxed);
        }
    }

    static void onStreamProcess(void* userdata) {
        auto* impl = static_cast<Impl*>(userdata);
        if (!impl || !impl->stream) return;

        pw_buffer* b = pw_stream_dequeue_buffer(impl->stream);
        if (!b) return;

        spa_buffer* buf = b->buffer;
        if (buf && buf->n_datas > 0 && buf->datas[0].data) {
            auto* dst = static_cast<uint8_t*>(buf->datas[0].data);
            const uint32_t maxSz = buf->datas[0].maxsize;
            uint32_t stride = static_cast<uint32_t>(impl->cfg.width) * 4u;
            uint32_t bytes = stride * static_cast<uint32_t>(impl->cfg.height);

            std::lock_guard<std::mutex> lock(impl->frameMu);
            if (!impl->staging.empty() && impl->staging.size() <= maxSz) {
                bytes = static_cast<uint32_t>(impl->staging.size());
                stride = static_cast<uint32_t>(impl->frameW) * 4u;
                std::memcpy(dst, impl->staging.data(), bytes);
            } else if (bytes <= maxSz) {
                std::memset(dst, 0, bytes);
            } else {
                bytes = maxSz;
            }
            buf->datas[0].chunk->offset = 0;
            buf->datas[0].chunk->size = bytes;
            buf->datas[0].chunk->stride = static_cast<int32_t>(stride);
        }
        pw_stream_queue_buffer(impl->stream, b);
    }
#endif
};

BroadcastStream::BroadcastStream() : impl_(std::make_unique<Impl>()) {}

BroadcastStream::~BroadcastStream() { stop(); }

const char* BroadcastStream::backendName() {
#if BRO_PW_VIDEO
    return "pipewire";
#elif defined(_WIN32)
    return "spout-pending";
#elif defined(__APPLE__)
    return "syphon-pending";
#else
    return "virtual";
#endif
}

bool BroadcastStream::nativeAvailable() {
#if BRO_PW_VIDEO
    return true;
#else
    return false;
#endif
}

bool BroadcastStream::start(const BroadcastConfig& cfg, std::string* /*errOut*/) {
    stop();
    impl_->cfg = cfg;
    if (impl_->cfg.width <= 0) impl_->cfg.width = 1280;
    if (impl_->cfg.height <= 0) impl_->cfg.height = 720;
    if (impl_->cfg.fps <= 0) impl_->cfg.fps = 60;
    if (impl_->cfg.name.empty()) impl_->cfg.name = "bro-vtuber";

    impl_->frameW = impl_->cfg.width;
    impl_->frameH = impl_->cfg.height;
    impl_->staging.assign(static_cast<size_t>(impl_->frameW) * static_cast<size_t>(impl_->frameH) * 4, 0);
    impl_->published.store(0, std::memory_order_relaxed);
    impl_->dropped.store(0, std::memory_order_relaxed);
    impl_->connected.store(false, std::memory_order_relaxed);
    impl_->nodeId.store(0, std::memory_order_relaxed);
    impl_->backend = "virtual";

#if BRO_PW_VIDEO
    static std::once_flag s_pwInitOnce;
    std::call_once(s_pwInitOnce, [] { pw_init(nullptr, nullptr); });

    impl_->loop = pw_thread_loop_new("bro-broadcast", nullptr);
    if (impl_->loop) {
        pw_thread_loop_lock(impl_->loop);
        pw_properties* props = pw_properties_new(
            PW_KEY_MEDIA_TYPE, "Video",
            PW_KEY_MEDIA_CATEGORY, "Source",
            PW_KEY_MEDIA_ROLE, "Camera",
            PW_KEY_MEDIA_CLASS, "Video/Source",
            PW_KEY_NODE_NAME, impl_->cfg.name.c_str(),
            PW_KEY_NODE_DESCRIPTION, impl_->cfg.name.c_str(),
            nullptr);
        impl_->events = {};
        impl_->events.version = PW_VERSION_STREAM_EVENTS;
        impl_->events.state_changed = &Impl::onStreamStateChanged;
        impl_->events.process = &Impl::onStreamProcess;

        impl_->stream = pw_stream_new_simple(
            pw_thread_loop_get_loop(impl_->loop),
            impl_->cfg.name.c_str(),
            props,
            &impl_->events,
            impl_.get());
        if (impl_->stream) {

            uint8_t podBuf[1024];
            spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuf, sizeof(podBuf));
            spa_video_info_raw raw{};
            raw.format = impl_->cfg.alpha ? SPA_VIDEO_FORMAT_RGBA : SPA_VIDEO_FORMAT_RGBx;
            raw.size.width = static_cast<uint32_t>(impl_->cfg.width);
            raw.size.height = static_cast<uint32_t>(impl_->cfg.height);
            raw.framerate.num = static_cast<uint32_t>(impl_->cfg.fps);
            raw.framerate.denom = 1;
            const spa_pod* params[1];
            params[0] = spa_format_video_raw_build(&b, SPA_PARAM_EnumFormat, &raw);

            int rc = pw_stream_connect(
                impl_->stream,
                PW_DIRECTION_OUTPUT,
                PW_ID_ANY,
                static_cast<pw_stream_flags>(PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS),
                params, 1);
            if (rc == 0 && pw_thread_loop_start(impl_->loop) == 0) {
                impl_->pwReady = true;
                impl_->backend = "pipewire";
                impl_->nodeId.store(pw_stream_get_node_id(impl_->stream), std::memory_order_relaxed);
                LOG_INFO("bro.broadcast: PipeWire Video/Source '%s' (%dx%d @ %dfps, alpha=%d) ready",
                         impl_->cfg.name.c_str(), impl_->cfg.width, impl_->cfg.height,
                         impl_->cfg.fps, impl_->cfg.alpha ? 1 : 0);
            } else {
                pw_stream_destroy(impl_->stream);
                impl_->stream = nullptr;
            }
        }
        pw_thread_loop_unlock(impl_->loop);
        if (!impl_->pwReady) {
            pw_thread_loop_destroy(impl_->loop);
            impl_->loop = nullptr;
        }
    }
#endif

    impl_->active.store(true, std::memory_order_release);
    return true;
}

void BroadcastStream::stop() {
    if (!impl_) return;
    impl_->active.store(false, std::memory_order_release);
#if BRO_PW_VIDEO
    if (impl_->loop) {
        pw_thread_loop_stop(impl_->loop);
        if (impl_->stream) {
            pw_stream_destroy(impl_->stream);
            impl_->stream = nullptr;
        }
        pw_thread_loop_destroy(impl_->loop);
        impl_->loop = nullptr;
        impl_->pwReady = false;
    }
#endif
    impl_->connected.store(false, std::memory_order_relaxed);
    impl_->nodeId.store(0, std::memory_order_relaxed);
}

bool BroadcastStream::isActive() const {
    return impl_ && impl_->active.load(std::memory_order_acquire);
}

bool BroadcastStream::pushFrame(const uint8_t* rgba, int width, int height) {
    if (!isActive() || !rgba || width <= 0 || height <= 0) return false;
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    {
        std::lock_guard<std::mutex> lock(impl_->frameMu);
        impl_->frameW = width;
        impl_->frameH = height;
        impl_->staging.resize(bytes);
        std::memcpy(impl_->staging.data(), rgba, bytes);
    }
#if BRO_PW_VIDEO
    if (impl_->pwReady && impl_->loop && impl_->stream &&
        impl_->connected.load(std::memory_order_relaxed)) {
        pw_thread_loop_lock(impl_->loop);
        pw_stream_trigger_process(impl_->stream);
        pw_thread_loop_unlock(impl_->loop);
    }
#endif
    impl_->published.fetch_add(1, std::memory_order_relaxed);
    return true;
}

BroadcastStats BroadcastStream::stats() const {
    BroadcastStats s;
    if (!impl_) return s;
    s.backend = impl_->backend;
    s.streamName = impl_->cfg.name;
    s.active = impl_->active.load(std::memory_order_acquire);
    s.connected = impl_->connected.load(std::memory_order_relaxed);
    s.nodeId = impl_->nodeId.load(std::memory_order_relaxed);
    s.framesPublished = impl_->published.load(std::memory_order_relaxed);
    s.framesDropped = impl_->dropped.load(std::memory_order_relaxed);
    s.width = impl_->frameW;
    s.height = impl_->frameH;
    return s;
}

} // namespace bro::platform
