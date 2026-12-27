#pragma once

#include "layout/box.h"
#include "render/renderer.h"
#include "render/bidi.h"
#include "render/font_family.h"
#include "render/font_request.h"
#include "render/math_font.h"
#include "render/shaped_run.h"
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <vector>

namespace bro::layout {

// Implements htmlayout::layout::TextMetrics by building a render::FontRef from
// the layout-supplied family/size/weight and forwarding to the Renderer.
// The renderer caches by descriptor internally — no separate handle table.
class ShapedTextMetrics : public htmlayout::layout::TextMetrics {
public:
    explicit ShapedTextMetrics(render::Renderer* renderer)
        : renderer_(renderer) {}

    float measureWidth(std::string_view text,
                       std::string_view fontFamily,
                       float fontSize,
                       std::string_view fontWeight) override {
        auto tm = measure(text, fontFamily, fontSize, fontWeight);
        return tm.width;
    }

    float lineHeight(std::string_view fontFamily,
                     float fontSize,
                     std::string_view fontWeight) override {
        // Empty-text measureText returns just the font's vertical metrics —
        // the renderer pulls these straight from the font, no glyph
        // shaping needed.
        auto tm = measure("", fontFamily, fontSize, fontWeight);
        // CSS line-height: normal = ascent + descent + leading, with each
        // component rounded to an integer independently — Blink rounds
        // the ascent, descent and leading per component in
        // SimpleFontData::PlatformInit, so 16px Arial is 14 + 3 + 1 = 18,
        // not round(14.48 + 3.39 + 0.52) (which happens to agree) — the
        // per-component form is exact for all sizes.
        float h = std::round(tm.ascent) + std::round(tm.descent) + std::round(tm.leading);
        return h > 0 ? h : fontSize * 1.2f;
    }

    float naturalHeight(std::string_view fontFamily,
                        float fontSize,
                        std::string_view fontWeight) override {
        auto tm = measure("", fontFamily, fontSize, fontWeight);
        // Text-run rect height is the font box without line gap: Blink
        // reports round(ascent) + round(descent) (17 for 16px Arial, where
        // line-height: normal is 18 with the gap).
        float h = std::round(tm.ascent) + std::round(tm.descent);
        return h > 0 ? h : lineHeight(fontFamily, fontSize, fontWeight);
    }

    float ascent(std::string_view fontFamily,
                 float fontSize,
                 std::string_view fontWeight) override {
        auto tm = measure("", fontFamily, fontSize, fontWeight);
        // Blink rounds the font ascent to an integer;
        // baselines land on integral offsets from the line top.
        float a = std::round(tm.ascent);
        // Fall back to the interface default's 80% heuristic if the backend
        // gave nothing usable.
        if (a <= 0) return 0.8f * lineHeight(fontFamily, fontSize, fontWeight);
        return a;
    }

    float xHeight(std::string_view fontFamily,
                  float fontSize,
                  std::string_view fontWeight) override {
        auto tm = measure("", fontFamily, fontSize, fontWeight);
        // Real x-height from the font (unrounded, matching Blink).
        // Fonts that don't report one fall back to the CSS 0.5em ratio.
        return tm.xHeight > 0 ? tm.xHeight : 0.5f * fontSize;
    }

    // The top of an H above the baseline.
    float capHeight(std::string_view fontFamily,
                    float fontSize,
                    std::string_view fontWeight) override {
        const render::ShapedRun* run = shaped("H", fontFamily, fontSize, fontWeight);
        const float top = run ? -run->bounds().top : 0.0f;
        return top > 0 ? top : 0.7f * fontSize;
    }

    std::shared_ptr<const htmlayout::layout::math::MathFont> mathFont(std::string_view fontFamily, float fontSize,
                                                                      std::string_view fontWeight) override {
        if (renderer_->fontGeneration() != mathGeneration_ || mathFonts_.size() >= 256) {
            mathFonts_.clear();
            mathGeneration_ = renderer_->fontGeneration();
        }
        const render::FontRef ref = makeRef(fontFamily, fontSize, fontWeight);
        auto& font = mathFonts_[Key{{}, std::string{ref.family}, ref.size, ref.weight, std::string{ref.features}}];
        if (!font) {
            const render::FontFaces faces = renderer_->fontFaces();
            gfx::FontStyle style;
            style.weight = ref.weight;
            style.italic = ref.italic;
            font = std::make_shared<render::MathFont>(
                render::resolveFont(ref.family, ref.size, style, faces.get(), /*geometric=*/true, ref.features));
        }
        return font;
    }

    // --- caret geometry, answered from the shaper's cluster map -------------
    //
    // A run that could not be shaped (empty text) answers with the interface
    // default.

    bool clusterAware() const override { return true; }

