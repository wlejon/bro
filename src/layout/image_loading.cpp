#include "layout/image_loading.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/image_choice.h"
#include "dom/node_handle.h"
#include "layout/image_candidates.h"
#include "render/image_source.h"
#include "render/image_store.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace bro::layout {

bool isRenderedImage(const dom::Element* el) {
    if (!dom::isConnected(el)) return false;
    for (const dom::Element* e = el; e; e = e->parentElement()) {
        const auto& style = e->computedStyle();
        const auto it = style.find("display");
        if (it != style.end() && it->second == "none") return false;
    }
    return true;
}

namespace {

struct PendingLoad {
    dom::ElementHandle el;
    std::string src;  // the source this load is for
    std::shared_ptr<render::ImageRequest> req;  // null: there is nothing to read
    std::vector<std::function<void(bool)>> waiters;
};

std::vector<PendingLoad>& pending() {
    static std::vector<PendingLoad> list;
    return list;
}

// Images whose choice of a source is due (queueImageUpdate).
std::vector<dom::ElementHandle>& dueImages() {
    static std::vector<dom::ElementHandle> list;
    return list;
}

// loading=lazy images that wait for the viewport.
std::vector<dom::ElementHandle>& lazyImages() {
    static std::vector<dom::ElementHandle> list;
    return list;
}

// Images whose choice depends on the viewport, and which one it was made for.
struct Watched {
    dom::ElementHandle el;
    uint64_t media = 0;   // Document::mediaGeneration()
};
std::vector<Watched>& watchedImages() {
    static std::vector<Watched> list;
    return list;
}

ImageLoadScope g_loadScope = nullptr;
uint64_t g_lastSettled = 0;
bool g_failed = false;   // a pending load failed before it began
// (Read by a window's record too: a window's is never held.)
std::atomic<int> g_paintWaits{0};

void queueEvent(dom::Element* el, bool ok) {
    if (auto* doc = el->document()) doc->queueElementEvent(el, ok ? "load" : "error");
}

// The load in flight for `el`, taken out of the list (its waiters with it).
bool takePending(dom::Element* el, PendingLoad& out) {
    auto& list = pending();
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (it->el.get() == el) {
            out = std::move(*it);
            list.erase(it);
            return true;
        }
    }
    return false;
}

// The natural size in CSS px: the picture's over its density.
void setNaturalSize(dom::Element* el, const std::string& src, int w, int h) {
    const double density = el->imageChoice().density;
    const auto css = [density](int px) {
        return density > 0 && std::isfinite(density) ? static_cast<int>(std::lround(std::min(px / density, 1e9))) : 0;
    };
    if (density == 1.0) el->setImageNaturalSize(src, w, h);
    else el->setImageNaturalSize(src, css(w), css(h));
}

void broken(dom::Element* el, const std::string& src, std::shared_ptr<render::ImageRequest> req) {
    el->setImageNaturalSize(src, 0, 0);
    el->setImageLoadState(std::move(req), /*complete=*/true, /*ok=*/false, 1);
    if (dom::isImageButton(el)) el->markDirty();  // its alt takes the picture's place
    queueEvent(el, false);
}

void available(dom::Element* el, const std::string& src, std::shared_ptr<render::ImageRequest> req) {
    auto img = req->image();
    setNaturalSize(el, src, img->width, img->height);
    el->setImageLoadState(std::move(req), /*complete=*/true, /*ok=*/true, img->orientation);
    queueEvent(el, true);
}

