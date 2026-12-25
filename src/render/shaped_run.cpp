#include "render/shaped_run.h"

#include "render/font_fallback.h"
#include "render/hb_font.h"

#include <bro_hb.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <vector>

namespace bro::render {

// ===========================================================================
// ShapedRun
// ===========================================================================

void ShapedRun::reorderRunsVisually() {
    hasRtl_ = false;
    for (const auto& r : runs_) {
        if (r.bidiLevel & 1) { hasRtl_ = true; break; }
    }
    // With no odd level anywhere, L2 has nothing to reverse — it reverses from
    // the highest level down to the lowest ODD one — so the answer is the
    // identity and there is no reason to ask for it.
    if (!hasRtl_ || runs_.size() < 2) return;

    std::vector<bidi::Level> levels;
    levels.reserve(runs_.size());
    for (const auto& r : runs_) levels.push_back(r.bidiLevel);

    const std::vector<int32_t> order = bidi::reorderVisual(levels);
    if (order.size() != runs_.size()) return;
    bool identity = true;
    for (std::size_t i = 0; i < order.size(); ++i) {
        if (order[i] != static_cast<int32_t>(i)) { identity = false; break; }
    }
    if (identity) return;

    // Rebuild the flat arrays in visual run order, re-running the pen so each
    // run starts where the previous one ended. A run's glyph positions are
    // relative to its own origin (its first glyph sits at the run's pen), so
    // rebasing is a single subtract-then-add per glyph.
    const std::size_t n = glyphs_.size();
    std::vector<uint16_t> g;   g.reserve(n);
    std::vector<gfx::Point>   p;   p.reserve(n);
    std::vector<gfx::Point>   o;   o.reserve(n);
    std::vector<float>     a;   a.reserve(n);
    std::vector<uint32_t>  c;   c.reserve(n);
    std::vector<gfx::Rect> ink; ink.reserve(n);
    std::vector<GlyphRun>  nr;  nr.reserve(runs_.size());

    float pen = 0.0f;
    for (const int32_t logical : order) {
        if (logical < 0 || static_cast<std::size_t>(logical) >= runs_.size()) continue;
        const GlyphRun& r = runs_[static_cast<std::size_t>(logical)];
        GlyphRun placed = r;
        placed.first = g.size();
        const float origin = r.count ? positions_[r.first].x : 0.0f;
        float advance = 0.0f;
        for (std::size_t k = 0; k < r.count; ++k) {
            const std::size_t s = r.first + k;
            g.push_back(glyphs_[s]);
            p.push_back(gfx::Point{positions_[s].x - origin + pen, positions_[s].y});
            o.push_back(offsets_[s]);
            a.push_back(advances_[s]);
            c.push_back(glyphClusters_[s]);
            ink.push_back(ink_[s]);
            advance += advances_[s];
        }
        nr.push_back(placed);
        pen += advance;
    }

    glyphs_        = std::move(g);
    positions_     = std::move(p);
    offsets_       = std::move(o);
    advances_      = std::move(a);
    glyphClusters_ = std::move(c);
    ink_           = std::move(ink);
    runs_          = std::move(nr);
}

namespace {

// The character at byte `at` of well-formed UTF-8.
uint32_t codePointAt(std::string_view s, std::size_t at) {
    const auto lead = static_cast<unsigned char>(s[at]);
    const std::size_t n = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
    uint32_t c = n == 1 ? lead : lead & (0x7Fu >> n);
    for (std::size_t k = 1; k < n && at + k < s.size(); ++k) c = c << 6 | (static_cast<unsigned char>(s[at + k]) & 0x3Fu);
    return c;
}

enum class Spaced : uint8_t { Other, Mark, Ideograph, Letter, Digit, Open, Close, Middle };

Spaced spacedAs(uint32_t c) {
    switch (c) {
        case 0x3008: case 0x300A: case 0x300C: case 0x300E: case 0x3010: case 0x3014: case 0x3016: case 0x3018:
        case 0x301A: case 0x301D: case 0xFF08: case 0xFF3B: case 0xFF5B: case 0xFF5F:
            return Spaced::Open;
        case 0x3001: case 0x3002: case 0x3009: case 0x300B: case 0x300D: case 0x300F: case 0x3011: case 0x3015:
        case 0x3017: case 0x3019: case 0x301B: case 0x301E: case 0x301F: case 0xFF09: case 0xFF0C: case 0xFF0E:
        case 0xFF3D: case 0xFF5D: case 0xFF60:
            return Spaced::Close;
        case 0x3000: case 0x30FB: return Spaced::Middle;
        case 0x30FC: return Spaced::Ideograph;
        default: break;
    }
    hb_unicode_funcs_t* const unicode = hb_unicode_funcs_get_default();
    const hb_unicode_general_category_t kind = hb_unicode_general_category(unicode, c);
    switch (kind) {
        case HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK:
        case HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK:
        case HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK:
            return Spaced::Mark;
        case HB_UNICODE_GENERAL_CATEGORY_LOWERCASE_LETTER:
        case HB_UNICODE_GENERAL_CATEGORY_UPPERCASE_LETTER:
        case HB_UNICODE_GENERAL_CATEGORY_TITLECASE_LETTER:
        case HB_UNICODE_GENERAL_CATEGORY_MODIFIER_LETTER:
        case HB_UNICODE_GENERAL_CATEGORY_OTHER_LETTER:
        case HB_UNICODE_GENERAL_CATEGORY_LETTER_NUMBER:
        case HB_UNICODE_GENERAL_CATEGORY_DECIMAL_NUMBER:
            break;
        default: return Spaced::Other;
    }
    const hb_script_t script = hb_unicode_script(unicode, c);
    if (script == HB_SCRIPT_HAN || script == HB_SCRIPT_HIRAGANA || script == HB_SCRIPT_KATAKANA) return Spaced::Ideograph;
    // The other wide letters and digits stand apart as they are.
    if (script == HB_SCRIPT_HANGUL || script == HB_SCRIPT_BOPOMOFO || script == HB_SCRIPT_YI || (c >= 0xFF00 && c <= 0xFFEF))
        return Spaced::Other;
    return kind == HB_UNICODE_GENERAL_CATEGORY_DECIMAL_NUMBER ? Spaced::Digit : Spaced::Letter;
}

}  // namespace

void ShapedRun::spaceIdeographs(std::string_view cssFeatures) {
    const std::size_t entry = cssFeatures.rfind("cjk=");
    if (entry == std::string_view::npos || entry + 4 >= cssFeatures.size() || glyphs_.empty()) return;
    // Ideographs, kana and their punctuation start with a byte from E2 on.
    if (std::none_of(text_.begin(), text_.end(), [](char c) { return static_cast<unsigned char>(c) >= 0xE2; })) return;
    for (const auto& r : runs_)
        if (r.bidiLevel & 1) return;
    const int asked = cssFeatures[entry + 4] - '0';
    const bool letters = asked & 1, digits = asked & 2, trims = asked & 4;

    float shift = 0.0f;
    Spaced before = Spaced::Other;
    std::size_t previous = 0;       // the first glyph of the character `before` is of
    float previousSize = 0.0f;
    for (const auto& r : runs_) {
        const float em = r.font.size;
        // Punctuation drawn in one half of a full-width glyph.
        const auto halves = [&](std::size_t g, bool leftHalf) {
            const gfx::Rect& ink = ink_[g];
            return advances_[g] > em * 0.95f && !ink.empty() && (leftHalf ? ink.right <= em * 0.6f : ink.left >= em * 0.4f);
        };
        for (std::size_t k = 0; k < r.count; ++k) {
            const std::size_t g = r.first + k;
            const uint32_t byte = glyphClusters_[g];
            const bool begins = g == 0 || glyphClusters_[g - 1] != byte;
            if (begins && byte < text_.size()) {
                const Spaced now = spacedAs(codePointAt(text_, byte));
                if (now == Spaced::Mark) {
                    positions_[g].x += shift;
                    continue;
                }
                const auto parts = [&](Spaced a, Spaced b) {
                    return a == Spaced::Ideograph && ((b == Spaced::Letter && letters) || (b == Spaced::Digit && digits));
                };
                if (g > 0 && (parts(before, now) || parts(now, before))) {
                    const float gap = 0.125f * em;
                    advances_[g - 1] += gap;
                    shift += gap;
                }
                const bool full = now == Spaced::Close || now == Spaced::Middle;
                if (trims && g > 0 && before == Spaced::Close && full && halves(previous, true)) {
                    advances_[previous] -= previousSize * 0.5f;
                    shift -= previousSize * 0.5f;
                }
                const bool beside = before == Spaced::Open || before == Spaced::Close || before == Spaced::Middle;
                if (trims && g > 0 && now == Spaced::Open && beside && halves(g, false)) {
                    positions_[g].x += shift;
                    offsets_[g].x -= em * 0.5f;
                    advances_[g] -= em * 0.5f;
                    shift -= em * 0.5f;
                    before = now;
                    previous = g;
                    previousSize = em;
                    continue;
                }
                before = now;
                previous = g;
                previousSize = em;
            }
            positions_[g].x += shift;
        }
    }
    naturalWidth_ += shift;
}

void ShapedRun::expandTabs(std::string_view cssFeatures) {
    if (text_.find('\t') == std::string::npos || glyphs_.empty()) return;
    // CSS tab-size: htmlayout's entry after the features, "tab=4" in spaces
    // or "tabpx=30".
    float spaces = 8.0f, px = -1.0f;
    if (const std::size_t at = cssFeatures.rfind("tab="); at != std::string_view::npos)
        spaces = std::strtof(std::string(cssFeatures.substr(at + 4)).c_str(), nullptr);
    else if (const std::size_t in = cssFeatures.rfind("tabpx="); in != std::string_view::npos)
        px = std::strtof(std::string(cssFeatures.substr(in + 6)).c_str(), nullptr);
    float shift = 0.0f;
    for (const auto& r : runs_) {
        const uint16_t space = r.font.glyph(U' ');
        const float spaceAdv = r.font.advance(space);
        const float stop = px >= 0.0f ? px : spaceAdv * spaces;
        for (std::size_t k = 0; k < r.count; ++k) {
            const std::size_t g = r.first + k;
            positions_[g].x += shift;
            const uint32_t byte = glyphClusters_[g];
            if (byte >= text_.size() || text_[byte] != '\t' || stop <= 0.0f) continue;
            const float x = positions_[g].x;
            float next = (std::floor(x / stop) + 1.0f) * stop;
            // A tab narrower than half a space jumps to the following stop.
            if (next - x < spaceAdv * 0.5f) next += stop;
            const float adv = next - x;
            shift += adv - advances_[g];
            advances_[g] = adv;
            glyphs_[g] = space;
            offsets_[g] = gfx::Point{0.0f, 0.0f};
            ink_[g] = {};
        }
    }
    naturalWidth_ += shift;
}

void ShapedRun::finalize() {
    clusters_.clear();
    bounds_ = {};
    if (glyphs_.empty()) return;

    // Group consecutive glyphs sharing a cluster value. Glyphs arrive in
    // VISUAL order (for an RTL run the cluster values descend), so this walk
    // produces clusters in visual order too.
    for (std::size_t i = 0; i < glyphs_.size();) {
        std::size_t j = i;
        const uint32_t cv = glyphClusters_[i];
        float adv = 0.0f;
        while (j < glyphs_.size() && glyphClusters_[j] == cv) {
            adv += advances_[j];
            ++j;
        }
        Cluster c;
        c.byteStart  = cv;
        c.byteEnd    = cv;  // patched below
        c.glyphFirst = static_cast<uint32_t>(i);
        c.glyphCount = static_cast<uint32_t>(j - i);
        c.advance    = adv;
        // The bidi level of the run this cluster's glyphs came from.
        for (const auto& r : runs_) {
            if (i >= r.first && i < r.first + r.count) { c.rtl = (r.bidiLevel & 1) != 0; break; }
        }
        clusters_.push_back(c);
        i = j;
    }

    // A cluster's byte extent runs to the next cluster start in LOGICAL order,
    // which is not the order they are stored in once anything is RTL. Sort a
    // copy of the starts and look each one up.
    std::vector<uint32_t> starts;
    starts.reserve(clusters_.size());
    for (const auto& c : clusters_) starts.push_back(c.byteStart);
    std::sort(starts.begin(), starts.end());
    starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
    const uint32_t textEnd = static_cast<uint32_t>(text_.size());
    for (auto& c : clusters_) {
        auto it = std::upper_bound(starts.begin(), starts.end(), c.byteStart);
        c.byteEnd = (it == starts.end()) ? textEnd : *it;
        const std::string_view of = std::string_view(text_).substr(c.byteStart, c.byteEnd - c.byteStart);
        c.isWordSep = of == " " || of == "\xC2\xA0";
    }

    for (std::size_t i = 0; i < glyphs_.size(); ++i) {
        const gfx::Point p = positions_[i] + offsets_[i];
        bounds_ = bounds_.join(ink_[i].offset(p.x, p.y));
    }
}

// Visit clusters in visual order with the pen x that `spacing` puts them at.
// Letter-spacing goes between clusters (never after the last, so the drawn
// extent matches the layout box and centered text is not dragged left);
// word-spacing widens a space cluster's own advance, matching CSS.
template <typename Fn>
void ShapedRun::forEachClusterPen(Spacing spacing, Fn&& fn) const {
    float extra = 0.0f;
    const std::size_t n = clusters_.size();
    for (std::size_t i = 0; i < n; ++i) {
        const Cluster& c = clusters_[i];
        const float penX = positions_[c.glyphFirst].x + extra;
        fn(i, penX, extra);
        if (c.isWordSep) extra += spacing.word;
        if (i + 1 != n)  extra += spacing.letter;
    }
}

float ShapedRun::width(Spacing spacing) const {
    if (clusters_.empty()) return 0.0f;
    float extra = 0.0f;
    for (std::size_t i = 0; i < clusters_.size(); ++i) {
        if (clusters_[i].isWordSep) extra += spacing.word;
        if (i + 1 != clusters_.size()) extra += spacing.letter;
    }
    return naturalWidth_ + extra;
}

ShapedRun::CaretPositions ShapedRun::byteOffsetToX(std::size_t byteOffset,
                                                   Spacing spacing) const {
    CaretPositions out;
    if (clusters_.empty()) return out;

    // Pen x of cluster `i`, and its spaced advance.
    auto geometry = [&](std::size_t i, float& penX, float& advance) {
        penX = 0.0f;
        forEachClusterPen(spacing, [&](std::size_t idx, float x, float) {
            if (idx == i) penX = x;
        });
        advance = clusters_[i].advance +
                  (clusters_[i].isWordSep ? spacing.word : 0.0f);
    };

    // Edge helpers. A cluster's LEADING edge is the side the reader arrives
    // from — its left for LTR, its right for RTL — and the trailing edge is
    // the other one.
    auto leadingEdge = [&](std::size_t i) {
        float penX = 0.0f, advance = 0.0f;
        geometry(i, penX, advance);
        return clusters_[i].rtl ? penX + advance : penX;
    };
    auto trailingEdge = [&](std::size_t i) {
        float penX = 0.0f, advance = 0.0f;
        geometry(i, penX, advance);
        return clusters_[i].rtl ? penX : penX + advance;
    };

    // A caret at `byteOffset` is named by up to two clusters: the one that
    // ENDS there (caret on its trailing edge) and the one that STARTS there
    // (caret on its leading edge). In unidirectional text both land on the
    // same x and there is nothing to choose between them. At a direction
    // boundary they are different places on the line and BOTH are real — that
    // is the whole reason this returns a pair. Looking only for the cluster
    // that *contains* the offset, as this used to, can only ever produce
    // leading edges, which leaves the trailing edge of an RTL run reachable
    // from no offset at all and collapses any range that ends there.
    bool haveBefore = false, haveAfter = false;
    std::size_t before = 0, after = 0;
    for (std::size_t i = 0; i < clusters_.size(); ++i) {
        if (clusters_[i].byteEnd == byteOffset)   { before = i; haveBefore = true; }
        if (clusters_[i].byteStart == byteOffset) { after  = i; haveAfter  = true; }
    }

    if (!haveBefore && !haveAfter) {
        // Strictly inside a cluster (a ligature, a combining sequence): snap to
        // its leading edge — there is no glyph geometry inside a ligature for a
        // caret to point at. Past the end of the text falls through to the
        // run's trailing edge.
        for (std::size_t i = 0; i < clusters_.size(); ++i) {
            const Cluster& c = clusters_[i];
            if (byteOffset <= c.byteStart || byteOffset >= c.byteEnd) continue;
            out.primary = {leadingEdge(i), true};
            return out;
        }
        // Past the end of the text: trailing edge of the last cluster in logical
        // order (right side for LTR, left side for RTL).
        std::size_t lastLogical = 0;
        for (std::size_t i = 1; i < clusters_.size(); ++i) {
            if (clusters_[i].byteEnd > clusters_[lastLogical].byteEnd) lastLogical = i;
        }
        out.primary = {trailingEdge(lastLogical), false};
        return out;
    }

    Caret fromAfter{haveAfter ? leadingEdge(after) : 0.0f, true};
    Caret fromBefore{haveBefore ? trailingEdge(before) : 0.0f, false};

    if (!haveBefore) { out.primary = fromAfter;  return out; }
    if (!haveAfter)  { out.primary = fromBefore; return out; }

    // Both exist. Visually adjacent clusters in the same direction are one
    // unidirectional boundary (even when letter-spacing inserts a gap between
    // them), never a bidi split. Zero-width boundaries at the same x also
    // collapse to one caret.
    const bool sameDirAdjacent =
        (clusters_[before].rtl == clusters_[after].rtl) &&
        (clusters_[before].rtl ? (before == after + 1) : (after == before + 1));
    if (sameDirAdjacent || std::fabs(fromAfter.x - fromBefore.x) < 1e-4f) {
        out.primary = fromAfter;
        return out;
    }

    // A genuine direction boundary. `primary` stays the leading edge of the
    // run starting here — selection geometry derives its rect edges from
    // primary, and a boundary offset there means "the extent of the text that
    // follows", not "where a caret with upstream affinity blinks". The newly
    // reachable answer is the trailing edge of the run that ends here, which
    // is what had no offset at all before; it goes in secondary, where a
    // caret-drawing caller can pick it up via affinity.
    out.primary      = fromAfter;
    out.secondary    = fromBefore;
    out.hasSecondary = true;
    return out;
}

std::size_t ShapedRun::xToByteOffset(float x, Spacing spacing) const {
    if (clusters_.empty()) return 0;
    if (std::isnan(x)) {
        const Cluster& first = clusters_.front();
        return first.rtl ? first.byteEnd : first.byteStart;
    }
    if (std::isinf(x)) {
        if (x < 0.0f) {
            const Cluster& first = clusters_.front();
            return first.rtl ? first.byteEnd : first.byteStart;
        }
        const Cluster& last = clusters_.back();
        return last.rtl ? last.byteStart : last.byteEnd;
    }
    std::size_t best = 0;
    float bestDist = std::numeric_limits<float>::max();
    bool bestContains = false;
    auto consider = [&](float edgeX, std::size_t byteOff, bool contains) {
        const float d = std::fabs(x - edgeX);
        if (d < bestDist || (d == bestDist && contains && !bestContains)) {
            bestDist = d;
            best = byteOff;
            bestContains = contains;
        }
    };
    forEachClusterPen(spacing, [&](std::size_t idx, float penX, float) {
        const Cluster& c = clusters_[idx];
        const float advance = c.advance + (c.isWordSep ? spacing.word : 0.0f);
        const bool contains = advance > 0.0f && x > penX && x < penX + advance;
        // Both edges of every cluster are candidate caret sites; snapping to
        // the nearest one is what keeps a caret out of the middle of a
        // ligature. When `x` lies strictly inside a cluster, prefer that
        // cluster's edges on an exact tie so an adjacent opposite-direction
        // run cannot hijack hits inside a bidi neighbor.
        consider(penX, c.rtl ? c.byteEnd : c.byteStart, contains);
        consider(penX + advance, c.rtl ? c.byteStart : c.byteEnd, contains);
    });
    return best;
}

ShapedRun::ClusterSpan ShapedRun::clusterRange(std::size_t byteOffset) const {
    if (byteOffset >= text_.size()) return {text_.size(), text_.size()};
    for (const auto& c : clusters_) {
        if (byteOffset >= c.byteStart && byteOffset < c.byteEnd) {
            return {c.byteStart, c.byteEnd};
        }
    }
    return {byteOffset, byteOffset};
}

std::vector<ShapedRun::ClusterInfo> ShapedRun::clusterList(Spacing spacing) const {
    std::vector<ClusterInfo> out;
    out.reserve(clusters_.size());
    forEachClusterPen(spacing, [&](std::size_t idx, float penX, float) {
        const Cluster& c = clusters_[idx];
        out.push_back(ClusterInfo{c.byteStart, c.byteEnd, penX,
                                  c.advance + (c.isWordSep ? spacing.word : 0.0f),
                                  c.glyphCount, c.rtl});
    });
    return out;
}

TextBlobRef ShapedRun::makeBlob(Spacing spacing) const {
    if (glyphs_.empty()) return nullptr;

    // Per-glyph x shift induced by spacing: constant within a cluster.
    std::vector<float> shift(glyphs_.size(), 0.0f);
    if (!spacing.isZero()) {
        forEachClusterPen(spacing, [&](std::size_t idx, float, float extra) {
            const Cluster& c = clusters_[idx];
            for (uint32_t g = 0; g < c.glyphCount; ++g) shift[c.glyphFirst + g] = extra;
        });
    }

    auto blob = std::make_shared<TextBlob>();
    blob->runs.reserve(runs_.size());
    for (const auto& r : runs_) {
        if (r.count == 0) continue;
        TextBlob::Run& run = blob->runs.emplace_back();
        run.font = r.font;
        run.glyphs.assign(glyphs_.begin() + static_cast<std::ptrdiff_t>(r.first),
                          glyphs_.begin() + static_cast<std::ptrdiff_t>(r.first + r.count));
        run.at.reserve(r.count);
        for (std::size_t g = r.first; g < r.first + r.count; ++g) {
            const gfx::Point p{positions_[g].x + shift[g] + offsets_[g].x, positions_[g].y + offsets_[g].y};
            run.at.push_back(p);
            blob->bounds = blob->bounds.join(ink_[g].offset(p.x, p.y));
        }
    }
    // A mask fitted to whole pixels reaches a little beyond the outline.
    if (!blob->bounds.empty()) blob->bounds = blob->bounds.outset(1, 1);
    return blob;
}

std::vector<ShapedRun::ClusterOutline> ShapedRun::clusterOutlines(Spacing spacing) const {
    std::vector<ClusterOutline> out;
    if (glyphs_.empty()) return out;
    // Which run (font) each glyph belongs to.
    std::vector<uint32_t> runOf(glyphs_.size(), 0);
    for (uint32_t r = 0; r < runs_.size(); ++r)
        for (std::size_t k = 0; k < runs_[r].count; ++k) runOf[runs_[r].first + k] = r;
    out.reserve(clusters_.size());
    forEachClusterPen(spacing, [&](std::size_t idx, float penX, float) {
        const Cluster& c = clusters_[idx];
        ClusterOutline co;
        co.x = penX;
        co.advance = c.advance + (c.isWordSep ? spacing.word : 0.0f);
        const float natural = positions_[c.glyphFirst].x;
        for (uint32_t k = 0; k < c.glyphCount; ++k) {
            const std::size_t g = c.glyphFirst + k;
            if (g >= glyphs_.size() || runOf[g] >= runs_.size()) continue;
            const gfx::Path p = runs_[runOf[g]].font.outline(glyphs_[g]);
            co.path.addPath(p, gfx::Matrix::translate(positions_[g].x - natural + offsets_[g].x,
                                                      positions_[g].y + offsets_[g].y));
        }
        out.push_back(std::move(co));
    });
    return out;
}

// ===========================================================================
// Shaping
// ===========================================================================

namespace {

hb_feature_t wholeRun(hb_tag_t tag, uint32_t value) {
    return {tag, value, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END};
}

// FontRef::features ("tnum=1,zero=1", htmlayout's canonical form) as
// features spanning the whole run. An entry that is not `tttt=<digits>` is
// skipped; the producer never writes one.
void appendCssFeatures(std::string_view list, std::vector<hb_feature_t>& out) {
    while (!list.empty()) {
        const std::size_t comma = list.find(',');
        const std::string_view entry = list.substr(0, comma);
        list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
        if (entry.size() < 6 || entry[4] != '=') continue;
        uint32_t value = 0;
        bool ok = true;
        for (char c : entry.substr(5)) {
            if (c < '0' || c > '9') { ok = false; break; }
            value = value * 10u + static_cast<uint32_t>(c - '0');
        }
        if (!ok) continue;
        out.push_back(wholeRun(HB_TAG(entry[0], entry[1], entry[2], entry[3]), value));
    }
}

struct ScriptRun {
    std::size_t end;
    hb_script_t script;
};

// `utf8` (well formed) in runs of one script. What belongs to no script or to
// its neighbour's (spaces, digits, marks) goes with the text before it, or at
// the start with what follows.
std::vector<ScriptRun> scriptRuns(std::string_view utf8) {
    hb_unicode_funcs_t* const unicode = hb_unicode_funcs_get_default();
    const auto weak = [](hb_script_t s) { return s == HB_SCRIPT_COMMON || s == HB_SCRIPT_INHERITED; };
    std::vector<ScriptRun> out;
    hb_script_t now = HB_SCRIPT_COMMON;
    for (std::size_t i = 0; i < utf8.size();) {
        const auto lead = static_cast<unsigned char>(utf8[i]);
        const std::size_t n = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
        uint32_t c = n == 1 ? lead : lead & (0x7Fu >> n);
        for (std::size_t k = 1; k < n && i + k < utf8.size(); ++k) c = c << 6 | (static_cast<unsigned char>(utf8[i + k]) & 0x3Fu);
        const hb_script_t s = hb_unicode_script(unicode, c);
        if (!weak(s) && s != now) {
            if (weak(now)) {
                now = s;
            } else {
                out.push_back({i, now});
                now = s;
            }
        }
        i += n;
    }
    out.push_back({utf8.size(), weak(now) ? HB_SCRIPT_COMMON : now});
    return out;
}

}  // namespace

// ===========================================================================
// TextShapingEngine
// ===========================================================================

std::size_t TextShapingEngine::KeyHash::operator()(const Key& k) const noexcept {
    std::size_t h = std::hash<std::string_view>{}(k.text);
    auto mix = [&h](std::size_t v) {
        h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    };
    mix(std::hash<std::string_view>{}(k.family));
    mix(std::hash<float>{}(k.size));
    mix(static_cast<std::size_t>(k.weight));
    mix(static_cast<std::size_t>(k.italic));
    mix(static_cast<std::size_t>(k.direction));
    mix(static_cast<std::size_t>(k.ligatures));
    mix(static_cast<std::size_t>(k.geometric));
    if (!k.features.empty()) mix(std::hash<std::string_view>{}(k.features));
    return h;
}

struct TextShapingEngine::Fonts {
    struct Same {
        bool operator()(const gfx::Font& a, const gfx::Font& b) const {
            return a.face == b.face && a.size == b.size && a.scaleX == b.scaleX && a.skewX == b.skewX &&
                   a.bold == b.bold && a.hint == b.hint;
        }
    };
    struct Hash {
        std::size_t operator()(const gfx::Font& f) const {
            return std::hash<const void*>{}(f.face.get()) * 31 + std::hash<float>{}(f.size) * 7 +
                   static_cast<std::size_t>(f.hint) * 2 + static_cast<std::size_t>(f.bold);
        }
    };
    static constexpr std::size_t kMost = 512;
    std::unordered_map<gfx::Font, std::unique_ptr<HbFont>, Hash, Same> made;
    hb_buffer_t* buffer = hb_buffer_create();
    std::vector<hb_feature_t> features;