    CaretXPair caretXAtOffset(std::string_view text, int byteOffset,
                              std::string_view fontFamily, float fontSize,
                              std::string_view fontWeight) override {
        const render::ShapedRun* run = shaped(text, fontFamily, fontSize, fontWeight);
        if (!run) {
            return TextMetrics::caretXAtOffset(text, byteOffset, fontFamily,
                                               fontSize, fontWeight);
        }
        const int n = static_cast<int>(text.size());
        const std::size_t off =
            static_cast<std::size_t>(byteOffset < 0 ? 0 : (byteOffset > n ? n : byteOffset));
        auto cp = run->byteOffsetToX(off);
        CaretXPair out;
        out.primary = {cp.primary.x, cp.primary.isLeadingEdge};
        out.secondary = {cp.secondary.x, cp.secondary.isLeadingEdge};
        out.hasSecondary = cp.hasSecondary;
        return out;
    }

    // Visual bands for a logical byte range, straight off the cluster map.
    //
    // Every cluster whose bytes fall in the range contributes its own box;
    // the boxes are then merged where they touch. In left-to-right text they
    // all merge into one. In bidi text they merge into one band per direction
    // run, which is the answer a pair of caret positions cannot express — for
    // a wholly RTL range both carets sit on the same leading edge.
    std::vector<SelBox> selectionBoxes(std::string_view text,
                                       int startByte, int endByte,
                                       std::string_view fontFamily,
                                       float fontSize,
                                       std::string_view fontWeight) override {
        const render::ShapedRun* run = shaped(text, fontFamily, fontSize, fontWeight);
        if (!run) {
            return TextMetrics::selectionBoxes(text, startByte, endByte,
                                               fontFamily, fontSize, fontWeight);
        }
        std::vector<SelBox> out;
        if (endByte <= startByte) return out;

        struct Span { float left, right; bool rtl; };
        std::vector<Span> spans;
        for (const auto& c : run->clusterList()) {
            if (static_cast<int>(c.byteEnd) <= startByte ||
                static_cast<int>(c.byteStart) >= endByte) continue;
            spans.push_back({c.x, c.x + c.advance, c.rtl});
        }
        if (spans.empty()) return out;

        std::sort(spans.begin(), spans.end(),
                  [](const Span& a, const Span& b) { return a.left < b.left; });
        Span cur = spans.front();
        for (std::size_t i = 1; i < spans.size(); ++i) {
            // Touching or overlapping clusters of the SAME direction are one
            // band; a direction change starts a new one even where they meet.
            // The epsilon absorbs the sub-pixel gap adjacent advances leave.
            if (spans[i].rtl == cur.rtl && spans[i].left <= cur.right + 0.01f) {
                cur.right = std::max(cur.right, spans[i].right);
            } else {
                out.push_back({cur.left, cur.right - cur.left, cur.rtl});
                cur = spans[i];
            }
        }
        out.push_back({cur.left, cur.right - cur.left, cur.rtl});
        return out;
    }

    // Sum the advances of every cluster the byte range covers. A length, not a
    // difference of positions, so it is right in both directions and the words
    // on a line sum to the line.
    float advanceBetween(std::string_view text, int startByte, int endByte,
                         std::string_view fontFamily, float fontSize,
                         std::string_view fontWeight) override {
        const render::ShapedRun* run = shaped(text, fontFamily, fontSize, fontWeight);
        if (!run) {
            return TextMetrics::advanceBetween(text, startByte, endByte,
                                               fontFamily, fontSize, fontWeight);
        }
        if (endByte <= startByte) return 0.0f;
        float total = 0.0f;
        for (const auto& c : run->clusterList()) {
            if (static_cast<int>(c.byteEnd) <= startByte ||
                static_cast<int>(c.byteStart) >= endByte) continue;
            total += c.advance;
        }
        return total;
    }

    int offsetAtCaretX(std::string_view text, float x,
                       std::string_view fontFamily, float fontSize,
                       std::string_view fontWeight) override {
        const render::ShapedRun* run = shaped(text, fontFamily, fontSize, fontWeight);
        if (!run) {
            return TextMetrics::offsetAtCaretX(text, x, fontFamily, fontSize, fontWeight);
        }
        return static_cast<int>(run->xToByteOffset(x));
    }

    ClusterSpan clusterRangeAt(std::string_view text, int byteOffset,
                               std::string_view fontFamily, float fontSize,
                               std::string_view fontWeight) override {
        const render::ShapedRun* run = shaped(text, fontFamily, fontSize, fontWeight);
        if (!run) {
            return TextMetrics::clusterRangeAt(text, byteOffset, fontFamily,
                                               fontSize, fontWeight);
        }
        const int n = static_cast<int>(text.size());
        const std::size_t off =
            static_cast<std::size_t>(byteOffset < 0 ? 0 : (byteOffset > n ? n : byteOffset));
        auto cr = run->clusterRange(off);
        return {static_cast<int>(cr.byteStart), static_cast<int>(cr.byteEnd)};
    }

    // --- Bidi ---------------------------------------------------------------
    //
    // Layout reorders a line's runs; resolving what level each run is at needs
    // the Unicode bidi character classes, which live down in bro::render. This
    // is the whole of the connection between the two.

    bool bidiAware() const override { return true; }

