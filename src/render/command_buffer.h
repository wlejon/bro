#pragma once

#include "render/draw_command.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "gfx/paint.h"
#include "render/text_blob.h"

namespace bro::render {

// A flat list of DrawCommands plus an arena for variable-length payloads
// referenced by (offset, len). Built on the main thread by RecordingRenderer
// after layout, consumed read-only on the raster thread by CommandReplayer.
//
// Two CommandBuffers ping-pong between threads: the back buffer is being
// recorded into while the front buffer is being replayed. Buffers are
// reusable across frames (clear()), they are not freed.
class CommandBuffer {
public:
    void clear() {
        cmds_.clear();
        arena_.clear();
        blobs_.clear();
        pictures_.clear();
        spans_.clear();
        ownerId_ = 0;
        hasBackdrop_ = false;
        hasBreak_ = false;
        layers_ = 0;
        boundsState_ = 0;
    }

    // The element a span was recorded for (its node id; 0 for a buffer that
    // is not a span): two recordings of one element are diffed against each
    // other for the damage between them (render/damage.h).
    void setOwnerId(uint64_t id) { ownerId_ = id; }
    uint64_t ownerId() const { return ownerId_; }
    // A backdrop filter was recorded here or in a span it holds: what it
    // shows depends on pixels anywhere under it, so no damage rect can
    // bound a change (render/damage.h).
    void noteBackdrop() { hasBackdrop_ = true; }
    bool hasBackdrop() const { return hasBackdrop_; }
    // Whether the surfaces split in it (a layer or surface break), in it or in
    // a span of it: put in or taken out, it changes more than what it paints.
    void noteBreak() { hasBreak_ = true; }
    bool hasBreak() const { return hasBreak_; }
    // A layer was recorded here or in a span it holds (its device is the
    // clip it opens under, and what it holds rasters against that device).
    void noteLayer() { ++layers_; }
    bool hasLayer() const { return layers_ > 0; }

    /// At a restore: a layer of alpha around one draw of one paint (a faded
    /// label, a dimmed fill, a vignette's gradient), under whatever saves,
    /// transforms and clips, is that draw with its alpha scaled, and no
    /// layer. The draw paints each pixel once, and a clip's coverage scales
    /// it the same either way, so it is the same picture; an offscreen layer
    /// is dearer to raster, and its device is the clip it opens under, so a
    /// damage pass that reaches it has to be whole (render/damage.h). True
    /// when folded: the restore is not recorded.
    bool foldLayerAlpha() {
        // Back from the end to the save this restore closes (a dozen
        // commands at most: a layer around one draw is short).
        const size_t n = cmds_.size();
        const size_t floor = n > 16 ? n - 16 : 0;
        // The draws: one, or a run of rect fills side by side (a background
        // drawn in pieces), with no state between them.
        size_t first = n, last = n;
        bool run = true;   // no state since the draws began (walking back)
        int depth = 0;
        for (size_t i = n; i-- > floor;) {
            const DrawCommand& c = cmds_[i];
            if (std::holds_alternative<Cmd_Restore>(c)) {
                ++depth;
                if (first != n) run = false;
            } else if (std::holds_alternative<Cmd_Save>(c)) {
                if (depth-- == 0) return false;   // it closes a save, not a layer
                if (first != n) run = false;
            } else if (const auto* layer = std::get_if<Cmd_SaveLayerAlpha>(&c)) {
                if (depth != 0 || first == n || !foldDraws(first, last, layer->alpha / 255.0f)) return false;
                cmds_.erase(cmds_.begin() + static_cast<std::ptrdiff_t>(i));
                --layers_;
                return true;
            } else if (std::holds_alternative<Cmd_Translate>(c) || std::holds_alternative<Cmd_Scale>(c) ||
                       std::holds_alternative<Cmd_Rotate>(c) || std::holds_alternative<Cmd_Concat>(c) ||
                       std::holds_alternative<Cmd_Concat4x4>(c) || std::holds_alternative<Cmd_SetClip>(c) ||
                       std::holds_alternative<Cmd_SetClipRRect>(c) || std::holds_alternative<Cmd_SetClipPolygon>(c)) {
                if (first != n) run = false;   // state the draws are under
            } else if (alphaScalable(c) && (first == n || run)) {
                if (last == n) last = i;
                first = i;
            } else {
                return false;   // a draw apart from the others, a layer of another kind, a break
            }
        }
        return false;
    }

    // render/damage.cpp's memo of this buffer's bounds in its own space
    // (main thread only, after the buffer is recorded): 0 not computed,
    // 1 bounded (boundsLTRB), 2 unbounded.
    mutable int boundsState_ = 0;
    mutable float boundsLTRB_[4] = {0, 0, 0, 0};

