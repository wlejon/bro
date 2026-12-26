// bro.verify.proveLayout's container model: each flex or grid item's sizes as linear functions
// of the container width W and the font scale F, read from computed style and from htmlayout's
// own intrinsic widths, and CSS sizing (flex-basis resolution, line breaking, fr tracks)
// evaluated at one (W, F). host_verify_layout_checks.cpp decides each property over the box.

#include "bronze_host/host_verify_layout_internal.h"

#include "bronze_host/host_runtime.h"
#include "dom/document.h"
#include "dom/layout_node_adapter.h"
#include "dom/text_node.h"
#include "engine/engine.h"
#include "layout/flex_items.h"
#include "layout/formatting_context.h"
#include "layout/shaped_text_metrics.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace bro::bronze_host::verify_layout_detail {

namespace {

htmlayout::layout::LayoutNode* findLayoutNode(htmlayout::layout::LayoutNode* n, const dom::Element* el, int depth = 0) {
    if (!n || depth > 256) return nullptr;
    auto* a = static_cast<dom::LayoutNodeAdapter*>(n);
    if (!a->isTextNode() && a->element() == el) return n;
    for (auto* c : n->children()) {
        if (auto* r = findLayoutNode(c, el, depth + 1)) return r;
    }
    return nullptr;
}

// htmlayout's min-content and max-content widths of the element's content box.
bool intrinsicWidths(dom::Element* el, double& minC, double& maxC) {
    auto* eng = hostEngine();
    dom::Document* doc = el->document();
    if (!eng || !doc || !doc->layoutRoot() || !eng->textMetrics()) return false;
    auto* node = findLayoutNode(doc->layoutRoot(), el);
    if (!node) return false;
    minC = htmlayout::layout::computeMinContentWidth(node, *eng->textMetrics());
    maxC = htmlayout::layout::computeMaxContentWidth(node, *eng->textMetrics());
    return std::isfinite(minC) && std::isfinite(maxC);
}

bool hasTextDescendant(const dom::Element* el, int depth = 0) {
    if (depth > 64) return false;
    if (hasDirectText(el)) return true;
    for (const dom::Node* n : el->childNodes()) {
        if (n->nodeType() == dom::NodeType::Element && hasTextDescendant(static_cast<const dom::Element*>(n), depth + 1)) {
            return true;
        }
    }
    return false;
}

// Whether the element's min-/max-content is all text that scales with the font: only text and
// inline elements with no horizontal padding, border or margin, and no letter- or word-spacing.
bool textOnlyContent(const dom::Element* el, int depth = 0) {
    if (depth > 64) return false;
    for (const char* p : {"letter-spacing", "word-spacing"}) {
        const std::string v = compStyle(el, p);
        if (!v.empty() && v != "normal" && parsePx(v, 0.0) != 0.0) return false;
    }
    for (const dom::Node* n : el->childNodes()) {
        if (n->nodeType() == dom::NodeType::Text) continue;
        if (n->nodeType() != dom::NodeType::Element) continue;
        const auto* c = static_cast<const dom::Element*>(n);
        const std::string d = compStyle(c, "display");
        if (d == "none") continue;
        if (d != "inline") return false;
        std::string tag = c->tagName();
        for (char& ch : tag) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (tag == "img" || tag == "svg" || tag == "canvas" || tag == "video" || tag == "input" ||
            tag == "button" || tag == "select" || tag == "textarea" || tag == "iframe" || tag == "object") {
            return false;
        }
        const auto& b = c->layoutBox();
        if (b.padding.left + b.padding.right + b.border.left + b.border.right != 0.0) return false;
        if (parsePx(compStyle(c, "margin-left"), 0.0) != 0.0 || parsePx(compStyle(c, "margin-right"), 0.0) != 0.0) return false;
        if (!textOnlyContent(c, depth + 1)) return false;
    }
    return true;
}

// An element's font size and the root's in px, which em and rem are times: they
// grow with the font scale as text does.
struct FontPx {
    double em = 16.0, rem = 16.0;

    bool unit(const std::string& name, double v, Lin& out) const {
        if (name == "em") out = Lin{0.0, 0.0, v * em};
        else if (name == "rem") out = Lin{0.0, 0.0, v * rem};
        else return false;
        return true;
    }
};

FontPx fontPxOf(const dom::Element* el) {
    FontPx px;
    px.em = parsePx(compStyle(el, "font-size"), 16.0);
    const dom::Document* doc = el->document();
    if (const dom::Element* top = doc ? doc->documentElement() : nullptr) px.rem = parsePx(compStyle(top, "font-size"), 16.0);
    return px;
}

// Recursive-descent parser for linear CSS `calc(...)` expressions over px, em, rem and % of `avail`.
// Accepts +, -, unary +/-, nested (...), and * / by finite constants (non-zero divisor).
// Rejects non-linear terms (% * %, / %), unknown units (vw, vh), or functions.
class CalcParser {
public:
    CalcParser(std::string src, Lin avail, FontPx font) : s_(std::move(src)), avail_(avail), font_(font) {}

    bool parse(Lin& out, bool& usedPercent) {
        if (!parseExpr(out, usedPercent)) return false;
        skipWs();
        return pos_ == s_.size();
    }

private:
    std::string s_;
    Lin avail_;
    FontPx font_;
    size_t pos_ = 0;

    void skipWs() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }

    static bool isConst(const Lin& l) { return std::abs(l.w) < 1e-12 && std::abs(l.f) < 1e-12; }

    bool parseExpr(Lin& out, bool& pct) {
        if (!parseTerm(out, pct)) return false;
        for (;;) {
            skipWs();
            if (pos_ >= s_.size()) break;
            char op = s_[pos_];
            if (op != '+' && op != '-') break;
            ++pos_;
            Lin rhs;
            if (!parseTerm(rhs, pct)) return false;
            out = (op == '+') ? (out + rhs) : (out - rhs);
        }
        return true;
    }

