#pragma once

// -----------------------------------------------------------------------------
// ShapedRun — the result of shaping one string with one font descriptor.
//
// Everything about glyphs lives behind this type. Glyph ids, glyph indices and
// HarfBuzz cluster values are implementation detail of bro::render and MUST NOT
// escape it: the layout, DOM and JS layers speak UTF-8 byte offsets (JS speaks
// UTF-16, converted at the binding boundary). The three query functions below
// are the whole public contract for turning bytes into geometry and back.
//
// Why that matters: with shaping, "the width of the first N bytes" is no longer
// the sum of the first N per-character advances — a ligature is one glyph for
// several bytes, kerning depends on the neighbour, and an Arabic letter's
// advance depends on whether it joins. Prefix measurement is therefore wrong by
// construction, and the cluster map is the only correct source of caret
// geometry.
//
// byteOffsetToX returns a *pair* of positions because under bidi a single
// logical offset at a direction boundary has two visual x positions — the
// trailing edge of the LTR run and the leading edge of the RTL run. Callers
// that only draw one caret can use `primary` and ignore the rest.
// -----------------------------------------------------------------------------

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>


#include "render/bidi.h"
#include "render/text_blob.h"

namespace bro::render {

class FontFallbackCache;

// TextDirection lives in bidi.h — it is the base direction a paragraph is
// resolved against, not a property of the shaper.

// CSS letter-spacing / word-spacing. Deliberately NOT part of the shaping
// cache key: spacing does not change which glyphs the shaper produces, only
// where they are placed. Shape once, then position with whatever spacing the
// caller has. (Applying letter-spacing before shaping would also be wrong —
// it must go between clusters, not between codepoints.)
struct Spacing {
    float letter = 0.0f;
    float word   = 0.0f;
    bool isZero() const { return letter == 0.0f && word == 0.0f; }
    bool operator==(const Spacing& o) const {
        return letter == o.letter && word == o.word;
    }
};

class ShapedRun {
public:
    // A caret position: an x offset from the run origin, plus which side of a
    // cluster it names. `isLeadingEdge` is the side the caret "belongs to" —
    // it is what disambiguates the two answers at a direction boundary and
    // what tells a renderer which way to draw a split caret.
    struct Caret {
        float x = 0.0f;
        bool  isLeadingEdge = true;
    };

    // One offset, up to two visual positions. `hasSecondary` is true only at a
    // direction boundary, where a single logical offset genuinely names two
    // places on the line: the trailing edge of the run that ends there and the
    // leading edge of the run that starts there. `primary` is whichever of the
    // two belongs to the paragraph's base direction.
    struct CaretPositions {
        Caret primary;
        Caret secondary;
        bool  hasSecondary = false;
    };

    // The byte extent of one cluster — the atomic unit for caret movement and
    // selection. A caret may sit at byteStart or byteEnd but never inside.
    struct ClusterSpan {
        std::size_t byteStart = 0;
        std::size_t byteEnd   = 0;
    };

    ShapedRun() = default;

    bool        empty()      const { return clusters_.empty(); }
    std::size_t glyphCount() const { return glyphs_.size(); }
    // Glyphs no face had after fallback: glyph 0 is .notdef in every font,
    // what draws as a tofu box.
    std::size_t missingGlyphCount() const {
        std::size_t n = 0;
        for (uint16_t g : glyphs_) n += (g == 0);
        return n;
    }
    std::string_view text()  const { return text_; }

    // The base direction this run was shaped against, and whether anything in
    // it resolved to a right-to-left level. `hasRtl` is false for the
    // overwhelming majority of runs and is what lets callers skip every
    // bidi-aware branch below.
    TextDirection baseDirection() const { return baseDirection_; }
    bool          hasRtl()        const { return hasRtl_; }

    // Total advance width. With spacing applied, letter-spacing lands between
    // clusters (n-1 gaps, never trailing) so the drawn extent matches the
    // layout box and centered text is not dragged leftward.
    float width(Spacing spacing = {}) const;