    void reserve(size_t cmdHint, size_t arenaHint) {
        cmds_.reserve(cmdHint);
        arena_.reserve(arenaHint);
    }

    // Append a command. Returns nothing; payload is moved into the variant.
    template <typename T>
    void append(T&& cmd) {
        cmds_.emplace_back(std::forward<T>(cmd));
    }

    // Copy `len` raw bytes into the arena. Returns the offset (in bytes) at
    // which they were placed. Caller stores (offset, len) inside the command.
    uint32_t pushBytes(const void* data, size_t len) {
        const uint32_t offset = static_cast<uint32_t>(arena_.size());
        if (len > 0) {
            const auto* p = reinterpret_cast<const std::byte*>(data);
            arena_.insert(arena_.end(), p, p + len);
        }
        return offset;
    }

    // Push a string view. Returns (offset, len).
    std::pair<uint32_t, uint32_t> pushString(std::string_view s) {
        return {pushBytes(s.data(), s.size()), static_cast<uint32_t>(s.size())};
    }

    // Push a span of trivially-copyable values. Returns (offset, count).
    // Aligns the arena offset to alignof(T) so spanAt<T> never binds a
    // misaligned reference when strings or smaller records precede it.
    template <typename T>
    std::pair<uint32_t, uint32_t> pushSpan(std::span<const T> items) {
        if (items.empty()) return {0, 0};
        constexpr size_t align = alignof(T);
        static_assert(align <= alignof(std::max_align_t), "CommandBuffer arena alignment exceeded");
        if constexpr (align > 1) {
            const size_t rem = arena_.size() % align;
            if (rem != 0) arena_.resize(arena_.size() + (align - rem), std::byte{0});
        }
        const uint32_t offset = pushBytes(items.data(), items.size_bytes());
        return {offset, static_cast<uint32_t>(items.size())};
    }

    // Shaped text is recorded as a TextBlob rather than as a string, so the
    // raster thread replays glyphs instead of re-shaping (see
    // RecordingRenderer::drawTextEx). Blobs are immutable and refcounted, so
    // holding them here is safe across the record/replay thread boundary; the
    // arena can't store them because it is raw POD bytes. The refs live until
    // the buffer is recycled for the next recording.
    uint32_t pushTextBlob(TextBlobRef blob) {
        blobs_.push_back(std::move(blob));
        return static_cast<uint32_t>(blobs_.size() - 1);
    }

    static constexpr uint32_t kNoTextBlob = 0xFFFFFFFFu;

    // Pictures (Renderer::drawPicture) are held by reference, like text
    // blobs: the entry keeps its pixels alive until the buffer is cleared,
    // so a replay on another thread reads them however long it takes.
    uint32_t pushPicture(gfx::ImageRef picture) {
        pictures_.push_back(std::move(picture));
        return static_cast<uint32_t>(pictures_.size() - 1);
    }

    // A span recorded into a buffer of its own (Cmd_ReplaySpan), held by
    // reference like a text blob. A span is never written again once
    // recorded, so this buffer and the cache that made it can share it, and
    // a replay on another thread reads it however long it takes.
    uint32_t pushSpanBuffer(std::shared_ptr<const CommandBuffer> span) {
        spans_.push_back(std::move(span));
        return static_cast<uint32_t>(spans_.size() - 1);
    }

    // ---- read-side accessors (replayer) ----

    const CommandBuffer* spanAt(uint32_t index) const {
        return index < spans_.size() ? spans_[index].get() : nullptr;
    }

    const TextBlob* textBlobAt(uint32_t index) const {
        return index < blobs_.size() ? blobs_[index].get() : nullptr;
    }
    const gfx::ImageRef& pictureAt(uint32_t index) const {
        static const gfx::ImageRef none;
        return index < pictures_.size() ? pictures_[index] : none;
    }

    const std::vector<DrawCommand>& commands() const { return cmds_; }

    std::string_view stringAt(uint32_t offset, uint32_t len) const {
        return {reinterpret_cast<const char*>(arena_.data() + offset), len};
    }

    template <typename T>
    std::span<const T> spanAt(uint32_t offset, uint32_t count) const {
        if (count == 0) return {};
        return {reinterpret_cast<const T*>(arena_.data() + offset), count};
    }

    const std::byte* bytesAt(uint32_t offset) const {
        return arena_.data() + offset;
    }