    bool parseTerm(Lin& out, bool& pct) {
        if (!parseUnary(out, pct)) return false;
        for (;;) {
            skipWs();
            if (pos_ >= s_.size()) break;
            char op = s_[pos_];
            if (op != '*' && op != '/') break;
            ++pos_;
            Lin rhs;
            if (!parseUnary(rhs, pct)) return false;
            if (op == '*') {
                if (isConst(out)) out = out.c * rhs;
                else if (isConst(rhs)) out = rhs.c * out;
                else return false; // non-linear (% * %)
            } else {
                if (!isConst(rhs) || std::abs(rhs.c) < 1e-12) return false;
                out = (1.0 / rhs.c) * out;
            }
        }
        return true;
    }

    bool parseUnary(Lin& out, bool& pct) {
        skipWs();
        if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) {
            char sign = s_[pos_++];
            if (!parseUnary(out, pct)) return false;
            if (sign == '-') out = (-1.0) * out;
            return true;
        }
        return parsePrimary(out, pct);
    }

    bool parsePrimary(Lin& out, bool& pct) {
        skipWs();
        if (pos_ >= s_.size()) return false;
        if (s_[pos_] == '(') {
            ++pos_;
            if (!parseExpr(out, pct)) return false;
            skipWs();
            if (pos_ >= s_.size() || s_[pos_] != ')') return false;
            ++pos_;
            return true;
        }
        // Nested calc(...)
        if (s_.compare(pos_, 5, "calc(") == 0) {
            pos_ += 5;
            if (!parseExpr(out, pct)) return false;
            skipWs();
            if (pos_ >= s_.size() || s_[pos_] != ')') return false;
            ++pos_;
            return true;
        }
        const char* start = s_.c_str() + pos_;
        char* end = nullptr;
        const double v = std::strtod(start, &end);
        if (end == start || !std::isfinite(v)) return false;
        pos_ = static_cast<size_t>(end - s_.c_str());
        // Read unit identifier or '%'
        size_t uStart = pos_;
        if (pos_ < s_.size() && s_[pos_] == '%') {
            ++pos_;
            out = (v / 100.0) * avail_;
            pct = true;
            return true;
        }
        while (pos_ < s_.size() && std::isalpha(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        const std::string unit = s_.substr(uStart, pos_ - uStart);
        if (unit == "px" || unit.empty()) {
            out = constLin(v);
            return true;
        }
        return font_.unit(unit, v, out);
    }
};

bool parseLinearLength(const std::string& raw, FontPx font, Lin avail, Lin& out, bool& dependsOnW, bool& rawHasPercent) {
    if (raw.rfind("calc(", 0) == 0 && raw.size() >= 6 && raw.back() == ')') {
        bool calcPct = false;
        CalcParser p(raw.substr(5, raw.size() - 6), avail, font);
        if (!p.parse(out, calcPct)) return false;
        if (calcPct) rawHasPercent = true;
        if (calcPct && std::abs(out.w) > 1e-12) dependsOnW = true;
        return true;
    }
    char* end = nullptr;
    const double v = std::strtod(raw.c_str(), &end);
    if (end == raw.c_str() || !std::isfinite(v)) return false;
    const std::string unit(end);
    if (unit == "px" || (unit.empty() && v == 0.0)) {
        out = constLin(v);
        return true;
    }
    if (unit == "%") {
        out = (v / 100.0) * avail;
        rawHasPercent = true;
        if (std::abs(out.w) > 1e-12) dependsOnW = true;
        return true;
    }
    return font.unit(unit, v, out);
}

enum class LenKind { Auto, Value, Unsupported };

// A width-like value as a border-box Lin: px, a percentage of the content box of the container
// (avail), linear calc(...), or the intrinsic keywords. `autoWord` is the value's auto ("auto", "none", "normal").
LenKind parseWidthValue(const std::string& raw, FontPx font, const char* autoWord, bool borderBox, Lin pbXLin,
                        Lin avail, Lin minC, Lin maxC, Lin& out, bool& dependsOnW, bool& rawHasPercent) {
    if (raw.empty() || raw == autoWord) return LenKind::Auto;
    if (raw == "min-content") { out = minC; return LenKind::Value; }
    if (raw == "max-content") { out = maxC; return LenKind::Value; }
    Lin box;
    if (!parseLinearLength(raw, font, avail, box, dependsOnW, rawHasPercent)) return LenKind::Unsupported;
    out = borderBox ? box : (box + pbXLin);
    return LenKind::Value;
}

bool parseItemMargin(const dom::Element* el, const char* prop, Lin avail, Lin& out,
                     bool& dependsOnW, bool& rawHasPercent) {
    const std::string raw = compStyle(el, prop);
    if (raw.empty() || raw == "auto") { out = constLin(0.0); return true; }
    return parseLinearLength(raw, fontPxOf(el), avail, out, dependsOnW, rawHasPercent);
}

bool parseItemPadding(const dom::Element* el, const char* prop, double liveFallback,
                      Lin avail, Lin& out, bool& dependsOnW, bool& rawHasPercent) {
    const std::string raw = compStyle(el, prop);
    if (raw.empty()) { out = constLin(liveFallback); return true; }
    return parseLinearLength(raw, fontPxOf(el), avail, out, dependsOnW, rawHasPercent);
}

bool isPlacedExplicitly(const dom::Element* el) {
    for (const char* p : {"grid-column", "grid-column-start", "grid-column-end", "grid-row",
                          "grid-row-start", "grid-row-end", "grid-area"}) {
        const std::string v = compStyle(el, p);
        if (!v.empty() && v != "auto" && v != "auto / auto" && v != "auto / auto / auto / auto") return true;
    }
    return false;
}

}  // namespace