void beginLoad(dom::Element* el, const std::string& src, bool lazy) {
    // Another source supersedes the load in flight: its decode() promises
    // settle as failed (the image they waited for is not the one shown).
    {
        PendingLoad old;
        if (takePending(el, old))
            for (auto& w : old.waiters) w(false);
    }
    el->imageChoice().deferred = false;

    if (src.empty()) {
        el->setImageNaturalSize("", 0, 0);
        el->setImageLoadState(nullptr, /*complete=*/true, /*ok=*/false, 1);
        return;
    }

    dom::Document* doc = el->document();
    render::ImageSource source;
    const auto resolve = [&] {
        source = render::resolveImageSource(src, doc ? doc->basePath() : std::string(), /*oriented=*/true);
    };
    if (!doc || !g_loadScope) resolve();
    else if (!g_loadScope(doc, resolve)) source.error = "its app was stopped";
    if (lazy) {
        const auto cached = source.key.empty() ? nullptr : render::ImageStore::instance().find(source.key);
        if (!cached || !cached->ready()) {
            el->setImageNaturalSize(src, 0, 0);
            el->setImageLoadState(nullptr, /*complete=*/false, /*ok=*/false, 1);
            el->imageChoice().deferred = true;
            el->markDirty();
            auto& waiting = lazyImages();
            if (std::none_of(waiting.begin(), waiting.end(), [el](const auto& h) { return h.get() == el; }))
                waiting.emplace_back(doc, el);
            return;
        }
    }
    std::shared_ptr<render::ImageRequest> req = render::requestImage(source);
    if (req && req->ready()) {
        available(el, src, std::move(req));
        return;
    }

    // Decoding: the box takes its size from the header now, where reading one
    // is cheap, and the pixels arrive with the pump. What cannot be read is
    // told there too: `complete` is not true before the program goes on.
    int w = 0, h = 0, orientation = 1;
    bool isSvg = false;
    if (!req || req->settled()) g_failed = true;
    else if (!render::probeImageSource(source, w, h, orientation, isSvg)) w = h = 0;
    setNaturalSize(el, src, w, h);
    el->setImageLoadState(req, /*complete=*/false, /*ok=*/false, orientation);

    PendingLoad started;
    started.el.assign(doc, el);
    started.src = src;
    started.req = std::move(req);
    pending().push_back(std::move(started));
}

// `again`: load it though it is what `el` shows. `now`: lazy or not.
void update(dom::Element* el, bool again, bool now) {
    const ImageSelection to = selectImage(el);
    dom::ImageChoice& choice = el->imageChoice();
    if (choice.sized != to.sized || choice.width != to.width || choice.height != to.height) {
        choice.sized = to.sized;
        choice.width = to.width;
        choice.height = to.height;
        el->markDirty();
    }
    if (to.fromSet && !choice.watched && el->document()) {
        choice.watched = true;
        watchedImages().push_back({dom::ElementHandle(el->document(), el), el->document()->mediaGeneration()});
    }
    const bool rescaled = choice.density != to.density;
    choice.density = to.density;
    const bool lazy = !now && isLazyImage(el);
    if (!again && to.url == el->imageProbedSrc() && !(choice.deferred && !lazy)) {
        if (rescaled && el->imageOk() && el->imageRequest())
            if (const auto img = el->imageRequest()->image()) setNaturalSize(el, to.url, img->width, img->height);
        return;
    }
    beginLoad(el, to.url, lazy);
    if (again && to.url.empty() && (to.fromSet || el->hasAttribute("src"))) queueEvent(el, false);
}

// Rendered, and no further from the viewport than one scrolls in a moment.
bool isNear(const dom::Element* el) {
    constexpr float kMargin = 1250.0f;
    if (!isRenderedImage(el)) return false;
    const dom::Document* doc = el->document();
    const float w = doc->mediaContext().viewportWidth, h = doc->mediaContext().viewportHeight;
    if (w <= 0 || h <= 0) return true;
    const dom::AbsoluteRect box = dom::absoluteBorderBox(el);
    const float x = box.x - doc->viewportScrollX(), y = box.y - doc->viewportScrollY();
    return x < w + kMargin && y < h + kMargin && x + box.width > -kMargin && y + box.height > -kMargin;
}

}  // namespace

void setImageLoadScope(ImageLoadScope scope) { g_loadScope = scope; }

void updateImageElement(dom::Element* el) {
    if (el) update(el, std::exchange(el->imageChoice().due, false), /*now=*/false);
}

bool queueImageUpdate(dom::Element* el) {
    if (!el || std::exchange(el->imageChoice().due, true)) return false;
    auto& due = dueImages();
    due.emplace_back(el->document(), el);
    return due.size() == 1;
}

void runImageUpdates() {
    for (const dom::ElementHandle& handle : std::exchange(dueImages(), {})) {
        dom::Element* el = handle.get();
        if (el && el->imageChoice().due) updateImageElement(el);
    }
}