    // Where the glyphs leave a mark at their natural positions (no spacing),
    // relative to the origin of the run: outlines exactly, a glyph with
    // colours of its own by the pixels it lights.
    const gfx::Rect& bounds() const { return bounds_; }

    // --- byte-domain queries: the only sanctioned way out of glyph space ---

    /// Visual x for a caret sitting at `byteOffset`. Offsets inside a cluster
    /// snap to the cluster's leading edge; an offset past the end lands on the
    /// trailing edge of the last cluster in LOGICAL order, which for a
    /// right-to-left run is its left side.
    ///
    /// Snapping to the cluster edge is where this differs from Chromium, which
    /// steps by GRAPHEME and divides a ligature's advance among the graphemes
    /// inside it, so a caret can sit between the f and the i of an "fi". The
    /// difference is reachable: measured over ordinary English, Arial, Cambria,
    /// Georgia and Times New Roman produce no multi-character clusters at all,
    /// but Calibri turns "office fluffy first" into 14 clusters where the others
    /// make 19. Arabic lam-alef is the other everyday case.
    ///
    /// Not closed here, and the reason is availability rather than cost.
    /// Grapheme boundaries are UAX #29 data, and this build has none: the
    /// bidi-only SkUnicode has no break iterator, and libgrapheme is
    /// deliberately not vendored because its tables are generated at build time
    /// by host tools run over the UCD. Stepping by codepoint instead is not an
    /// approximation of grapheme stepping but a regression past it — it puts a
    /// caret between a base character and its combining mark, which is exactly
    /// what cluster stepping was introduced to stop. Getting a segmenter is
    /// build plumbing of the same shape as vendoring HarfBuzz was, and belongs
    /// with that kind of work rather than inside a change to text ordering.
    CaretPositions byteOffsetToX(std::size_t byteOffset, Spacing spacing = {}) const;

    /// Byte offset nearest to visual position `x`, snapped to a cluster
    /// boundary (never lands mid-ligature).
    std::size_t xToByteOffset(float x, Spacing spacing = {}) const;

    /// The cluster containing `byteOffset`. For a byte in the middle of a
    /// ligature this returns the whole ligature's extent.
    ClusterSpan clusterRange(std::size_t byteOffset) const;

    // The whole cluster map, in visual order. Glyph COUNT is reported (how
    // many glyphs a cluster fused into is exactly what a ligature assertion
    // needs); glyph ids and indices still do not escape.
    struct ClusterInfo {
        std::size_t byteStart = 0;
        std::size_t byteEnd   = 0;
        float       x         = 0.0f;  // pen x with `spacing` applied
        float       advance   = 0.0f;
        std::size_t glyphCount = 0;
        bool        rtl       = false;
    };
    std::vector<ClusterInfo> clusterList(Spacing spacing = {}) const;

    // --- rendering ---

    /// The glyphs in place, relative to the run's origin. Safe to hand to another thread (this is how RecordingRenderer
    /// gets shaping off the raster thread entirely). Returns null when empty.
    TextBlobRef makeBlob(Spacing spacing = {}) const;

    /// The glyph outlines, one entry per cluster in visual order: the
    /// cluster's glyphs as one path relative to its own pen position, with
    /// that pen x and its advance. Text painted as geometry (SVG text with a
    /// stroke or a paint server, glyphs placed along a textPath) goes through
    /// this; glyphs with no outline (colour bitmaps) contribute nothing.
    struct ClusterOutline {
        gfx::Path path;
        float  x = 0.0f;
        float  advance = 0.0f;
    };
    std::vector<ClusterOutline> clusterOutlines(Spacing spacing = {}) const;

private:
    friend class TextShapingEngine;

    // A maximal span of glyphs of one font and one bidi level.
    struct GlyphRun {
        gfx::Font      font;
        std::size_t first = 0;
        std::size_t count = 0;
        uint8_t     bidiLevel = 0;
    };