double clampSize(double x, double lo, double hi) {
    return std::max(lo, std::min(x, hi));
}

double hiAt(const FlexItemModel& it, double W, double F) {
    return it.hasMax ? it.maxSpec.at(W, F) : kInf;
}

// The used minimum width. On the flex main axis and in grid, `min-width: auto` is the
// content-based minimum (CSS Flexbox 4.5, Grid 6.6): the min-content width, no more than a
// definite `width`, and no more than `max-width`; a scroll container has none.
double loAt(const FlexItemModel& it, bool mainAxis, double W, double F) {
    double lo = it.pbXLin.at(W, F);
    if (!it.minAuto) {
        lo = std::max(lo, it.minSpec.at(W, F));
    } else if (mainAxis && !it.scrollContainer) {
        double content = it.minContent.at(W, F);
        if (!it.widthAuto) content = std::min(content, it.widthSpec.at(W, F));
        if (it.hasMax) content = std::min(content, it.maxSpec.at(W, F));
        lo = std::max(lo, content);
    }
    return lo;
}

double flexFloorAt(const FlexItemModel& it, double W, double F) {
    const double lo = loAt(it, true, W, F);
    if (it.shrink > 0.0) return lo;
    return clampSize(it.base.at(W, F), lo, hiAt(it, W, F));
}

namespace {

// CSS Flexbox 9.7, resolving flexible lengths, for the items [first, last) of one line.
void resolveLine(const ContainerModel& cm, size_t first, size_t last, double avail, double W, double F,
                 std::vector<double>& out) {
    const size_t n = last - first;
    std::vector<double> base(n), lo(n), hi(n), target(n), outer(n);
    std::vector<bool> frozen(n, false);
    double sumHypOuter = 0.0;
    for (size_t k = 0; k < n; ++k) {
        const FlexItemModel& it = cm.items[first + k];
        base[k] = it.base.at(W, F);
        lo[k] = loAt(it, true, W, F);
        hi[k] = hiAt(it, W, F);
        outer[k] = it.mLeftLin.at(W, F) + it.mRightLin.at(W, F);
        sumHypOuter += clampSize(base[k], lo[k], hi[k]) + outer[k];
    }
    const double gaps = n > 1 ? cm.colGap * static_cast<double>(n - 1) : 0.0;
    const bool growing = sumHypOuter + gaps < avail;
    for (size_t k = 0; k < n; ++k) {
        const FlexItemModel& it = cm.items[first + k];
        const double factor = growing ? it.grow : it.shrink;
        const double hyp = clampSize(base[k], lo[k], hi[k]);
        if (factor <= 0.0 || (growing && base[k] > hyp) || (!growing && base[k] < hyp)) {
            frozen[k] = true;
            target[k] = hyp;
        }
    }
    double initialFree = avail - gaps;
    for (size_t k = 0; k < n; ++k) initialFree -= (frozen[k] ? target[k] : base[k]) + outer[k];
    for (int guard = 0; guard < static_cast<int>(n) + 2; ++guard) {
        bool any = false;
        double free = avail - gaps, sumFactor = 0.0;
        for (size_t k = 0; k < n; ++k) {
            free -= (frozen[k] ? target[k] : base[k]) + outer[k];
            if (!frozen[k]) {
                any = true;
                sumFactor += growing ? cm.items[first + k].grow : cm.items[first + k].shrink;
            }
        }
        if (!any) break;
        if (sumFactor < 1.0) {
            const double scaled = initialFree * sumFactor;
            if (std::abs(scaled) < std::abs(free)) free = scaled;
        }
        double sumScaled = 0.0;
        // (The scaled shrink factor weighs the inner, content-box, base size.)
        auto inner = [&](size_t k) { return std::max(0.0, base[k] - cm.items[first + k].pbXLin.at(W, F)); };
        for (size_t k = 0; k < n; ++k) {
            if (!frozen[k] && !growing) sumScaled += cm.items[first + k].shrink * inner(k);
        }
        double totalViolation = 0.0;
        std::vector<double> viol(n, 0.0);
        for (size_t k = 0; k < n; ++k) {
            if (frozen[k]) continue;
            const FlexItemModel& it = cm.items[first + k];
            double t = base[k];
            if (growing) {
                if (sumFactor > 0.0) t += free * (it.grow / sumFactor);
            } else if (sumScaled > 0.0) {
                t -= std::abs(free) * (it.shrink * inner(k) / sumScaled);
            }
            const double c = clampSize(t, lo[k], hi[k]);
            viol[k] = c - t;
            totalViolation += viol[k];
            target[k] = c;
        }
        for (size_t k = 0; k < n; ++k) {
            if (frozen[k]) continue;
            if (std::abs(totalViolation) < 1e-9 || (totalViolation > 0 && viol[k] > 0) ||
                (totalViolation < 0 && viol[k] < 0)) {
                frozen[k] = true;
            }
        }
    }
    for (size_t k = 0; k < n; ++k) out[first + k] = target[k];
}

}  // namespace