void checkImages(const std::function<void(dom::Document*)>& flushLayout) {
    auto& watched = watchedImages();
    for (size_t i = 0; i < watched.size();) {
        dom::Element* el = watched[i].el.get();
        if (!el || !el->document()) {
            watched.erase(watched.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        const uint64_t media = el->document()->mediaGeneration();
        if (std::exchange(watched[i].media, media) != media) update(el, /*again=*/false, /*now=*/false);
        ++i;
    }

    if (lazyImages().empty()) return;
    std::vector<const dom::Document*> flushed;
    std::vector<dom::ElementHandle> waiting;
    for (const dom::ElementHandle& handle : std::exchange(lazyImages(), {})) {
        dom::Element* el = handle.get();
        if (!el || !el->imageChoice().deferred) continue;
        dom::Document* doc = el->document();
        if (flushLayout && dom::isConnected(el) && std::find(flushed.begin(), flushed.end(), doc) == flushed.end()) {
            flushed.push_back(doc);
            flushLayout(doc);
        }
        // (The layout pass may have loaded it.)
        if (!el->imageChoice().deferred) continue;
        if (isNear(el)) update(el, /*again=*/true, /*now=*/true);
        else waiting.push_back(handle);
    }
    auto& list = lazyImages();
    for (dom::ElementHandle& handle : waiting)
        if (std::none_of(list.begin(), list.end(), [&](const auto& h) { return h.get() == handle.get(); }))
            list.push_back(handle);
}

bool pumpImageLoads() {
    const uint64_t settled = render::ImageStore::instance().settledCount();
    if (settled == g_lastSettled && !g_failed) return false;
    g_lastSettled = settled;
    g_failed = false;

    // Settle into a batch first: a waiter may start another load.
    std::vector<PendingLoad> done;
    auto& list = pending();
    for (auto it = list.begin(); it != list.end();) {
        dom::Element* el = it->el.get();
        if (!el) {
            it = list.erase(it);
            continue;
        }
        if (it->req && !it->req->settled()) {
            ++it;
            continue;
        }
        done.emplace_back(std::move(*it));
        it = list.erase(it);
    }
    for (auto& load : done) {
        dom::Element* el = load.el.get();
        if (!el) continue;
        const bool ok = load.req && load.req->ready();
        if (ok)
            available(el, load.src, load.req);
        else
            broken(el, load.src, load.req);
        for (auto& w : load.waiters) w(ok);
    }
    // A CSS background or border-image waiting on a decode has no element to
    // tell: every document repaints.
    dom::Document::markAllPaintDirty();
    return true;
}

bool imageSettlesPending() {
    return g_failed || render::ImageStore::instance().settledCount() != g_lastSettled;
}

void settleImageLoads(double timeoutMs) {
    runImageUpdates();
    render::ImageStore::instance().waitIdle(timeoutMs);
    pumpImageLoads();
}

void whenImageSettled(dom::Element* el, std::function<void(bool ok)> cb) {
    if (!el || !cb) return;
    dom::ImageChoice& choice = el->imageChoice();
    if (choice.due) updateImageElement(el);
    if (choice.deferred) update(el, /*again=*/true, /*now=*/true);
    for (auto& load : pending()) {
        if (load.el.get() == el) {
            load.waiters.push_back(std::move(cb));
            return;
        }
    }
    cb(el->imageComplete() && el->imageOk());
}

bool imageLoadInFlight(const dom::Element* el) {
    if (el && el->imageChoice().due) return true;
    for (const PendingLoad& p : pending())
        if (p.el.get() == el) return true;
    return false;
}

size_t imageLoadsPending() {
    const render::ImageStore& store = render::ImageStore::instance();
    size_t due = 0;
    for (const dom::ElementHandle& handle : dueImages())
        if (const dom::Element* el = handle.get(); el && el->imageChoice().due) ++due;
    return store.pendingCount() + (imageSettlesPending() ? 1 : 0) + due;
}

PaintWaitsHold::PaintWaitsHold() { g_paintWaits.fetch_add(1, std::memory_order_relaxed); }
PaintWaitsHold::~PaintWaitsHold() { g_paintWaits.fetch_sub(1, std::memory_order_relaxed); }
bool paintWaitsForImages() { return g_paintWaits.load(std::memory_order_relaxed) > 0; }

}  // namespace bro::layout
