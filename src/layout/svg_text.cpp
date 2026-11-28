#include "layout/svg_text.h"
#include "layout/svg_common.h"
#include "dom/element.h"
#include "dom/text_node.h"
#include "render/renderer.h"

#include <include/core/SkMatrix.h>
#include <include/utils/SkParsePath.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>

namespace bro::layout {

using svgcommon::lower;
using svgcommon::attrOf;
using svgcommon::attrFloat;
using svgcommon::styleOr;
using svgcommon::styleFloat;

SvgPathMeasure::SvgPathMeasure(const std::string& d) {
    auto path = SkParsePath::FromSVGString(d.c_str());
    if (!path) return;
    SkContourMeasureIter it(*path, /*forceClosed=*/false);
    measure_ = it.next();
}

float SvgPathMeasure::length() const { return measure_ ? measure_->length() : 0.0f; }

bool SvgPathMeasure::place(float dist, SkPoint& pos, SkVector& tangent) const {
    if (!measure_ || dist < 0.0f || dist > measure_->length()) return false;
    return measure_->getPosTan(dist, &pos, &tangent);
}

namespace {

int parseWeight(const std::string& w) {
    if (w == "bold") return 700;
    if (w == "bolder") return 700;
    if (w == "lighter") return 300;
    if (w == "normal" || w.empty()) return 400;
    char* end = nullptr;
    long v = std::strtol(w.c_str(), &end, 10);
    if (end != w.c_str() && v > 0) return static_cast<int>(v);
    return 400;
}

SvgFont resolveFont(const dom::Element* el) {
    SvgFont f;
    std::string fam = styleOr(el, "font-family", "Arial");
    // Take the first family in the list and strip quotes/whitespace.
    if (auto comma = fam.find(','); comma != std::string::npos) fam = fam.substr(0, comma);
    size_t a = fam.find_first_not_of(" \t\"'");
    size_t b = fam.find_last_not_of(" \t\"'");
    f.family = (a == std::string::npos) ? "Arial" : fam.substr(a, b - a + 1);
    if (f.family.empty()) f.family = "Arial";
    f.size = styleFloat(el, "font-size", 16.0f);
    f.weight = parseWeight(styleOr(el, "font-weight", "400"));
    std::string st = styleOr(el, "font-style", "normal");
    f.italic = (st == "italic" || st == "oblique");
    return f;
}

// text-anchor -> 0 start, 1 middle, 2 end.
int anchorMode(const dom::Element* el) {
    std::string a = styleOr(el, "text-anchor", "start");
    if (a == "middle") return 1;
    if (a == "end") return 2;
    return 0;
}

// The base direction a <text> resolves against. `direction` is an inherited
// CSS property, so the cascade has already pushed the <text> element's value
// down to every <tspan>; reading it off whichever element owns the chunk gives
// the same answer as reading it off the root, and is right when a <tspan>
// overrides it.
render::TextDirection baseDirection(const dom::Element* el) {
    return styleOr(el, "direction", "ltr") == "rtl" ? render::TextDirection::RTL
                                                    : render::TextDirection::LTR;
}

// dominant-baseline / alignment-baseline -> downward baseline shift (user
// units) so the named baseline lands on the run's anchor y.
float baselineShift(const dom::Element* el, const SvgFont& font, SvgTextMeasurer& m) {
    std::string key = styleOr(el, "dominant-baseline", "auto");
    if (key == "auto" || key.empty()) key = styleOr(el, "alignment-baseline", "auto");
    if (key.empty() || key == "auto" || key == "alphabetic" || key == "baseline")
        return 0.0f;
    float asc = 0, desc = 0, xh = 0;
    m.vmetrics(font, asc, desc, xh);
    if (key == "middle" || key == "mathematical") return xh * 0.5f;
    if (key == "central") return (asc - desc) * 0.5f;
    if (key == "hanging" || key == "text-before-edge") return asc;
    if (key == "text-after-edge" || key == "ideographic") return -desc;
    return 0.0f;
}

bool isTextContainer(const std::string& tag) {
    return tag == "tspan" || tag == "a";
}

// Streaming SVG whitespace collapse (xml:space="default"): newlines removed,
// tabs->space, runs of space collapsed to one, leading space of the whole
// <text> trimmed. State is shared across sibling text nodes so a single inter-
// word space survives across element boundaries but never doubles.
std::string collapseWs(const std::string& in, bool& prevSpace, bool& any) {
    std::string out;
    bool local = prevSpace;   // is the char before `out` a space (or start)?
    for (char c : in) {
        if (c == '\n' || c == '\r') continue;
        bool ws = (c == ' ' || c == '\t');
        if (ws) {
            if (!local && any) { out += ' '; local = true; }
        } else {
            out += c;
            local = false;
            any = true;
        }
    }
    prevSpace = local;
    return out;
}

// One text chunk: the runs between two absolute-x resets. Anchoring and bidi
// reordering both operate on a whole chunk, because both need its full extent.
struct Chunk {
    size_t                firstRun = 0;
    int                   anchor = 0;
    render::TextDirection direction = render::TextDirection::LTR;
};

struct WalkState {
    SvgTextMeasurer& m;
    std::vector<SvgTextRun> runs;
    std::vector<Chunk> chunks;
    float cx = 0, cy = 0;
    bool prevSpace = true;   // trims leading whitespace
    bool any = false;
    const std::string* pathD = nullptr;   // inside a <textPath>
};

// The outermost <svg> around `el`: the scope its href ids resolve in.
const dom::Element* svgScopeOf(const dom::Element* el) {
    const dom::Element* scope = el;
    for (const dom::Element* p = el; p; p = p->parentElement())
        if (lower(p->tagName()) == "svg") scope = p;
    return scope;
}

void walk(const dom::Element* el, bool isRoot, WalkState& st);
void startChunk(WalkState& st, int anchor, render::TextDirection dir);

// <textPath>: its text is laid along the referenced path (or its own `path`),
// starting at startOffset, as a chunk of its own. Without a usable path its
// text is not rendered.
void walkTextPath(const dom::Element* tp, WalkState& st) {
    std::string d;
    if (const dom::Element* target = svgcommon::hrefTarget(tp, svgScopeOf(tp)))
        d = svgcommon::shapeToPathData(target);
    if (d.empty()) d = attrOf(tp, "path");
    if (d.empty()) return;
    SvgPathMeasure measure(d);
    if (!measure.valid()) return;

    float start = 0.0f;
    const std::string& so = attrOf(tp, "startOffset");
    if (!so.empty()) {
        char* end = nullptr;
        start = std::strtof(so.c_str(), &end);
        if (end != so.c_str() && *end == '%') start = start / 100.0f * measure.length();
    }
    const float saveX = st.cx, saveY = st.cy;
    const std::string* savePath = st.pathD;
    st.cx = start;
    st.cy = 0.0f;
    st.pathD = &d;
    startChunk(st, anchorMode(tp), baseDirection(tp));
    walk(tp, /*isRoot=*/false, st);
    // Text after the path continues from where the text before it ended,
    // in a chunk of its own.
    st.pathD = savePath;
    st.cx = saveX;
    st.cy = saveY;
    startChunk(st, anchorMode(tp->parentElement() ? tp->parentElement() : tp), baseDirection(tp));
}

void startChunk(WalkState& st, int anchor, render::TextDirection dir) {
    st.chunks.push_back(Chunk{st.runs.size(), anchor, dir});
}

// A text position attribute (x, y, dx, dy): a <length> whose em / ex
// resolve against the element's font (d3's axis labels use dy="0.71em"); the
// first value of a list.
float textLength(const dom::Element* el, const char* name, const SvgFont& font, float fallback = 0.0f) {
    const std::string& v = attrOf(el, name);
    if (v.empty()) return fallback;
    char* end = nullptr;
    float f = std::strtof(v.c_str(), &end);
    if (end == v.c_str()) return fallback;
    if (end[0] == 'e' && end[1] == 'm') return f * font.size;
    if (end[0] == 'e' && end[1] == 'x') return f * font.size * 0.5f;
    if (end[0] == 'p' && end[1] == 't') return f * 96.0f / 72.0f;
    if (end[0] == 'i' && end[1] == 'n') return f * 96.0f;
    if (end[0] == 'c' && end[1] == 'm') return f * 96.0f / 2.54f;
    if (end[0] == 'm' && end[1] == 'm') return f * 96.0f / 25.4f;
    return f;
}

void walk(const dom::Element* el, bool isRoot, WalkState& st) {
    std::string tag = lower(el->tagName());
    SvgFont font = resolveFont(el);
    render::TextDirection dir = baseDirection(el);

    bool hasX = !attrOf(el, "x").empty();
    bool hasY = !attrOf(el, "y").empty();
    if (isRoot) {
        if (hasX) st.cx = textLength(el, "x", font);
        if (hasY) st.cy = textLength(el, "y", font);
        startChunk(st, anchorMode(el), dir);
    } else {
        if (hasX) { st.cx = textLength(el, "x", font); startChunk(st, anchorMode(el), dir); }
        if (hasY) st.cy = textLength(el, "y", font);
    }
    st.cx += textLength(el, "dx", font);
    st.cy += textLength(el, "dy", font);

    float bshift = baselineShift(el, font, st.m);

    for (dom::Node* child : el->childNodes()) {
        if (child->nodeType() == dom::NodeType::Text) {
            auto* tn = static_cast<dom::TextNode*>(child);
            std::string t = collapseWs(tn->data(), st.prevSpace, st.any);
            if (t.empty()) continue;
            float w = st.m.advance(t, font, dir);
            float asc = 0, desc = 0, xh = 0;
            st.m.vmetrics(font, asc, desc, xh);
            SvgTextRun run;
            run.text = std::move(t);
            run.x = st.cx;
            run.baseline = st.cy + bshift;
            run.width = w;
            run.ascent = asc;
            run.descent = desc;
            run.styleEl = el;
            run.font = font;
            run.direction = dir;
            if (st.pathD) run.pathD = *st.pathD;
            st.runs.push_back(std::move(run));
            st.cx += w;
        } else if (child->nodeType() == dom::NodeType::Element) {
            auto* ce = static_cast<dom::Element*>(child);
            const std::string ctag = lower(ce->tagName());
            if (isTextContainer(ctag)) walk(ce, false, st);
            else if (ctag == "textpath" && !st.pathD) walkTextPath(ce, st);
        }
    }
}

// Reorder each chunk's runs into visual order (UAX #9 rule L2) and re-run the
// pen over them.
//
// The walk above places runs left to right in LOGICAL order, which is only the
// visual order when everything resolved to level 0. Levels are resolved over
// the chunk's concatenated text rather than per run, because that is what a
// paragraph is here: a run boundary in SVG is a <tspan>, and the W and N rules
// have to see across it — a number in `<tspan>שלום</tspan>123<tspan>עולם</tspan>`
// resolves differently depending on what surrounds it, and asking each run in
// isolation gets that wrong.
//
// Chunks that resolve uniformly at level 0 — every chunk in Latin text — skip
// this entirely and keep byte-identical positions to before bidi existed.
void reorderChunks(WalkState& st) {
    for (size_t i = 0; i < st.chunks.size(); ++i) {
        const size_t begin = st.chunks[i].firstRun;
        const size_t end = (i + 1 < st.chunks.size()) ? st.chunks[i + 1].firstRun
                                                      : st.runs.size();
        if (end - begin == 0) continue;
        const auto base = st.chunks[i].direction == render::TextDirection::RTL
                              ? render::bidi::BaseDirection::RTL
                              : render::bidi::BaseDirection::LTR;

        // Cheap out: an LTR base over text that cannot resolve to any non-zero
        // level is the overwhelmingly common case and needs no work at all.
        std::string joined;
        std::vector<size_t> runStart(end - begin, 0);
        for (size_t j = begin; j < end; ++j) {
            runStart[j - begin] = joined.size();
            joined += st.runs[j].text;
        }
        if (base == render::bidi::BaseDirection::LTR &&
            render::bidi::isTriviallyLtr(joined)) {
            continue;
        }

        render::bidi::Paragraph para = render::bidi::resolveParagraph(joined, base);
        if (para.uniform && !para.isRtlParagraph()) continue;

        // A run's level is the level of its first byte. Runs are finer than
        // level runs (they split on <tspan> and on style), which L2 tolerates:
        // reversing a span of equal-level entries gives the same answer as
        // reversing the unsplit run they came from.
        std::vector<render::bidi::Level> levels(end - begin, para.paragraphLevel);
        for (size_t k = 0; k < levels.size(); ++k) {
            const size_t off = runStart[k];
            if (off < para.levels.size()) levels[k] = para.levels[off];
        }
        std::vector<int32_t> visual = render::bidi::reorderVisual(levels);
        if (visual.size() != levels.size()) continue;

        // Re-run the pen from the chunk's origin in visual order. The origin is
        // where the first logical run was placed, which is still the chunk's
        // left edge — anchoring, which happens next, is what moves it.
        float pen = st.runs[begin].x;
        std::vector<SvgTextRun> ordered;
        ordered.reserve(visual.size());
        for (int32_t slot : visual) {
            SvgTextRun r = st.runs[begin + static_cast<size_t>(slot)];
            r.x = pen;
            pen += r.width;
            ordered.push_back(std::move(r));
        }
        for (size_t k = 0; k < ordered.size(); ++k) st.runs[begin + k] = std::move(ordered[k]);
    }
}

// Shift each chunk's runs so the text-anchor point lands correctly.
//
// `start` and `end` are direction-relative in SVG: for a right-to-left chunk
// the start edge is the RIGHT one, so the two anchors trade places. `middle`
// means the same thing either way.
void applyAnchors(WalkState& st) {
    for (size_t i = 0; i < st.chunks.size(); ++i) {
        size_t begin = st.chunks[i].firstRun;
        size_t end = (i + 1 < st.chunks.size()) ? st.chunks[i + 1].firstRun : st.runs.size();
        if (end <= begin) continue;
        int anchor = st.chunks[i].anchor;
        const bool rtl = st.chunks[i].direction == render::TextDirection::RTL;
        if (rtl && anchor == 0) anchor = 2;
        else if (rtl && anchor == 2) anchor = 0;
        if (anchor == 0) continue;  // start
        float left = st.runs[begin].x;
        float right = st.runs[end - 1].x + st.runs[end - 1].width;
        float shift = (anchor == 1) ? -(right - left) * 0.5f : -(right - left);
        for (size_t j = begin; j < end; ++j) st.runs[j].x += shift;
    }
}

const dom::Element* textRootOf(const dom::Element* el) {
    for (const dom::Element* p = el; p; p = p->parentElement())
        if (lower(p->tagName()) == "text") return p;
    return nullptr;
}

// Whether run element `runEl` is `el` or nested inside it (up to `root`).
bool belongsTo(const dom::Element* runEl, const dom::Element* el,
               const dom::Element* root) {
    for (const dom::Element* p = runEl; p; p = p->parentElement()) {
        if (p == el) return true;
        if (p == root) break;
    }
    return false;
}

} // namespace

render::FontRef svgFontRef(const SvgFont& f) {
    render::FontRef ref{f.family, f.size, f.weight, f.italic};
    ref.geometric = true;
    return ref;
}

float RendererTextMeasurer::advance(const std::string& text, const SvgFont& f,
                                   render::TextDirection dir) {
    if (!r) return 0.0f;
    return r->measureText(text, svgFontRef(f), dir).width;
}

void RendererTextMeasurer::vmetrics(const SvgFont& f, float& ascent,
                                    float& descent, float& xHeight) {
    if (!r) { ascent = f.size * 0.8f; descent = f.size * 0.2f; xHeight = f.size * 0.5f; return; }
    auto tm = r->measureText("", svgFontRef(f));
    ascent = tm.ascent; descent = tm.descent; xHeight = tm.xHeight;
}

std::vector<SvgTextRun> layoutSvgText(const dom::Element* textEl, SvgTextMeasurer& m) {
    WalkState st{m};
    if (textEl) walk(textEl, /*isRoot=*/true, st);
    reorderChunks(st);
    applyAnchors(st);
    return std::move(st.runs);
}

bool svgTextElementBounds(const dom::Element* el, SvgTextMeasurer& m, SkRect& out) {
    if (!el) return false;
    const dom::Element* root = textRootOf(el);
    if (!root) return false;
    std::vector<SvgTextRun> runs = layoutSvgText(root, m);

    bool wantAll = (el == root);
    bool any = false;
    float l = 0, t = 0, r = 0, b = 0;
    for (const auto& run : runs) {
        if (!wantAll && !belongsTo(run.styleEl, el, root)) continue;
        float rl = run.x, rt = run.baseline - run.ascent;
        float rr = run.x + run.width, rb = run.baseline + run.descent;
        if (!run.pathD.empty()) {
            // On a path: the union of the run's box swept along it, sampled
            // every half em (the glyphs placed there are about that wide).
            SvgPathMeasure pm(run.pathD);
            const float step = std::max(1.0f, run.font.size * 0.5f);
            const double rawN = std::isfinite(run.width) ? std::ceil(run.width / step) : 1.0;
            const int n = static_cast<int>(std::clamp(rawN, 1.0, 4096.0));
            bool placed = false;
            float pl = 0, pt = 0, pr = 0, pb = 0;
            for (int k = 0; k <= n; ++k) {
                const float along = run.x + run.width * static_cast<float>(k) / static_cast<float>(n);
                SkPoint pos;
                SkVector tan;
                if (!pm.place(along, pos, tan)) continue;
                const SkVector nrm{-tan.fY, tan.fX};
                for (float across : {run.baseline - run.ascent, run.baseline + run.descent}) {
                    const float px = pos.fX + nrm.fX * across, py = pos.fY + nrm.fY * across;
                    if (!placed) { pl = pr = px; pt = pb = py; placed = true; }
                    pl = std::min(pl, px); pr = std::max(pr, px);
                    pt = std::min(pt, py); pb = std::max(pb, py);
                }
            }
            if (!placed) continue;
            rl = pl; rt = pt; rr = pr; rb = pb;
        }
        if (!any) { l = rl; t = rt; r = rr; b = rb; any = true; }
        else {
            l = std::min(l, rl); t = std::min(t, rt);
            r = std::max(r, rr); b = std::max(b, rb);
        }
    }
    if (!any) return false;
    out = SkRect::MakeLTRB(l, t, r, b);
    return true;
}

} // namespace bro::layout