std::vector<double> layoutWidthsAt(const ContainerModel& cm, double W, double F, int* lineCount,
                                   std::vector<int>* lineOf) {
    const size_t n = cm.items.size();
    std::vector<double> w(n, 0.0);
    const double avail = cm.avail().at(W, F);
    if (lineCount) *lineCount = n > 0 ? 1 : 0;
    if (lineOf) lineOf->assign(n, 0);
    if (n == 0) return w;
    if (cm.display == "grid") {
        const std::vector<double> tracks = gridTracksAt(cm, W, F);
        const size_t C = std::max<size_t>(1, tracks.size());
        for (size_t i = 0; i < n; ++i) {
            const bool clampAutoMin = (i % C) < cm.colTracks.size() &&
                                      (!cm.colTracks[i % C].isFr || !cm.colTracks[i % C].minIsAuto);
            w[i] = gridItemWidth(cm.items[i], tracks[i % C], clampAutoMin, W, F);
        }
        return w;
    }
    if (cm.isColumn) {
        for (size_t i = 0; i < n; ++i) {
            const FlexItemModel& it = cm.items[i];
            const double room = avail - it.mLeftLin.at(W, F) - it.mRightLin.at(W, F);
            const double lo = loAt(it, false, W, F), hi = hiAt(it, W, F);
            double pref;
            if (!it.widthAuto) pref = it.widthSpec.at(W, F);
            else if (it.stretch) pref = room;
            else pref = std::min(it.maxContent.at(W, F), std::max(it.minContent.at(W, F), room));
            w[i] = clampSize(pref, lo, hi);
        }
        return w;
    }
    if (!cm.flexWrap) {
        resolveLine(cm, 0, n, avail, W, F, w);
        return w;
    }
    // Break into lines by hypothetical outer sizes (an item alone on a line always fits it).
    size_t first = 0;
    int lines = 0;
    while (first < n) {
        size_t last = first;
        double used = 0.0;
        while (last < n) {
            const FlexItemModel& it = cm.items[last];
            const double hyp = clampSize(it.base.at(W, F), loAt(it, true, W, F), hiAt(it, W, F)) +
                               it.mLeftLin.at(W, F) + it.mRightLin.at(W, F);
            const double add = (last > first ? cm.colGap : 0.0) + hyp;
            if (last > first && used + add > avail) break;
            used += add;
            ++last;
        }
        resolveLine(cm, first, last, avail, W, F, w);
        if (lineOf) for (size_t k = first; k < last; ++k) (*lineOf)[k] = lines;
        ++lines;
        first = last;
    }
    if (lineCount) *lineCount = lines;
    return w;
}

double gridContribution(const FlexItemModel& it, double W, double F) {
    const double lo = loAt(it, true, W, F);
    return (it.widthAuto ? lo : clampSize(it.widthSpec.at(W, F), lo, hiAt(it, W, F))) +
           it.mLeftLin.at(W, F) + it.mRightLin.at(W, F);
}

// CSS Grid 12.7 for px, fr, and minmax(px|auto, fr) column tracks.
std::vector<double> gridTracksAt(const ContainerModel& cm, double W, double F, std::vector<double>* baseOut) {
    const size_t C = std::max<size_t>(1, cm.colTracks.size());
    std::vector<double> base(C, 0.0), width(C, 0.0);
    std::vector<bool> flexible(C, false);
    for (size_t c = 0; c < C; ++c) {
        const GridTrackSpec t = c < cm.colTracks.size() ? cm.colTracks[c] : GridTrackSpec{true, true, 0.0, 1.0};
        if (t.isFr && !t.minIsAuto) base[c] = std::max(0.0, t.minPx);
    }
    for (size_t i = 0; i < cm.items.size(); ++i) {
        const size_t c = i % C;
        const bool minIsAuto = c >= cm.colTracks.size() || !cm.colTracks[c].isFr || cm.colTracks[c].minIsAuto;
        if (minIsAuto) base[c] = std::max(base[c], gridContribution(cm.items[i], W, F));
    }
    double leftover = cm.avail().at(W, F) - (C > 1 ? cm.colGap * static_cast<double>(C - 1) : 0.0);
    double sumFr = 0.0;
    for (size_t c = 0; c < C; ++c) {
        const GridTrackSpec t = c < cm.colTracks.size() ? cm.colTracks[c] : GridTrackSpec{true, true, 0.0, 1.0};
        if (t.isFr) {
            flexible[c] = true;
            sumFr += t.value;
        } else {
            width[c] = t.value;
            leftover -= t.value;
        }
    }
    // Find the size of an fr: tracks whose base exceeds their share are sized at their base.
    for (int guard = 0; guard < static_cast<int>(C) + 1; ++guard) {
        const double frSize = leftover / std::max(1.0, sumFr);
        bool changed = false;
        for (size_t c = 0; c < C; ++c) {
            if (!flexible[c]) continue;
            const double fr = c < cm.colTracks.size() ? cm.colTracks[c].value : 1.0;
            if (base[c] > fr * frSize) {
                flexible[c] = false;
                width[c] = base[c];
                leftover -= base[c];
                sumFr -= fr;
                changed = true;
            }
        }
        if (!changed) {
            for (size_t c = 0; c < C; ++c) {
                if (!flexible[c]) continue;
                const double fr = c < cm.colTracks.size() ? cm.colTracks[c].value : 1.0;
                width[c] = std::max(base[c], fr * std::max(0.0, frSize));
            }
            break;
        }
    }
    if (baseOut) *baseOut = base;
    return width;
}

double gridItemWidth(const FlexItemModel& it, double track, bool fixedTrack, double W, double F) {
    const double room = track - it.mLeftLin.at(W, F) - it.mRightLin.at(W, F);
    if (it.isAnonymousText) {
        return std::min(it.maxContent.at(W, F), std::max(0.0, room));
    }
    double lo = loAt(it, true, W, F);
    // In a fixed or explicit-min track the content-based minimum is held to the track (CSS Grid 6.6).
    if (fixedTrack && it.minAuto) lo = std::max(it.pbXLin.at(W, F), std::min(lo, room));
    const double hi = hiAt(it, W, F);
    if (!it.widthAuto) return clampSize(it.widthSpec.at(W, F), lo, hi);
    if (it.stretch) return clampSize(room, lo, hi);
    return clampSize(std::min(it.maxContent.at(W, F), std::max(it.minContent.at(W, F), room)), lo, hi);
}

