#include "layout/svg_text.h"
#include "layout/svg_common.h"
#include "dom/element.h"
#include "dom/text_node.h"
#include "render/renderer.h"


#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace bro::layout {

using svgcommon::lower;
using svgcommon::attrOf;
using svgcommon::attrFloat;
using svgcommon::styleOr;
using svgcommon::styleFloat;

SvgPathMeasure::SvgPathMeasure(const std::string& d) : measure_(gfx::parseSvgPath(d).value_or(gfx::Path{})) {}

bool SvgPathMeasure::place(float dist, gfx::Point& pos, gfx::Point& tangent) const {
    return dist >= 0.0f && dist <= measure_.length() && measure_.at(dist, pos, tangent);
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
    if (key == "hanging" || key == "text-before-edge" || key == "text-top") return asc;
    if (key == "text-after-edge" || key == "text-bottom" || key == "ideographic") return -desc;
    return 0.0f;
}

bool isTextContainer(const std::string& tag) {
    return tag == "tspan" || tag == "a";
}

// xml:space="preserve", or white-space keeping spaces.
bool preservesSpace(const dom::Element* el) {
    const std::string ws = styleOr(el, "white-space", "normal");
    if (ws == "pre" || ws == "pre-wrap" || ws == "break-spaces") return true;
    for (const dom::Element* p = el; p; p = p->parentElement()) {
        const std::string& v = p->getAttribute("xml:space");
        if (!v.empty()) return v == "preserve";
        if (lower(p->tagName()) == "svg") break;
    }
    return false;
}