    // A shaper cluster: one or more glyphs produced by one or more source
    // bytes. Stored in visual order.
    struct Cluster {
        uint32_t byteStart  = 0;
        uint32_t byteEnd    = 0;
        uint32_t glyphFirst = 0;
        uint32_t glyphCount = 0;
        float    advance    = 0.0f;  // natural, unspaced
        bool     isWordSep  = false; // one U+0020 or U+00A0: CSS word-spacing
        bool     rtl        = false;
    };

    // Walk clusters in visual order, handing each its pen x with `spacing`
    // applied. `fn(clusterIndex, penX)`.
    template <typename Fn>
    void forEachClusterPen(Spacing spacing, Fn&& fn) const;

    // Rule L2 over this run's glyph runs. Runs are shaped in LOGICAL
    // order and laid out left to right, so an RTL sequence spanning more than
    // one run — two scripts, two fonts, a number inside Arabic — comes out
    // backwards until this permutes them and re-runs the pen.
    //
    // Runs here are finer than level runs (they also split on font and script),
    // which is harmless: L2 only reverses contiguous spans of equal-or-higher
    // level, so splitting a level run into adjacent equal-level entries gives
    // the same result as reordering the unsplit run.
    void reorderRunsVisually();

    // U+0009 survives only in preserved white space (pre / pre-wrap), where
    // CSS Text 3 §4.2 makes it advance to the next tab stop: a multiple of
    // tab-size (8) space advances. Fonts map the tab to .notdef, so each tab
    // glyph becomes the font's space glyph with its advance stretched to the
    // next stop. Stops are measured from this run's start: a preserved line is
    // one run from the line's start in the common case (a code block's text
    // node); a run that begins mid-line (after a highlighted span) measures
    // from its own start.
    void expandTabs(std::string_view cssFeatures);

    // text-autospace and text-spacing-trim, htmlayout's "cjk=" entry
    // (css/font_features.h): an eighth of an em between ideographs and other
    // letters or digits, and full-width punctuation set half as wide beside
    // other such punctuation. For text from left to right.
    void spaceIdeographs(std::string_view cssFeatures);

    // Finish construction: derive cluster table + bounds from the flat glyph
    // arrays the shaping filled in.
    void finalize();

    std::string            text_;
    std::vector<uint16_t> glyphs_;
    std::vector<gfx::Point>   positions_;  // per-glyph pen position (no spacing)
    std::vector<gfx::Point>   offsets_;    // per-glyph draw offset from the pen
    std::vector<float>     advances_;   // per-glyph x advance
    std::vector<uint32_t>  glyphClusters_;  // per-glyph source byte offset
    std::vector<gfx::Rect> ink_;        // per-glyph mark, about its own origin
    std::vector<GlyphRun>  runs_;
    std::vector<Cluster>   clusters_;
    gfx::Rect                 bounds_;
    float                  naturalWidth_ = 0.0f;
    TextDirection          baseDirection_ = TextDirection::LTR;
    bool                   hasRtl_ = false;
};

// -----------------------------------------------------------------------------
// TextShapingEngine — owns the shaper and a thread-affine shaped-run cache.
//
// Thread-affine by ownership, exactly like the existing fonts_/fallbackCache_:
// each renderer holds its own engine and never shares it, so the data plane
// stays lock-free by not being shared rather than by being synchronized.
//
// Caching here is frame-budget correctness, not optimization. Text measurement
// was already the dominant cost of a layout pass before shaping existed (see
// layout/shaped_text_metrics.h) and a HarfBuzz call is an order of magnitude
// more expensive than the 1:1 codepoint mapping it replaces.
// -----------------------------------------------------------------------------
class TextShapingEngine {
public:
    TextShapingEngine();
    ~TextShapingEngine();