std::vector<Lin> itemForms(const ContainerModel& cm, const FlexItemModel& it) {
    std::vector<Lin> f = {it.base, it.minContent, it.maxContent, it.pbXLin,
                          cm.avail() - it.mLeftLin - it.mRightLin};
    if (!it.widthAuto) f.push_back(it.widthSpec);
    if (!it.minAuto) f.push_back(it.minSpec);
    if (it.hasMax) f.push_back(it.maxSpec);
    if (it.hasWordMetrics) f.push_back(it.word + it.pbXLin);
    return f;
}

std::vector<std::pair<double, double>> criticalPoints(const std::vector<std::vector<Lin>>& groups,
                                                      const LayoutProveConfig& cfg, bool* truncated) {
    *truncated = false;
    const double W0 = cfg.widthMin, W1 = cfg.widthMax, F0 = cfg.fontScaleMin, F1 = cfg.fontScaleMax;
    const bool oneD = F1 - F0 < 1e-9;
    std::vector<std::pair<double, double>> pts = {{W0, F0}, {W1, F0}};
    if (!oneD) { pts.push_back({W0, F1}); pts.push_back({W1, F1}); }
    std::vector<Lin> lines;
    for (const auto& g : groups) {
        for (size_t a = 0; a < g.size(); ++a) {
            for (size_t b = a + 1; b < g.size(); ++b) {
                const Lin d = g[a] - g[b];
                if (std::abs(d.w) > 1e-12 || std::abs(d.f) > 1e-12) lines.push_back(d);
            }
        }
    }
    for (const Lin& floor : cfg.widthFloors) lines.push_back(Lin{0.0, 1.0, 0.0} - floor);
    auto inBox = [&](double W, double F) {
        for (const Lin& floor : cfg.widthFloors) {
            if (W < floor.at(W, F) - 1e-6) return false;
        }
        return W >= W0 - 1e-9 && W <= W1 + 1e-9 && F >= F0 - 1e-9 && F <= F1 + 1e-9;
    };
    auto add = [&](double W, double F) {
        if (std::isfinite(W) && std::isfinite(F) && inBox(W, F)) {
            pts.push_back({std::clamp(W, W0, W1), std::clamp(F, F0, F1)});
        }
    };
    const auto corners = pts;
    std::erase_if(pts, [&](const auto& p) { return !inBox(p.first, p.second); });
    for (const Lin& l : lines) {
        // Where it crosses the box's edges.
        for (double F : {F0, F1}) {
            if (std::abs(l.w) > 1e-12) add(-(l.c + l.f * F) / l.w, F);
            if (oneD) break;
        }
        if (!oneD && std::abs(l.f) > 1e-12) {
            for (double W : {W0, W1}) add(W, -(l.c + l.w * W) / l.f);
        }
    }
    if (!oneD) {
        if (lines.size() > 900) {  // ~400k intersections
            *truncated = true;
            return pts;
        }
        for (size_t a = 0; a < lines.size(); ++a) {
            for (size_t b = a + 1; b < lines.size(); ++b) {
                const Lin& p = lines[a];
                const Lin& q = lines[b];
                const double det = p.w * q.f - p.f * q.w;
                if (std::abs(det) < 1e-12) continue;
                add((-p.c * q.f + p.f * q.c) / det, (-p.w * q.c + p.c * q.w) / det);
            }
        }
    }
    if (pts.empty()) pts = corners;  // all of the range is below a floor: too much is checked, not nothing
    std::sort(pts.begin(), pts.end());
    pts.erase(std::unique(pts.begin(), pts.end(), [](const auto& a, const auto& b) {
        return std::abs(a.first - b.first) < 1e-9 && std::abs(a.second - b.second) < 1e-9;
    }), pts.end());
    return pts;
}