    ~Fonts() { hb_buffer_destroy(buffer); }

    HbFont& of(const gfx::Font& font) {
        auto& slot = made[font];
        if (!slot) slot = std::make_unique<HbFont>(font);
        return *slot;
    }
};

TextShapingEngine::TextShapingEngine() : fonts_(std::make_unique<Fonts>()) {}
TextShapingEngine::~TextShapingEngine() = default;

void TextShapingEngine::clear() {
    cache_.clear();
    fonts_->made.clear();
}

const ShapedRun* TextShapingEngine::shape(std::string_view utf8,
                                          const gfx::Font& primary,
                                          std::string_view family,
                                          gfx::FontStyle style,
                                          FontFallbackCache& fallback,
                                          TextDirection direction,
                                          Ligatures ligatures,
                                          std::string_view cssFeatures) {
    if (utf8.empty()) return nullptr;

    std::string scratch;
    utf8 = ensureValidUtf8(utf8, scratch);

    Key key{std::string(utf8), std::string(family), primary.size, style.weight, style.italic,
            direction, ligatures, std::string(cssFeatures), primary.hint == gfx::Hint::None};
    if (auto it = cache_.find(key); it != cache_.end()) {
        ++hits_;
        return it->second.get();
    }
    ++misses_;

    auto run = std::make_unique<ShapedRun>();
    run->text_.assign(utf8);
    run->baseDirection_ = direction;
    shapeInto(*run, primary, style, fallback, ligatures, cssFeatures);
    run->spaceIdeographs(cssFeatures);
    run->expandTabs(cssFeatures);
    // Rule L2 before the clusters are found: they are taken in the order the
    // glyphs are stored, which is the visual one only then.
    run->reorderRunsVisually();
    run->finalize();

    ShapedRun* raw = run.get();
    if (cache_.size() >= kMaxEntries) cache_.clear();
    cache_.emplace(std::move(key), std::move(run));
    return raw;
}

void TextShapingEngine::shapeInto(ShapedRun& run, const gfx::Font& primary, gfx::FontStyle style,
                                  FontFallbackCache& fallback, Ligatures ligatures, std::string_view cssFeatures) {
    const std::string_view utf8 = run.text_;
    // Split on font coverage using the caller's FontFallbackCache, so repeated
    // fallbacks across DOM nodes (e.g. a Unicode grid) find their faces again
    // instead of asking the system per run.
    const std::vector<TextRun> fonts = splitTextForFallback(utf8, primary, style, fallback, smallCapsWanted(cssFeatures));
    if (fonts.empty()) return;

    std::vector<bidi::LevelRun> levels;
    if (run.baseDirection_ == TextDirection::LTR && bidi::isTriviallyLtr(utf8)) {
        levels.push_back({0, utf8.size(), 0});
    } else {
        levels = bidi::resolveParagraph(utf8, run.baseDirection_ == TextDirection::RTL ? bidi::BaseDirection::RTL
                                                                                      : bidi::BaseDirection::LTR)
                     .runs();
        if (levels.empty()) levels.push_back({0, utf8.size(), 0});
    }
    const std::vector<ScriptRun> scripts = scriptRuns(utf8);

    // CSS letter-spacing separates characters; a ligature has fused several
    // characters into one glyph with no seam to put space in. Browsers resolve
    // that by turning ligatures off, which also keeps the drawn extent equal to
    // the layout box (which counts characters). A terminal's grid
    // (Ligatures::None) also turns off what coding fonts build their ligatures
    // from: contextual alternates and the discretionary / historical sets.
    std::vector<hb_feature_t>& features = fonts_->features;
    features.clear();
    if (ligatures != Ligatures::Normal) {
        features.push_back(wholeRun(HB_TAG('l', 'i', 'g', 'a'), 0));
        features.push_back(wholeRun(HB_TAG('c', 'l', 'i', 'g'), 0));
    }
    if (ligatures == Ligatures::None) {
        features.push_back(wholeRun(HB_TAG('c', 'a', 'l', 't'), 0));
        features.push_back(wholeRun(HB_TAG('d', 'l', 'i', 'g'), 0));
        features.push_back(wholeRun(HB_TAG('h', 'l', 'i', 'g'), 0));
    }
    // CSS-selected features (font-variant-numeric / font-feature-settings)
    // last, so an explicit setting of a tag above wins as later features
    // do in HarfBuzz.
    const auto beforeCss = static_cast<std::ptrdiff_t>(features.size());
    appendCssFeatures(cssFeatures, features);
    // With a @font-face rule's own before the text's.
    std::vector<hb_feature_t> withFace;
    // A font lists its forms for scripts under the script of mathematics.
    const bool mathematical = cssFeatures.find("ssty=") != std::string_view::npos;

    if (fonts_->made.size() > Fonts::kMost) fonts_->made.clear();
    hb_buffer_t* const buffer = fonts_->buffer;
    // Fonts have forms of their letters for some languages (locl).
    const hb_language_t language = hb_language_from_string(primary.language.empty() ? "und" : primary.language.c_str(), -1);
    float pen = 0;
    std::size_t f = 0, l = 0, s = 0;
    for (std::size_t at = 0; at < utf8.size();) {
        while (f + 1 < fonts.size() && fonts[f].start + fonts[f].length <= at) ++f;
        while (l + 1 < levels.size() && levels[l].end <= at) ++l;
        while (s + 1 < scripts.size() && scripts[s].end <= at) ++s;
        std::size_t end = utf8.size();
        for (std::size_t e : {fonts[f].start + fonts[f].length, levels[l].end, scripts[s].end})
            if (e > at) end = std::min(end, e);

        HbFont& font = fonts_->of(fonts[f].font);
        if (!font.get()) return;
        hb_buffer_clear_contents(buffer);
        hb_buffer_set_content_type(buffer, HB_BUFFER_CONTENT_TYPE_UNICODE);
        // A letter and its marks are one cluster, and so is an emoji sequence:
        // no caret stands within and no letter-spacing goes there.
        hb_buffer_set_cluster_level(buffer, HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES);
        // The whole text, for what lies either side of the part to shape to
        // join it; clusters are places in the whole.
        hb_buffer_add_utf8(buffer, utf8.data(), static_cast<int>(utf8.size()), static_cast<unsigned>(at),
                           static_cast<int>(end - at));
        hb_buffer_set_direction(buffer, levels[l].isRtl() ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
        const hb_script_t script = scripts[s].script;
        const bool letters = script == HB_SCRIPT_COMMON || script == HB_SCRIPT_LATIN || script == HB_SCRIPT_GREEK;
        hb_buffer_set_script(buffer, mathematical && letters ? HB_SCRIPT_MATH : script);
        hb_buffer_set_language(buffer, language);
        hb_buffer_guess_segment_properties(buffer);
        const std::vector<hb_feature_t>* asked = &features;
        if (const std::string& own = fonts[f].font.face->features(); !own.empty()) {
            withFace.assign(features.begin(), features.begin() + beforeCss);
            appendCssFeatures(own, withFace);
            withFace.insert(withFace.end(), features.begin() + beforeCss, features.end());
            asked = &withFace;
        }
        hb_shape(font.get(), buffer, asked->data(), static_cast<unsigned>(asked->size()));

        unsigned count = 0;
        const hb_glyph_info_t* info = hb_buffer_get_glyph_infos(buffer, &count);
        const hb_glyph_position_t* place = hb_buffer_get_glyph_positions(buffer, &count);
        constexpr float kUnit = 1.0f / 65536.0f;
        run.runs_.push_back({fonts[f].font, run.glyphs_.size(), count, levels[l].level});
        for (unsigned k = 0; k < count; ++k) {
            const auto glyph = static_cast<uint16_t>(info[k].codepoint);
            const float advance = static_cast<float>(place[k].x_advance) * kUnit;
            run.glyphs_.push_back(glyph);
            run.positions_.push_back({pen, 0});
            run.offsets_.push_back({static_cast<float>(place[k].x_offset) * kUnit,
                                    static_cast<float>(-place[k].y_offset) * kUnit});
            run.advances_.push_back(advance);
            run.glyphClusters_.push_back(info[k].cluster);
            run.ink_.push_back(font.ink(glyph));
            pen += advance;
        }
        at = end;
    }
    run.naturalWidth_ = pen;
}

// ===========================================================================
// Drawing
// ===========================================================================

void drawTextBlob(gfx::Canvas& canvas, const TextBlob& blob, float x, float y, const gfx::Paint& paint) {
    if (blob.runs.empty()) return;
    std::vector<gfx::Point> at;
    for (const TextBlob::Run& run : blob.runs) {
        at.clear();
        for (const gfx::Point& p : run.at) at.push_back({p.x + x, p.y + y});
        gfx::drawGlyphs(canvas, run.font, run.glyphs, at, paint);
    }
}

} // namespace bro::render
