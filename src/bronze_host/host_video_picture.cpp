// A <video>'s pictures one by one, with requestVideoFrameCallback
// (docs/video-api.js).

#include "bronze_host/host_video_picture.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "dom/document.h"
#include "dom/element.h"
#include "layout/el_video.h"
#include "video/video_pipeline.h"

#include <algorithm>
#include <memory>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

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

// The pictures each video was seen to present, while callbacks waited for them.
struct Presented {
    const dom::Document* doc = nullptr;
    std::weak_ptr<const void> last;
    uint64_t count = 0;
};
std::unordered_map<const dom::Element*, Presented> g_presented;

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

void decorateVideoFrameCallbacks(ObjectBuilder& b) {
    b.def("requestVideoFrameCallback", 1, [](Value self, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self);
        if (!st || !st->el) return ev::throwTypeError("Illegal invocation");
        if (a.empty() || !ev::isFunction(a[0]))
            return ev::throwTypeError("requestVideoFrameCallback: the argument is not a function");
        const int32_t id = g_nextId++;
        g_callbacks.push_back({id, st->el, st->el->document(), currentHostDocument(), shownBy(st->el),
                               ev::Persistent(a[0])});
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
            g_presented.erase(it->el);
            g_callbacks.erase(it);
            continue;
        }
        const std::shared_ptr<const void> shown = shownBy(it->el);
        if (!shown || shown == it->last.lock()) continue;
        const FrameCallback c = std::move(*it);
        g_callbacks.erase(it);
        auto* v = c.el->videoControl();
        const double mediaTime = v->pictureTime();
        const int width = v->videoWidth(), height = v->videoHeight();
        // Every callback of a frame is told of the one picture.
        Presented& presented = g_presented[c.el];
        presented.doc = c.videoDoc;
        if (presented.last.lock() != shown) {
            presented.last = shown;
            ++presented.count;
        }
        const auto count = static_cast<double>(presented.count);
        runEntry(c.doc, EntryKind::Async, [fn = c.fn, nowMs, mediaTime, width, height, count] {
            ObjectBuilder meta;
            meta.set("presentationTime", ev::fromDouble(nowMs));
            meta.set("expectedDisplayTime", ev::fromDouble(nowMs));
            meta.set("mediaTime", ev::fromDouble(mediaTime));
            meta.set("width", ev::fromDouble(width));
            meta.set("height", ev::fromDouble(height));
            meta.set("presentedFrames", ev::fromDouble(count));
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
    std::erase_if(g_presented, [doc](const auto& entry) { return !doc || entry.second.doc == doc; });
}

}  // namespace bro::bronze_host