ContainerModel extractContainerModel(dom::Element* root, const LayoutProveConfig& cfg) {
    if (auto* eng = hostEngine()) eng->flushLayoutForRead(root->document());
    ContainerModel cm;
    cm.root = root;
    const std::string disp = compStyle(root, "display");
    cm.display = (disp == "grid" || disp == "inline-grid") ? "grid" : "flex";
    const std::string dir = compStyle(root, "flex-direction");
    cm.isColumn = cm.display == "flex" && (dir == "column" || dir == "column-reverse");
    cm.isReverse = cm.display == "flex" && (dir == "row-reverse" || dir == "column-reverse");
    if (cm.display == "flex" && !cm.isColumn && compStyle(root, "direction") == "rtl") {
        cm.isReverse = !cm.isReverse;
    }
    const std::string wrap = compStyle(root, "flex-wrap");
    cm.flexWrap = cm.display == "flex" && (wrap == "wrap" || wrap == "wrap-reverse");
    cm.justifyContent = compStyle(root, "justify-content");
    auto unsupported = [&](const std::string& why) { if (cm.unsupported.empty()) cm.unsupported = why; };

    const std::string wm = compStyle(root, "writing-mode");
    if (!wm.empty() && wm != "horizontal-tb") unsupported("writing-mode " + wm);
    if (cm.isColumn && cm.flexWrap) unsupported("a wrapping column flex container");

    // The container's own gaps and padding are px in the model: in em or rem
    // they are that only while the font scale stays at 1.
    const FontPx rootFont = fontPxOf(root);
    const bool fontMoves = std::abs(cfg.fontScaleMin - 1.0) > 1e-9 || std::abs(cfg.fontScaleMax - 1.0) > 1e-9;
    auto ownPx = [&](const char* prop) -> double {
        const std::string g = compStyle(root, prop);
        if (g.empty() || g == "normal") return 0.0;
        Lin v;
        bool onW = false, pct = false;
        if (!parseLinearLength(g, rootFont, Lin{}, v, onW, pct) || pct || (fontMoves && v.f != 0.0)) {
            unsupported(std::string(prop) + " " + g + (v.f != 0.0 ? " while the font scale changes" : ""));
            return 0.0;
        }
        return v.at(0.0, 1.0);
    };
    ownPx("padding-left");   // (Their px are the box's, below.)
    ownPx("padding-right");
    const auto& rb = root->layoutBox();
    cm.padL = rb.padding.left; cm.padR = rb.padding.right;
    cm.borderL = rb.border.left; cm.borderR = rb.border.right;
    cm.inset = cm.padL + cm.padR + cm.borderL + cm.borderR;
    cm.colGap = ownPx("column-gap");
    cm.rowGap = ownPx("row-gap");
    if (cm.display == "grid") {
        std::string why;
        if (!parseGridTracks(compStyle(root, "grid-template-columns"), cm, why)) unsupported(why);
        const std::string flow = compStyle(root, "grid-auto-flow");
        if (!flow.empty() && flow != "row") unsupported("grid-auto-flow " + flow);
        if (cm.colTracks.empty() && !cm.autoRepeatGrid) cm.colTracks.push_back({true, true, 0.0, 1.0});
    }
    const std::string alignItems = compStyle(root, "align-items");
    const Lin avail = cm.avail();
    auto* eng = hostEngine();
    dom::Document* doc = root->document();
    htmlayout::layout::LayoutNode* rootLayoutNode =
        (eng && doc && doc->layoutRoot()) ? findLayoutNode(doc->layoutRoot(), root) : nullptr;

    std::vector<std::pair<int, FlexItemModel>> ordered;
    size_t gridItemIdx = 0;
    for (dom::Node* ch : root->childNodes()) {
        if (ch->nodeType() == dom::NodeType::Text) {
            auto* txt = static_cast<dom::TextNode*>(ch);
            bool nonWs = false;
            for (char c : txt->data()) {
                if (!std::isspace(static_cast<unsigned char>(c))) { nonWs = true; break; }
            }
            if (!nonWs) continue;
            // Anonymous flex/grid text item (htmlayout::layout::measureTextItem).
            htmlayout::layout::LayoutNode* tNode = nullptr;
            if (rootLayoutNode) {
                for (auto* lc : rootLayoutNode->children()) {
                    auto* ad = static_cast<dom::LayoutNodeAdapter*>(lc);
                    if (ad->isTextNode() && ad->textNodePtr() == txt) { tNode = lc; break; }
                }
            }
            if (!tNode || !eng || !eng->textMetrics()) {
                unsupported("text directly inside the container (an anonymous item)");
                continue;
            }
            const float fontSize = static_cast<float>(std::max(1.0, parsePx(compStyle(root, "font-size"), 16.0)));
            const auto savedRect = tNode->box.contentRect;
            float widestWord = 0.0f;
            const bool measured = htmlayout::layout::measureTextItem(
                rootLayoutNode, tNode, fontSize, *eng->textMetrics(), &widestWord);
            const double textW = static_cast<double>(tNode->box.contentRect.width);
            tNode->box.contentRect = savedRect;
            if (!measured || !std::isfinite(textW) || !std::isfinite(widestWord)) {
                unsupported("text directly inside the container (an anonymous item)");
                continue;
            }
            if (cfg.fontScaleMax - cfg.fontScaleMin > 1e-9) {
                for (const char* sp : {"letter-spacing", "word-spacing"}) {
                    const std::string sv = compStyle(root, sp);
                    if (!sv.empty() && sv != "normal" && parsePx(sv, 0.0) != 0.0) {
                        unsupported("anonymous text with non-zero " + std::string(sp) + " under font scaling");
                        break;
                    }
                }
            }
            FlexItemModel it;
            it.el = nullptr;
            it.isAnonymousText = true;
            it.liveWidth = static_cast<double>(savedRect.width);
            it.selector = buildVerifySelector(root) + " > #text";
            it.scalesWithFont = true;
            it.minContent = Lin{0.0, 0.0, static_cast<double>(widestWord)};
            it.maxContent = Lin{0.0, 0.0, textW};
            if (cm.display == "flex" && !cm.isColumn) {
                it.base = it.maxContent;
                it.widthAuto = true;
                it.minAuto = false;
                it.minSpec = it.minContent;
                it.grow = 0.0;
                it.shrink = 1.0;
            } else if (cm.display == "flex") {
                const std::string rootW = compStyle(root, "width");
                const bool stretches = (alignItems.empty() || alignItems == "normal" ||
                                        alignItems == "stretch" || alignItems == "legacy") &&
                                       (rootW.empty() || rootW == "auto");
                it.base = it.maxContent;
                it.crossAlign = alignItems;
                it.minAuto = true;
                if (stretches) {
                    it.widthAuto = true;
                    it.stretch = true;
                } else {
                    it.widthAuto = false;
                    it.widthSpec = it.maxContent;
                    it.stretch = false;
                }
            } else {
                it.base = it.maxContent;
                it.widthAuto = true;
                it.minAuto = true;
                it.stretch = false;
            }
            // Populate unbreakable text width for checkTextOverflow (column flex never wraps text items in htmlayout).
            const std::string ow = compStyle(root, "overflow-wrap");
            const std::string wb = compStyle(root, "word-break");
            std::string ovx = compStyle(root, "overflow-x");
            if (ovx.empty()) ovx = compStyle(root, "overflow");
            const bool clipsWithEllipsis =
                compStyle(root, "text-overflow") == "ellipsis" && !ovx.empty() && ovx != "visible";
            const bool scrollable = (ovx == "auto" || ovx == "scroll");
            const bool breaksWords = (ow == "break-word" || ow == "anywhere" || wb == "break-all");
            const std::string ws = compStyle(root, "white-space");
            const bool unbreakableLine = (ws == "nowrap" || ws == "pre") || (cm.display == "flex" && cm.isColumn);
            if (!scrollable && !clipsWithEllipsis && (unbreakableLine || !breaksWords)) {
                const double runW = unbreakableLine ? textW : static_cast<double>(widestWord);
                if (runW > 0.5) {
                    it.hasWordMetrics = true;
                    it.wordWAtFMin = runW * cfg.fontScaleMin;
                    it.wordWAtFMax = runW * cfg.fontScaleMax;
                    it.word = Lin{0.0, 0.0, runW};
                }
            }
            it.basis = it.base.at(rb.contentRect.width + cm.inset, 1.0);
            it.minW = it.minAuto ? 0.0 : it.minSpec.at(rb.contentRect.width + cm.inset, 1.0);
            it.maxW = 1e6;
            ++gridItemIdx;
            ordered.emplace_back(0, std::move(it));
            continue;
        }
        if (ch->nodeType() != dom::NodeType::Element) continue;
        auto* cel = static_cast<dom::Element*>(ch);
        const std::string cdisp = compStyle(cel, "display");
        if (cdisp == "none") continue;
        const std::string pos = compStyle(cel, "position");
        if (pos == "absolute" || pos == "fixed") continue;
        if (cdisp == "contents") unsupported("a display: contents child");
        if (cm.display == "grid" && isPlacedExplicitly(cel)) unsupported("a grid item placed explicitly");

        FlexItemModel it;
        it.el = cel;
        it.selector = buildVerifySelector(cel);
        const auto& cb = cel->layoutBox();
        const double curW = rb.contentRect.width + cm.inset;
        // In CSS Grid, percentage widths/margins/paddings on a grid item resolve
        // against its grid track (column) width, NOT the grid container width.
        Lin itemAvail = avail;
        bool gridFixedTrack = false;
        if (cm.display == "grid") {
            if (cm.autoRepeatGrid) {
                if (!cm.autoRepeatTrack.isFr) {
                    itemAvail = constLin(cm.autoRepeatTrack.value);
                    gridFixedTrack = true;
                }
            } else if (!cm.colTracks.empty()) {
                const size_t col = gridItemIdx % cm.colTracks.size();
                if (!cm.colTracks[col].isFr) {
                    itemAvail = constLin(cm.colTracks[col].value);
                    gridFixedTrack = true;
                }
            }
        }
        ++gridItemIdx;
        bool itemDependsOnW = false;
        bool itemRawPct = false;
        if (!parseItemMargin(cel, "margin-left", itemAvail, it.mLeftLin, itemDependsOnW, itemRawPct)) {
            unsupported("margin-left: " + compStyle(cel, "margin-left") + " on " + it.selector);
        }
        if (!parseItemMargin(cel, "margin-right", itemAvail, it.mRightLin, itemDependsOnW, itemRawPct)) {
            unsupported("margin-right: " + compStyle(cel, "margin-right") + " on " + it.selector);
        }
        Lin pLeftLin, pRightLin;
        if (!parseItemPadding(cel, "padding-left", cb.padding.left, itemAvail, pLeftLin, itemDependsOnW, itemRawPct)) {
            unsupported("padding-left: " + compStyle(cel, "padding-left") + " on " + it.selector);
        }
        if (!parseItemPadding(cel, "padding-right", cb.padding.right, itemAvail, pRightLin, itemDependsOnW, itemRawPct)) {
            unsupported("padding-right: " + compStyle(cel, "padding-right") + " on " + it.selector);
        }
        it.pbXLin = pLeftLin + pRightLin + constLin(cb.border.left + cb.border.right);
        it.pbX = it.pbXLin.at(curW, 1.0);
        it.mLeft = it.mLeftLin.at(curW, 1.0);
        it.mRight = it.mRightLin.at(curW, 1.0);
        it.mTop = parsePx(compStyle(cel, "margin-top"), 0.0);
        it.mBottom = parsePx(compStyle(cel, "margin-bottom"), 0.0);
        const std::string ov = compStyle(cel, "overflow-x");
        const std::string ovAll = compStyle(cel, "overflow");
        it.scrollContainer = (!ov.empty() && ov != "visible" && ov != "clip") ||
                             (ov.empty() && !ovAll.empty() && ovAll != "visible" && ovAll != "clip");
        it.scalesWithFont = hasTextDescendant(cel);
        if (it.scalesWithFont && cfg.fontScaleMax - cfg.fontScaleMin > 1e-9 && !textOnlyContent(cel)) {
            unsupported(it.selector + " mixes text with boxes that do not scale with the font");
        }

        double minC = 0.0, maxC = 0.0;
        if (!intrinsicWidths(cel, minC, maxC)) unsupported("no layout for " + it.selector);
        const double fK = it.scalesWithFont ? 1.0 : 0.0;
        // (Content widths are taken to scale with the font: c*F, measured at F = 1.)
        it.minContent = it.pbXLin + Lin{minC * (1.0 - fK), 0.0, minC * fK};
        it.maxContent = it.pbXLin + Lin{maxC * (1.0 - fK), 0.0, maxC * fK};

        const bool borderBox = compStyle(cel, "box-sizing") == "border-box";
        const FontPx itemFont = fontPxOf(cel);
        auto value = [&](const char* prop, const char* autoWord, Lin& out) -> LenKind {
            const std::string raw = compStyle(cel, prop);
            const LenKind k = parseWidthValue(raw, itemFont, autoWord, borderBox, it.pbXLin, itemAvail, it.minContent,
                                              it.maxContent, out, itemDependsOnW, itemRawPct);
            if (k == LenKind::Unsupported) unsupported(std::string(prop) + ": " + raw + " on " + it.selector);
            return k;
        };
        it.widthAuto = value("width", "auto", it.widthSpec) != LenKind::Value;
        it.minAuto = value("min-width", "auto", it.minSpec) != LenKind::Value;
        it.hasMax = value("max-width", "none", it.maxSpec) == LenKind::Value;

        it.autoML = compStyle(cel, "margin-left") == "auto";
        it.autoMR = compStyle(cel, "margin-right") == "auto";
        if (cm.display == "flex" && !cm.isColumn) {
            Lin basis;
            const std::string fb = compStyle(cel, "flex-basis");
            if (fb == "content") {
                it.base = it.maxContent;
            } else if (value("flex-basis", "auto", basis) == LenKind::Value) {
                it.base = basis;
            } else {
                it.base = it.widthAuto ? it.maxContent : it.widthSpec;
            }
            it.grow = std::max(0.0, parsePx(compStyle(cel, "flex-grow"), 0.0));
            it.shrink = std::max(0.0, parsePx(compStyle(cel, "flex-shrink"), 1.0));
        } else {
            it.base = it.widthAuto ? it.maxContent : it.widthSpec;
            std::string as = compStyle(cel, cm.display == "grid" ? "justify-self" : "align-self");
            if (as.empty() || as == "auto") as = cm.display == "grid" ? compStyle(root, "justify-items") : alignItems;
            it.crossAlign = as;
            const bool autoMargin = it.autoML || it.autoMR;
            it.stretch = (as.empty() || as == "normal" || as == "stretch" || as == "legacy") && !autoMargin;
        }
        if (itemRawPct && cm.display == "grid" && !gridFixedTrack) {
            unsupported("percentage width/margin/padding on grid item in fr track (" + it.selector + ")");
        } else if (itemDependsOnW && cm.display != "grid") {
            cm.hasPercent = true;
        }

        measureElementWordBounds(cel, cfg, it);
        if (it.hasWordMetrics) {
            const double dF = cfg.fontScaleMax - cfg.fontScaleMin;
            const double slope = dF > 1e-9 ? (it.wordWAtFMax - it.wordWAtFMin) / dF : 0.0;
            it.word = Lin{it.wordWAtFMin - slope * cfg.fontScaleMin, 0.0, slope};
        }

        // Values at the current width and F = 1, which the repair heuristics read.
        it.basis = it.base.at(curW, 1.0);
        it.minW = it.minAuto ? 0.0 : it.minSpec.at(curW, 1.0);
        it.maxW = it.hasMax ? it.maxSpec.at(curW, 1.0) : 1e6;

        int order = 0;
        if (cm.display == "flex") order = static_cast<int>(parsePx(compStyle(cel, "order"), 0.0));
        ordered.emplace_back(order, std::move(it));
    }
    std::stable_sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (auto& [o, it] : ordered) cm.items.push_back(std::move(it));
    if (cm.items.size() > 64) unsupported("more than 64 items");

    if (cm.display == "grid" && cm.autoRepeatGrid && cm.unsupported.empty()) {
        const double patPx = cm.autoRepeatTrack.isFr ? cm.autoRepeatTrack.minPx : cm.autoRepeatTrack.value;
        const double curAvail = rb.contentRect.width;
        const double denom = patPx + cm.colGap;
        int k = (patPx > 0.0 && denom > 0.0)
            ? std::max(1, static_cast<int>(std::floor((curAvail + cm.colGap) / denom)))
            : 1;
        if (cm.autoRepeatFit && !cm.items.empty()) {
            k = std::min(k, static_cast<int>(cm.items.size()));
        }
        k = std::clamp(k, 1, 64);
        cm.colTracks.assign(static_cast<size_t>(k), cm.autoRepeatTrack);
    }

    // The model at the container's current width must give the widths and margins the engine laid out:
    // anything it misreads (placement or sizes computed style does not show) shows here.
    if (cm.unsupported.empty() && !cm.items.empty()) {
        const double W0 = rb.contentRect.width + cm.inset;
        const std::vector<double> w = layoutWidthsAt(cm, W0, 1.0);
        for (size_t i = 0; i < cm.items.size(); ++i) {
            if (cm.items[i].isAnonymousText) {
                const double live = cm.items[i].liveWidth;
                if (std::abs(live - w[i]) > 1.0) {
                    char buf[160];
                    std::snprintf(buf, sizeof(buf), " is %.1fpx wide at the current width %.1fpx, and the model gives %.1fpx",
                                  live, W0, w[i]);
                    unsupported(cm.items[i].selector + buf);
                    break;
                }
                continue;
            }
            const auto& cb = cm.items[i].el->layoutBox();
            const double live = cb.contentRect.width + cb.padding.left + cb.padding.right +
                                cb.border.left + cb.border.right;
            if (std::abs(live - w[i]) > 1.0) {
                char buf[160];
                std::snprintf(buf, sizeof(buf), " is %.1fpx wide at the current width %.1fpx, and the model gives %.1fpx",
                              live, W0, w[i]);
                unsupported(cm.items[i].selector + buf);
                break;
            }
            const bool autoML = compStyle(cm.items[i].el, "margin-left") == "auto";
            const bool autoMR = compStyle(cm.items[i].el, "margin-right") == "auto";
            const double modML = cm.items[i].mLeftLin.at(W0, 1.0);
            const double modMR = cm.items[i].mRightLin.at(W0, 1.0);
            if ((!autoML && std::abs(cb.margin.left - modML) > 1.0) ||
                (!autoMR && std::abs(cb.margin.right - modMR) > 1.0)) {
                char buf[180];
                std::snprintf(buf, sizeof(buf),
                              " has live horizontal margins (%.1f, %.1f) at width %.1fpx, and the model gives (%.1f, %.1f)",
                              cb.margin.left, cb.margin.right, W0, modML, modMR);
                unsupported(cm.items[i].selector + buf);
                break;
            }
        }
    }
    return cm;
}

}  // namespace bro::bronze_host::verify_layout_detail