    /// Shape (or fetch from cache) `utf8` with `primary`. `family` and `style`
    /// describe what was *asked for*, which the shaper needs to drive font
    /// fallback for codepoints the primary face lacks.
    ///
    /// The returned pointer is owned by the cache and is invalidated by the
    /// next call that misses (the cache clears rather than evicts). Use it and
    /// drop it; never store it across another shape().
    /// Returns nullptr only for empty input.
    ///
    /// `ligatures` selects the ligature features. NoCommon turns off
    /// `liga`/`clig`: callers ask for it when letter-spacing is in play (CSS
    /// letter-spacing inserts space *between characters*, which a ligature
    /// has fused into one indivisible glyph, so browsers suppress ligatures
    /// whenever letter-spacing is non-zero). None also turns off the
    /// contextual alternates and discretionary/historical ligatures (`calt`,
    /// `dlig`, `hlig`) coding fonts build their ligatures from: one glyph per
    /// character, what a terminal grid needs (FontRef::ligatures = false). It
    /// is a shaping input (it changes which glyphs come out) and so it belongs
    /// in the cache key — the spacing *amount* does not, and is applied to the
    /// positioned output instead.
    ///
    /// `features` is FontRef::features, the CSS-selected OpenType features
    /// ("tnum=1,zero=1"), applied over the whole run after the ligature
    /// toggles. A shaping input like `ligatures`, so it is in the key too;
    /// empty (nearly all text) shapes and caches exactly as without it.
    enum class Ligatures : uint8_t { Normal, NoCommon, None };
    const ShapedRun* shape(std::string_view utf8,
                           const gfx::Font& primary,
                           std::string_view family,
                           gfx::FontStyle style,
                           FontFallbackCache& fallback,
                           TextDirection direction = TextDirection::LTR,
                           Ligatures ligatures = Ligatures::Normal,
                           std::string_view features = {});
    /// The mode a draw asks for: letter-spacing turns common ligatures off,
    /// a font that wants none turns them all off.
    static Ligatures ligaturesFor(bool letterSpacing, bool fontLigatures) {
        return !fontLigatures ? Ligatures::None : letterSpacing ? Ligatures::NoCommon : Ligatures::Normal;
    }

    /// Drop everything. Renderers call this when a custom font is registered,
    /// since the same descriptor can resolve to a different face across that.
    void clear();

    // Instrumentation — cheap counters, read by benchmarks.
    uint64_t hits()   const { return hits_; }
    uint64_t misses() const { return misses_; }

private:
    struct Key {
        std::string   text;
        std::string   family;
        float         size;
        int           weight;
        bool          italic;
        TextDirection direction;
        Ligatures     ligatures;
        std::string   features;      // FontRef::features; empty for nearly all text
        bool          geometric;     // FontRef::geometric: unhinted advances and glyphs
        // Script is derived from the text itself and language is the page's,
        // which clears the cache when it changes (FontFaceList::language), so
        // neither adds information to this key. Note what is
        // NOT here: letter-spacing and word-spacing. Spacing does not change
        // which glyphs the shaper produces, so it must not multiply the cache.
        bool operator==(const Key& o) const {
            return size == o.size && weight == o.weight && italic == o.italic &&
                   direction == o.direction && ligatures == o.ligatures &&
                   geometric == o.geometric && text == o.text && family == o.family && features == o.features;
        }
    };
    struct KeyHash {
        std::size_t operator()(const Key& k) const noexcept;
    };

    // Same clear-don't-evict policy as the layout metrics cache: a document
    // that measures unboundedly many distinct strings (a log, a text field
    // being typed into) must not grow this forever, and LRU bookkeeping on
    // every hit would cost more than the occasional refill.
    static constexpr std::size_t kMaxEntries = 1 << 15;

    std::unordered_map<Key, std::unique_ptr<ShapedRun>, KeyHash> cache_;
    uint64_t hits_ = 0;
    uint64_t misses_ = 0;

    struct Fonts;  // as HarfBuzz sees them, and its buffer
    std::unique_ptr<Fonts> fonts_;
    void shapeInto(ShapedRun& run, const gfx::Font& primary, gfx::FontStyle style, FontFallbackCache& fallback,
                   Ligatures ligatures, std::string_view cssFeatures);
};

} // namespace bro::render