    void bidiLevels(std::string_view text, bool rtlBase,
                    std::vector<uint8_t>& out) override {
        // A line's text is rebuilt and re-resolved on every layout pass, and a
        // paragraph of plain Latin is the overwhelmingly common case, so the
        // trivially-LTR scan in front of this matters: it turns the whole thing
        // into one pass over the bytes with no allocation and no ICU call.
        if (!rtlBase && render::bidi::isTriviallyLtr(text)) {
            out.assign(text.size(), 0);
            return;
        }
        const auto para = render::bidi::resolveParagraph(
            text, rtlBase ? render::bidi::BaseDirection::RTL
                          : render::bidi::BaseDirection::LTR);
        out = para.levels;
    }

private:
    // Shape through the renderer's own cache. The returned run is owned by that
    // cache and dies at the next shape() that misses, so every use is
    // immediate and nothing here holds on to one.
    const render::ShapedRun* shaped(std::string_view text, std::string_view family,
                                    float size, std::string_view weight) {
        if (text.empty()) return nullptr;
        measureCalls++;
        return renderer_->shapeText(text, makeRef(family, size, weight));
    }

    // The one place every metric this class serves reaches the renderer — so the
    // one place worth caching.
    //
    // Layout asks the same question over and over: the width of the same word in
    // the same font on every pass, the width of " " for every inter-word gap, the
    // vertical metrics of a font (an empty-string measure) for every line box it
    // builds. Shaping is a few microseconds a call and one pass over a busy
    // document makes tens of thousands of them, which is most of what a slow
    // layout pass is actually made of — measured on a 4k-element app, a single
    // relayout spent 15 of its 16ms here.
    //
    // Keyed on the exact inputs the interface takes, so a hit is exact, not an
    // approximation. Dropped whole when a custom font arrives, since the same
    // family can resolve to a different face across that.
    render::TextMetrics measure(std::string_view text, std::string_view family,
                                float size, std::string_view weight) {
        measureCalls++;
        render::FontRef ref = makeRef(family, size, weight);
        if (renderer_->fontGeneration() != fontGeneration_) {
            cache_.clear();
            fontGeneration_ = renderer_->fontGeneration();
        }
        Key key{std::string{text}, std::string{ref.family}, ref.size, ref.weight,
                std::string{ref.features}};
        if (auto it = cache_.find(key); it != cache_.end()) return it->second;

        render::TextMetrics tm = renderer_->measureText(text, ref);
        // A document that measures unboundedly many distinct strings (a running
        // log, a text field being typed into) must not grow this forever. Start
        // over rather than evict: the next pass re-measures only what it still
        // needs, and LRU bookkeeping on every hit would cost more than the
        // occasional refill.
        if (cache_.size() >= kMaxEntries) cache_.clear();
        cache_.emplace(std::move(key), tm);
        return tm;
    }

    struct Key {
        std::string text;
        std::string family;
        float size;
        int weight;
        std::string features;   // TextMetrics::fontFeatures; empty for nearly all
        bool operator==(const Key& o) const {
            return size == o.size && weight == o.weight &&
                   text == o.text && family == o.family && features == o.features;
        }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const {
            size_t h = std::hash<std::string_view>{}(k.text);
            auto mix = [&h](size_t v) { h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2); };
            mix(std::hash<std::string_view>{}(k.family));
            mix(std::hash<float>{}(k.size));
            mix(static_cast<size_t>(k.weight));
            if (!k.features.empty()) mix(std::hash<std::string_view>{}(k.features));
            return h;
        }
    };
    static constexpr size_t kMaxEntries = 1 << 16;
    std::unordered_map<Key, render::TextMetrics, KeyHash> cache_;
    uint64_t fontGeneration_ = 0;
    std::unordered_map<Key, std::shared_ptr<const render::MathFont>, KeyHash> mathFonts_;
    uint64_t mathGeneration_ = 0;

    render::FontRef makeRef(std::string_view family, float size,
                            std::string_view weight) {
        int w = 400;
        if (weight == "bold" || weight == "700") w = 700;
        else if (weight == "lighter" || weight == "100") w = 100;
        else if (weight == "200") w = 200;
        else if (weight == "300") w = 300;
        else if (weight == "500") w = 500;
        else if (weight == "600") w = 600;
        else if (weight == "800") w = 800;
        else if (weight == "900") w = 900;
        else if (weight == "normal" || weight.empty()) w = 400;
        else {
            std::string ws{weight};
            char* end = nullptr;
            long v = std::strtol(ws.c_str(), &end, 10);
            if (end != ws.c_str() && v > 0) w = static_cast<int>(v);
        }
        render::FontRef ref{
            family.empty() ? std::string_view{"Arial"} : family,
            size >= 0 ? size : 16.0f, w, false};
        // The features layout set for this box's text (FontFeatureScope), so a
        // tabular run measures as the tabular run DrawTraversal paints.
        ref.features = fontFeatures;
        ref.italic = render::readFontSlant(fontFeatures);
        return ref;
    }

    render::Renderer* renderer_;
};

} // namespace bro::layout
