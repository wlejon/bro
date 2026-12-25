// A <video>'s pictures as a page takes them: onto a canvas, and one by one
// with requestVideoFrameCallback (docs/video-api.js).

#include "bronze_host/host_video_picture.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "dom/document.h"
#include "dom/element.h"
#include "layout/el_video.h"
#include "util/time.h"
#include "video/video_pipeline.h"

#include <algorithm>
#include <memory>
#include <vector>

namespace bro::bronze_host {

namespace {

using Planes = std::shared_ptr<const std::vector<uint8_t>>;

// The pictures handed out lately. One not asked for in a second is let go.
struct Handed {
    const std::vector<uint8_t>* planes;
    gfx::ImageRef image;
    double usedMs;
};
std::vector<Handed>& handed() {
    static thread_local std::vector<Handed> list;
    return list;
}

struct FrameCallback {
    int32_t id;
    dom::Element* el;
    const dom::Document* videoDoc;   // whose the video is
    dom::Document* doc;              // whose code asked
    std::weak_ptr<const void> last;
    ev::Persistent fn;
};
std::vector<FrameCallback> g_callbacks;
int32_t g_nextId = 1;
uint64_t g_presented = 0;

// What a <video> shows now, to tell one picture from the next.
std::shared_ptr<const void> shownBy(dom::Element* el) {
    auto* v = el ? el->videoControl() : nullptr;
    if (v && v->live()) return v->live()->picture;
    auto* p = v ? v->pipeline() : nullptr;
    if (!p) return nullptr;
    auto lock = p->lockCaller();
    return p->currentI420();
}

}  // namespace

gfx::ImageRef videoPicture(layout::ElVideo& video) {
    if (video.live()) return video.liveImage();
    auto* p = video.pipeline();
    if (!p || !p->hasVideo()) return nullptr;
    auto lock = p->lockCaller();
    if (!p->currentI420()) p->advance();
    const Planes planes = p->currentI420();
    if (!planes) return nullptr;
    auto& list = handed();
    const double now = util::currentTimeMs();
    std::erase_if(list, [now](const Handed& h) { return now - h.usedMs > 1000.0; });
    for (Handed& h : list) {
        if (h.planes != planes.get()) continue;
        h.usedMs = now;
        return h.image;
    }
    auto image = gfx::Image::video(planes->data(), p->frameWidth(), p->frameHeight(), p->currentColour(), planes);
    list.push_back({planes.get(), image, now});
    return image;
}

void decorateVideoFrameCallbacks(ObjectBuilder& b) {
    b.def("requestVideoFrameCallback", 1, [](Value self, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self);
        if (!st || !st->el) return ev::throwTypeError("Illegal invocation");
        if (a.empty() || !ev::isFunction(a[0]))
            return ev::throwTypeError("requestVideoFrameCallback: the argument is not a function");
        const int32_t id = g_nextId++;
        g_callbacks.push_back({id, st->el, st->el->document(), currentHostDocument(), shownBy(st->el), ev::Persistent(a[0])});
        return ev::fromDouble(id);
    });
    b.def("cancelVideoFrameCallback", 1, [](Value, std::span<const Value> a) -> Value {
        const double id = a.empty() ? 0.0 : ev::toDouble(a[0]);
        std::erase_if(g_callbacks, [id](const FrameCallback& c) { return c.id == id; });
        return ev::undefined();
    });
}

void fireVideoFrameCallbacks(double nowMs) {
    if (g_callbacks.empty()) return;
    // By number, as a callback may ask again, cancel another, or drop a video.
    std::vector<int32_t> ids;
    for (const FrameCallback& c : g_callbacks) ids.push_back(c.id);
    for (const int32_t id : ids) {
        auto it = std::find_if(g_callbacks.begin(), g_callbacks.end(), [id](const FrameCallback& c) { return c.id == id; });
        if (it == g_callbacks.end()) continue;
        if (!it->videoDoc || !it->videoDoc->ownsNode(it->el)) {
            g_callbacks.erase(it);
            continue;
        }
        const std::shared_ptr<const void> shown = shownBy(it->el);
        if (!shown || shown == it->last.lock()) continue;
        const FrameCallback c = std::move(*it);
        g_callbacks.erase(it);
        auto* v = c.el->videoControl();
        const double mediaTime = v->currentTime();
        const int width = v->videoWidth(), height = v->videoHeight();
        ++g_presented;
        runEntry(c.doc, EntryKind::Async, [fn = c.fn, nowMs, mediaTime, width, height] {
            ObjectBuilder meta;
            meta.set("presentationTime", ev::fromDouble(nowMs));
            meta.set("expectedDisplayTime", ev::fromDouble(nowMs));
            meta.set("mediaTime", ev::fromDouble(mediaTime));
            meta.set("width", ev::fromDouble(width));
            meta.set("height", ev::fromDouble(height));
            meta.set("presentedFrames", ev::fromDouble(static_cast<double>(g_presented)));
            const Value args[2] = {ev::fromDouble(nowMs), meta.get()};
            ev::CallResult r = ev::call(fn.get(), ev::undefined(), args);
            if (r.thrown) {
                ev::Persistent thrown(r.value);
                reportBronzeError("requestVideoFrameCallback", thrown.get());
            }
        });
    }
}

void clearVideoFrameCallbacks(const dom::Document* doc) {
    std::erase_if(g_callbacks, [doc](const FrameCallback& c) { return !doc || c.doc == doc || c.videoDoc == doc; });
}

}  // namespace bro::bronze_host