    size_t commandCount() const { return cmds_.size(); }
    size_t arenaSize()    const { return arena_.size(); }

private:
    // foldLayerAlpha's draws: one paint, each pixel painted once.
    static bool alphaScalable(const DrawCommand& c) {
        return std::holds_alternative<Cmd_DrawText>(c) || std::holds_alternative<Cmd_FillRect>(c) ||
               std::holds_alternative<Cmd_FillRoundRect>(c) || std::holds_alternative<Cmd_FillRoundRectRadii>(c) ||
               std::holds_alternative<Cmd_FillLinearGradient>(c) || std::holds_alternative<Cmd_FillRadialGradient>(c) ||
               std::holds_alternative<Cmd_FillConicGradient>(c);
    }
    // The rect a fill without antialiasing covers (a background's piece).
    static bool fillRect(const DrawCommand& c, float r[4]) {
        const auto set = [&](float x, float y, float w, float h) {
            r[0] = std::min(x, x + w), r[1] = std::min(y, y + h), r[2] = std::max(x, x + w), r[3] = std::max(y, y + h);
            return true;
        };
        if (const auto* d = std::get_if<Cmd_FillRect>(&c)) return set(d->x, d->y, d->w, d->h);
        if (const auto* d = std::get_if<Cmd_FillLinearGradient>(&c)) return set(d->x, d->y, d->w, d->h);
        if (const auto* d = std::get_if<Cmd_FillRadialGradient>(&c)) return set(d->x, d->y, d->w, d->h);
        if (const auto* d = std::get_if<Cmd_FillConicGradient>(&c)) return set(d->x, d->y, d->w, d->h);
        return false;
    }
    // One draw; or rect fills that do not overlap, so each pixel is still
    // painted once. Checked whole before any is changed.
    bool foldDraws(size_t first, size_t last, float k) {
        if (first != last) {
            if (last - first >= 8) return false;
            float rects[8][4];
            for (size_t i = first; i <= last; ++i) {
                float* r = rects[i - first];
                if (!fillRect(cmds_[i], r)) return false;
                for (size_t j = first; j < i; ++j) {
                    const float* o = rects[j - first];
                    if (r[0] < o[2] && o[0] < r[2] && r[1] < o[3] && o[1] < r[3]) return false;
                }
            }
        }
        for (size_t i = first; i <= last; ++i) scaleAlpha(cmds_[i], k);
        return true;
    }
    bool scaleAlpha(DrawCommand& c, float k) {
        bromath::Color* color = nullptr;
        uint32_t stopsOffset = 0, stopsLen = 0;
        if (auto* d = std::get_if<Cmd_DrawText>(&c)) color = &d->color;
        else if (auto* d = std::get_if<Cmd_FillRect>(&c)) color = &d->color;
        else if (auto* d = std::get_if<Cmd_FillRoundRect>(&c)) color = &d->color;
        else if (auto* d = std::get_if<Cmd_FillRoundRectRadii>(&c)) color = &d->color;
        else if (const auto* g = std::get_if<Cmd_FillLinearGradient>(&c)) stopsOffset = g->stopsOffset, stopsLen = g->stopsLen;
        else if (const auto* g = std::get_if<Cmd_FillRadialGradient>(&c)) stopsOffset = g->stopsOffset, stopsLen = g->stopsLen;
        else if (const auto* g = std::get_if<Cmd_FillConicGradient>(&c)) stopsOffset = g->stopsOffset, stopsLen = g->stopsLen;
        else return false;
        if (color) color->a *= k;
        // A gradient's stops are its own in the arena (recorded with it):
        // each at the alpha. The arena is bytes, so a stop is read and
        // written whole, unaligned.
        for (uint32_t s = 0; s < stopsLen; ++s) {
            std::byte* at = arena_.data() + stopsOffset + s * sizeof(ColorStop);
            ColorStop stop;
            std::memcpy(&stop, at, sizeof stop);
            stop.color.a *= k;
            std::memcpy(at, &stop, sizeof stop);
        }
        return true;
    }

    std::vector<DrawCommand>       cmds_;
    std::vector<std::byte>         arena_;
    std::vector<TextBlobRef>       blobs_;
    std::vector<gfx::ImageRef>     pictures_;
    std::vector<std::shared_ptr<const CommandBuffer>> spans_;
    uint64_t ownerId_ = 0;
    bool hasBackdrop_ = false;
    bool hasBreak_ = false;
    int layers_ = 0;
};

/// A piece of the promoted paint (layout::DrawTraversal::setPromotedPlaced):
/// a promoted element painted at rest, and how the compositor places it, or
/// (not `placed`) what is painted in after one, up to the next.
struct PlacedRecording {
    bool placed = true;
    uint64_t nodeId = 0;
    LayerPlacement place;
    CommandBuffer commands;
};

} // namespace bro::render