// Streaming SVG whitespace collapse: newlines and tabs are spaces, runs of
// space collapse to one, the leading space of the whole <text> is trimmed.
// State is shared across sibling text nodes so a single inter-word space
// survives across element boundaries but never doubles. Kept spaces
// (`preserve`) only have their newlines and tabs turned.
std::string collapseWs(const std::string& in, bool& prevSpace, bool& any, bool preserve) {
    std::string out;
    if (preserve) {
        for (char c : in) out += (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
        if (!out.empty()) { any = true; prevSpace = false; }
        return out;
    }
    bool local = prevSpace;   // is the char before `out` a space (or start)?
    for (char c : in) {
        bool ws = (c == ' ' || c == '\t' || c == '\n' || c == '\r');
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

// The position lists of one element, whose first character is `base`.
struct Lists {
    std::vector<float> x, y, dx, dy, rotate;
    size_t base = 0;
};

struct WalkState {
    SvgTextMeasurer& m;
    std::vector<SvgTextRun> runs;
    std::vector<Chunk> chunks;
    float cx = 0, cy = 0;
    bool prevSpace = true;   // trims leading whitespace
    bool any = false;
    const std::string* pathD = nullptr;   // inside a <textPath>
    std::vector<Lists> lists;             // of the elements walked into
    size_t chars = 0;                     // so far
    int spaced = 0;                       // inside a textLength that moves characters apart
};

// The value for character `at`: the innermost element's whose list reaches it.
const float* listed(const WalkState& st, std::vector<float> Lists::*which, size_t at) {
    for (auto it = st.lists.rbegin(); it != st.lists.rend(); ++it) {
        const std::vector<float>& v = (*it).*which;
        if (at - it->base < v.size()) return &v[at - it->base];
    }
    return nullptr;
}

// `rotate` goes on with its last value.
float rotationAt(const WalkState& st, size_t at) {
    for (auto it = st.lists.rbegin(); it != st.lists.rend(); ++it)
        if (!it->rotate.empty()) return it->rotate[std::min(at - it->base, it->rotate.size() - 1)];
    return 0.0f;
}

std::vector<float> lengthList(const dom::Element* el, const char* name, float ref) {
    std::vector<float> out;
    const std::string& v = attrOf(el, name);
    size_t i = 0;
    while (i < v.size()) {
        const size_t a = v.find_first_not_of(" \t\r\n,", i);
        if (a == std::string::npos) break;
        size_t b = v.find_first_of(" \t\r\n,", a);
        if (b == std::string::npos) b = v.size();
        const float f = svgcommon::lengthOf(v.substr(a, b - a), el, ref, NAN);
        if (std::isnan(f)) break;
        out.push_back(f);
        i = b;
    }
    return out;
}

// How far the glyph that starts at `at` goes: a code point with what combines
// with it. `units` receives its UTF-16 length.
size_t clusterEnd(const std::string& s, size_t at, size_t& units) {
    units = 0;
    size_t i = at;
    bool joined = false;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        uint32_t cp = c < 0x80 ? c : c < 0xE0 ? c & 0x1F : c < 0xF0 ? c & 0x0F : c & 0x07;
        for (size_t k = 1; k < len && i + k < s.size(); ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        const bool mark = (cp >= 0x300 && cp <= 0x36F) || (cp >= 0x200C && cp <= 0x200D) ||
                          (cp >= 0x20D0 && cp <= 0x20FF) || (cp >= 0xFE00 && cp <= 0xFE0F) ||
                          (cp >= 0x1F3FB && cp <= 0x1F3FF);
        if (i != at && !mark && !joined) break;
        joined = cp == 0x200D;
        units += cp > 0xFFFF ? 2 : 1;
        i = std::min(i + len, s.size());
    }
    return i;
}

size_t utf16Length(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s) n += (c & 0xC0) == 0x80 ? 0 : c >= 0xF0 ? 2 : 1;
    return n;
}

// letter-spacing and word-spacing; "normal" is 0.
float spacing(const dom::Element* el, const char* prop) { return svgcommon::styleLength(el, prop, 0.0f, 0.0f); }

// What baseline-shift raises `el`'s text by, its ancestors' shifts included.
float raisedBy(const dom::Element* el) {
    float up = 0;
    for (const dom::Element* p = el; p; p = p->parentElement()) {
        const std::string tag = lower(p->tagName());
        if (tag == "text") break;
        std::string v = styleOr(p, "baseline-shift", "");
        if (v.empty()) v = attrOf(p, "baseline-shift");
        const float size = styleFloat(p->parentElement() ? p->parentElement() : p, "font-size", 16.0f);
        if (v == "super") up += size * 0.4f;
        else if (v == "sub") up -= size * 0.2f;
        else if (!v.empty() && v != "baseline") up += svgcommon::lengthOf(v, p, size, 0.0f);
    }
    return up;
}

// The outermost <svg> around `el`: the scope its href ids resolve in.
const dom::Element* svgScopeOf(const dom::Element* el) {
    const dom::Element* scope = el;
    for (const dom::Element* p = el; p; p = p->parentElement())
        if (lower(p->tagName()) == "svg") scope = p;
    return scope;
}

void walk(const dom::Element* el, bool isRoot, WalkState& st);
void startChunk(WalkState& st, int anchor, render::TextDirection dir);

// The path's first contour, travelled from its end.
gfx::Path reversedContour(const gfx::Path& p) {
    struct Piece { gfx::Path::Verb verb; gfx::Point from, c1, c2; };
    std::vector<Piece> pieces;
    gfx::Point at, first;
    bool closed = false;
    const gfx::Point* q = p.points().data();
    size_t moves = 0;
    for (gfx::Path::Verb v : p.verbs()) {
        if (v == gfx::Path::Verb::Move) {
            if (moves++ && !pieces.empty()) break;
            pieces.clear();
            at = first = *q++;
        } else if (v == gfx::Path::Verb::Line) {
            pieces.push_back({v, at, {}, {}});
            at = *q++;
        } else if (v == gfx::Path::Verb::Quad) {
            pieces.push_back({v, at, q[0], {}});
            at = q[1];
            q += 2;
        } else if (v == gfx::Path::Verb::Cubic) {
            pieces.push_back({v, at, q[0], q[1]});
            at = q[2];
            q += 3;
        } else {
            pieces.push_back({gfx::Path::Verb::Line, at, {}, {}});
            at = first;
            closed = true;
            break;
        }
    }
    gfx::Path out;
    out.moveTo(at);
    for (auto it = pieces.rbegin(); it != pieces.rend(); ++it) {
        if (it->verb == gfx::Path::Verb::Line) out.lineTo(it->from);
        else if (it->verb == gfx::Path::Verb::Quad) out.quadTo(it->c1, it->from);
        else out.cubicTo(it->c2, it->c1, it->from);
    }
    if (closed) out.close();
    return out;
}

// <textPath>: its text is laid along the referenced path (or its own `path`),
// starting at startOffset, as a chunk of its own. Without a usable path its
// text is not rendered.
void walkTextPath(const dom::Element* tp, WalkState& st) {
    std::string d = attrOf(tp, "path");
    float authored = 0;   // the path's pathLength
    if (d.empty()) {
        const dom::Element* target = svgcommon::hrefTarget(tp, svgScopeOf(tp));
        if (!target) return;
        float vw = 0, vh = 0;
        svgcommon::viewportOf(target, vw, vh);
        d = svgcommon::shapeToPathData(target, vw, vh);
        authored = attrFloat(target, "pathLength", 0.0f);
        const gfx::Matrix m = svgcommon::ownTransform(target, lower(target->tagName()));
        if (!m.isIdentity())
            if (const std::optional<gfx::Path> p = gfx::parseSvgPath(d)) d = gfx::toSvgPath(p->transformed(m));
    }
    if (d.empty()) return;
    if (attrOf(tp, "side") == "right")
        if (const std::optional<gfx::Path> p = gfx::parseSvgPath(d)) d = gfx::toSvgPath(reversedContour(*p));
    SvgPathMeasure measure(d);
    if (!measure.valid()) return;

    float start = 0.0f;
    const std::string& so = attrOf(tp, "startOffset");
    if (!so.empty()) {
        start = svgcommon::lengthOf(so, tp, measure.length(), 0.0f);
        if (authored > 0 && so.find('%') == std::string::npos) start *= measure.length() / authored;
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

// One text node's worth of text, in as few runs as its positions allow: a new
// one where a list places a character, and one for each character that is
// turned or spaced.
void addText(const dom::Element* el, const std::string& t, const SvgFont& font, float shift, WalkState& st) {
    const render::TextDirection dir = baseDirection(el);
    float asc = 0, desc = 0, xh = 0;
    st.m.vmetrics(font, asc, desc, xh);
    const float letter = spacing(el, "letter-spacing"), word = spacing(el, "word-spacing");
    bool turned = false;
    for (const Lists& l : st.lists) turned = turned || !l.rotate.empty();
    const bool each = turned || letter != 0 || word != 0 || st.spaced > 0;

    size_t from = 0, at = 0;
    const size_t firstChar = st.chars;
    size_t runChar = firstChar;
    auto flush = [&](size_t to) {
        if (to <= from) return;
        SvgTextRun run;
        run.text = t.substr(from, to - from);
        run.x = st.cx;
        run.baseline = st.cy + shift;
        run.width = st.m.advance(run.text, font, dir);
        if (each) run.width += letter + (run.text == " " || run.text == "\xC2\xA0" ? word : 0.0f);
        run.ascent = asc;
        run.descent = desc;
        run.styleEl = el;
        run.font = font;
        run.direction = dir;
        run.rotate = turned ? rotationAt(st, runChar) : 0.0f;
        run.firstChar = runChar;
        run.chars = st.chars - runChar;
        if (st.pathD) run.pathD = *st.pathD;
        st.cx += run.width;
        st.runs.push_back(std::move(run));
        from = to;
        runChar = st.chars;
    };
    if (!each && st.lists.empty()) {
        st.chars += utf16Length(t);
        flush(t.size());
        return;
    }
    while (at < t.size()) {
        size_t units = 0;
        const size_t next = clusterEnd(t, at, units);
        const float* x = listed(st, &Lists::x, st.chars);
        const float* y = listed(st, &Lists::y, st.chars);
        const float* dx = listed(st, &Lists::dx, st.chars);
        const float* dy = listed(st, &Lists::dy, st.chars);
        if (each || x || y || dx || dy) flush(at);
        // On a path, x places along it and y does nothing.
        if (x) st.cx = *x;
        if (y && !st.pathD) st.cy = *y;
        if (x || (y && !st.pathD)) startChunk(st, anchorMode(el), dir);
        if (dx) st.cx += *dx;
        if (dy) st.cy += *dy;
        st.chars += units;
        at = next;
    }
    flush(t.size());
}

void walk(const dom::Element* el, bool isRoot, WalkState& st) {
    if (styleOr(el, "display", "inline") == "none") return;
    const SvgFont font = resolveFont(el);
    if (isRoot) startChunk(st, anchorMode(el), baseDirection(el));

    float vw = 0, vh = 0;
    svgcommon::viewportOf(el, vw, vh);
    Lists lists;
    lists.base = st.chars;
    const bool onPath = lower(el->tagName()) == "textpath";   // takes no positions of its own
    if (!onPath) {
        lists.x = lengthList(el, "x", vw);
        lists.y = lengthList(el, "y", vh);
        lists.dx = lengthList(el, "dx", vw);
        lists.dy = lengthList(el, "dy", vh);
        lists.rotate = svgcommon::parseNumberList(attrOf(el, "rotate"));
    }
    const bool positioned = !lists.x.empty() || !lists.y.empty() || !lists.dx.empty() || !lists.dy.empty() ||
                            !lists.rotate.empty();
    if (positioned) st.lists.push_back(std::move(lists));

    const float fit = svgcommon::lengthOf(attrOf(el, "textLength"), el, vw, -1.0f);
    const bool stretch = attrOf(el, "lengthAdjust") == "spacingAndGlyphs";
    const size_t firstRun = st.runs.size();
    if (fit > 0 && !stretch) ++st.spaced;

    const float shift = baselineShift(el, font, st.m) - raisedBy(el);
    const bool preserve = preservesSpace(el);
    for (dom::Node* child : el->childNodes()) {
        if (child->nodeType() == dom::NodeType::Text) {
            auto* tn = static_cast<dom::TextNode*>(child);
            const std::string t = collapseWs(tn->data(), st.prevSpace, st.any, preserve);
            if (!t.empty()) addText(el, t, font, shift, st);
        } else if (child->nodeType() == dom::NodeType::Element) {
            auto* ce = static_cast<dom::Element*>(child);
            const std::string ctag = lower(ce->tagName());
            if (isTextContainer(ctag)) walk(ce, false, st);
            else if (ctag == "textpath" && !st.pathD) walkTextPath(ce, st);
        }
    }

    if (fit > 0) {
        float length = 0;
        for (size_t i = firstRun; i < st.runs.size(); ++i) length += st.runs[i].width;
        const size_t n = st.runs.size() - firstRun;
        if (!stretch) {
            --st.spaced;
            const float gap = n > 1 ? (fit - length) / static_cast<float>(n - 1) : 0.0f;
            for (size_t i = 0; i < n; ++i) {
                SvgTextRun& run = st.runs[firstRun + i];
                run.x += gap * static_cast<float>(i);
                if (i + 1 < n) run.width += gap;
            }
            st.cx += gap * static_cast<float>(n ? n - 1 : 0);
        } else if (length > 0) {
            const float k = fit / length, origin = st.runs[firstRun].x;
            for (size_t i = firstRun; i < st.runs.size(); ++i) {
                SvgTextRun& run = st.runs[i];
                run.x = origin + (run.x - origin) * k;
                run.width *= k;
                run.scaleX *= k;
            }
            st.cx = origin + (st.cx - origin) * k;
        }
    }
    if (positioned) st.lists.pop_back();
}

// The space the text ends in is not shown.
void trimEnd(WalkState& st) {
    if (st.runs.empty()) return;
    SvgTextRun& last = st.runs.back();
    if (last.text.empty() || last.text.back() != ' ' || preservesSpace(last.styleEl)) return;
    last.text.pop_back();
    --last.chars;
    if (last.text.empty()) {
        st.runs.pop_back();
        for (Chunk& c : st.chunks) c.firstRun = std::min(c.firstRun, st.runs.size());
    } else {
        last.width = st.m.advance(last.text, last.font, last.direction) * last.scaleX;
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

gfx::Matrix svgRunMatrix(const SvgTextRun& run) {
    if (run.rotate == 0 && run.scaleX == 1) return {};
    return gfx::Matrix::translate(run.x, run.baseline) * gfx::Matrix::rotate(run.rotate * 0.017453292519943295f) *
           gfx::Matrix::scale(run.scaleX, 1) * gfx::Matrix::translate(-run.x, -run.baseline);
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
    trimEnd(st);
    reorderChunks(st);
    applyAnchors(st);
    return std::move(st.runs);
}

bool svgTextElementBounds(const dom::Element* el, SvgTextMeasurer& m, gfx::Rect& out) {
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
                gfx::Point pos;
                gfx::Point tan;
                if (!pm.place(along, pos, tan)) continue;
                const gfx::Point nrm{-tan.y, tan.x};
                for (float across : {run.baseline - run.ascent, run.baseline + run.descent}) {
                    const float px = pos.x + nrm.x * across, py = pos.y + nrm.y * across;
                    if (!placed) { pl = pr = px; pt = pb = py; placed = true; }
                    pl = std::min(pl, px); pr = std::max(pr, px);
                    pt = std::min(pt, py); pb = std::max(pb, py);
                }
            }
            if (!placed) continue;
            rl = pl; rt = pt; rr = pr; rb = pb;
        } else if (run.rotate != 0) {
            const gfx::Rect box = (gfx::Matrix::translate(run.x, run.baseline) *
                                   gfx::Matrix::rotate(run.rotate * 0.017453292519943295f))
                                      .map(gfx::Rect{0, -run.ascent, run.width, run.descent});
            rl = box.left; rt = box.top; rr = box.right; rb = box.bottom;
        }
        if (!any) { l = rl; t = rt; r = rr; b = rb; any = true; }
        else {
            l = std::min(l, rl); t = std::min(t, rt);
            r = std::max(r, rr); b = std::max(b, rb);
        }
    }
    if (!any) return false;
    out = gfx::Rect{l, t, r, b};
    return true;
}

} // namespace bro::layout
