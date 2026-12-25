// The span cache around DrawTraversal::paintElement (layout/paint_cache.h).

#include "layout/draw_traversal.h"
#include "layout/paint_cache.h"
#include "dom/document.h"
#include "dom/element.h"
#include "render/font_generation.h"
#include "render/recording_renderer.h"

#include <atomic>
#include <utility>

namespace bro::layout {

const char* spanMissName(SpanMiss m) {
    switch (m) {
        case SpanMiss::New:           return "new";
        case SpanMiss::Changed:       return "changed";
        case SpanMiss::Moved:         return "moved";
        case SpanMiss::Clip:          return "clip";
        case SpanMiss::Scrolled:      return "scrolled";
        case SpanMiss::Context:       return "context";
        case SpanMiss::LayerBreak:    return "layerBreak";
        case SpanMiss::Control:       return "control";
        case SpanMiss::Video:         return "video";
        case SpanMiss::Terminal:      return "terminal";
        case SpanMiss::AnimatedImage: return "animatedImage";
        case SpanMiss::PendingImage:  return "pendingImage";
        case SpanMiss::SvgReference:  return "svgReference";
        case SpanMiss::MotionPath:    return "motionPath";
        case SpanMiss::Count:         break;
    }
    return "?";
}

namespace {

// On unless a test turned it off (setPaintCacheEnabled) to record a pass
// from scratch.
std::atomic<bool> g_cacheEnabled{true};

// An element whose paint holds another element's: a span of its own is
// worth keeping. A leaf paints inline into the span around it.
bool isSpanCandidate(const dom::Element* elem) {
    if (elem->hasShadow()) return true;
    for (const dom::Node* n : elem->childNodes())
        if (n->nodeType() == dom::NodeType::Element) return true;
    return false;
}

uint64_t mixHash(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h;
}

// Spans kept unused this many passes are dropped (a span reused whole keeps
// its inner spans untouched, so this is also how long an unchanged subtree's
// inner spans survive it).
constexpr uint64_t kPruneAge = 120;

}  // namespace

bool DrawTraversal::paintCacheEnabled() {
    return g_cacheEnabled.load(std::memory_order_relaxed);
}

void DrawTraversal::setPaintCacheEnabled(bool on) {
    g_cacheEnabled.store(on, std::memory_order_relaxed);
}

PaintCache* DrawTraversal::beginPaintCache(dom::Element* root) {
    contextFlushed_ = false;
    if (!recorder_ || !recorder_->buffer() || !root || !paintCacheEnabled()) return nullptr;

    PaintCacheContext ctx;
    ctx.viewportW = viewportW_;
    ctx.viewportH = viewportH_;
    ctx.viewportTop = viewportTop_;
    ctx.basePath = basePath_;
    ctx.terminalLayers = terminalLayers_;
    ctx.shellClientWindows = shellClientWindows_;
    ctx.fontGeneration = render::fontGeneration();
    ctx.snapScale = snapScale_;
    if (dom::Document* doc = root->document(); doc && doc->documentElement() == root)
        for (const dom::Element* e : doc->topLayerPainted())
            ctx.topLayerHash = mixHash(ctx.topLayerHash, reinterpret_cast<uintptr_t>(e));
    if (shellClientWindows_ && clientSlots_)
        for (const auto& s : *clientSlots_)
            ctx.frameHash = mixHash(ctx.frameHash, reinterpret_cast<uintptr_t>(s.frame));

    auto& slot = caches_[static_cast<int>(promotedElements_ ? paintMode_ : PaintMode::All)][root];
    if (!slot || slot->rootNodeId != root->nodeId()) {
        slot = std::make_unique<PaintCache>();
        slot->rootNodeId = root->nodeId();
        slot->context = ctx;
    } else if (!(slot->context == ctx)) {
        slot->entries.clear();
        slot->context = ctx;
        contextFlushed_ = true;
    }
    ++slot->draws;
    return slot.get();
}

void DrawTraversal::prunePaintCache(PaintCache& cache) {
    if (cache.draws - cache.lastPruneDraw < kPruneAge) return;
    cache.lastPruneDraw = cache.draws;
    for (auto it = cache.entries.begin(); it != cache.entries.end();) {
        if (cache.draws - it->second.lastDraw > kPruneAge) it = cache.entries.erase(it);
        else ++it;
    }
}

void DrawTraversal::drawElementContent(dom::Element* elem, float offsetX, float offsetY) {
    if (!activeCache_ || !elem || !isSpanCandidate(elem)) {
        paintElement(elem, offsetX, offsetY);
        return;
    }
    PaintCache& cache = *activeCache_;

    SpanKey key;
    key.offX = offsetX;
    key.offY = offsetY;
    key.rootX = rootOffsetX_;
    key.rootY = rootOffsetY_;
    key.clipped = currentClipRect(key.clipX, key.clipY, key.clipW, key.clipH);
    key.skipWrap = scRootSkipWrap_.count(elem) != 0;
    key.scrollX = elem->scrollLeftValue();
    key.scrollY = elem->scrollTopValue();
    key.snapX = (offsetX + snapOriginX_) * snapScale_;
    key.snapY = (offsetY + snapOriginY_) * snapScale_;
    key.snapScale = snapScale_;

    SpanMiss miss = contextFlushed_ ? SpanMiss::Context : SpanMiss::New;
    auto it = cache.entries.find(elem);
    SpanEntry* entry = nullptr;
    if (it != cache.entries.end() && it->second.nodeId == elem->nodeId()) {
        entry = &it->second;
        if (entry->volatileReason != SpanMiss::Count) miss = entry->volatileReason;
        else if (elem->paintStamp() >= entry->epoch) miss = SpanMiss::Changed;
        else if (entry->readsParent && elem->parentElement() &&
                 elem->parentElement()->paintStamp() >= entry->epoch)
            miss = SpanMiss::Changed;
        else if (key.scrollX != entry->key.scrollX || key.scrollY != entry->key.scrollY) miss = SpanMiss::Scrolled;
        else if (!key.fitsIn(entry->key)) miss = SpanMiss::Clip;
        else if (entry->snapped && !key.sameSnapGrid(entry->key)) miss = SpanMiss::Clip;
        else if (entry->pinned && (!key.sameOrigin(entry->key) || key.rootX != entry->key.rootX ||
                                   key.rootY != entry->key.rootY))
            miss = SpanMiss::Moved;
        else {
            entry->lastDraw = cache.draws;
            if (entry->pinned) spanPinned_ = true;    // viewport-pinned paint carries up
            if (entry->snapped) spanSnapped_ = true;  // the span round it holds it too
            if (key.sameOrigin(entry->key)) {
                recorder_->recordSpan(entry->buffer);
            } else {
                // Recorded where the box stood before a scroll (the
                // document's or an ancestor scroller's) moved it: the same
                // paint, moved as far as its origin moved.
                recorder_->save();
                recorder_->translate(key.dx(entry->key), key.dy(entry->key));
                recorder_->recordSpan(entry->buffer);
                recorder_->restore();
                ++cacheStats_.reusedScrolled;
            }
            ++cacheStats_.reused;
            return;
        }
    }
    ++cacheStats_.recorded;
    ++cacheStats_.misses[static_cast<size_t>(miss)];

    // Into a buffer of its own: the old one's when nothing else holds it
    // (no recording above it still replays it), else a fresh one.
    std::shared_ptr<render::CommandBuffer> buf;
    if (entry && entry->buffer && entry->buffer.use_count() == 1) {
        buf = std::move(entry->buffer);
        buf->clear();
    } else {
        buf = std::make_shared<render::CommandBuffer>();
    }
    render::CommandBuffer* outer = recorder_->buffer();
    const SpanMiss outerVolatile = std::exchange(spanVolatile_, SpanMiss::Count);
    const bool outerPinned = std::exchange(spanPinned_, false);
    const bool outerSnapped = std::exchange(spanSnapped_, false);
    const bool outerReadsParent = std::exchange(spanReadsParent_, false);
    buf->setOwnerId(elem->nodeId());
    recorder_->setBuffer(buf.get());
    paintElement(elem, offsetX, offsetY);
    recorder_->setBuffer(outer);
    const SpanMiss ownVolatile = spanVolatile_;
    spanVolatile_ = outerVolatile != SpanMiss::Count ? outerVolatile : ownVolatile;
    const bool ownPinned = spanPinned_;
    spanPinned_ = outerPinned || ownPinned;
    const bool ownSnapped = spanSnapped_;
    spanSnapped_ = outerSnapped || ownSnapped;
    const bool ownReadsParent = spanReadsParent_;
    spanReadsParent_ = outerReadsParent;
    recorder_->recordSpan(buf);

    if (!entry) entry = &cache.entries[elem];
    entry->nodeId = elem->nodeId();
    entry->key = key;
    entry->epoch = dom::Element::paintEpoch();
    entry->lastDraw = cache.draws;
    entry->volatileReason = ownVolatile;
    entry->pinned = ownPinned;
    entry->snapped = ownSnapped;
    entry->readsParent = ownReadsParent;
    entry->buffer = std::move(buf);
}

}  // namespace bro::layout
