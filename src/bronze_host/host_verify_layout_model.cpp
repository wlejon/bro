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
#include "layout/formatting_context.h"
#include "layout/skia_text_metrics.h"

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

bool hasPercent(const dom::Element* el, std::initializer_list<const char*> props, std::string& which) {
    for (const char* p : props) {
        const std::string v = compStyle(el, p);
        if (v.find('%') != std::string::npos || v.find('(') != std::string::npos) {
            which = std::string(p) + ": " + v;
            return true;
        }
    }
    return false;
}

enum class LenKind { Auto, Value, Unsupported };

// A width-like value as a border-box Lin: px, a percentage of the content box of the container
// (avail), or the intrinsic keywords. `autoWord` is the value's auto ("auto", "none", "normal").
LenKind parseWidthValue(const std::string& raw, const char* autoWord, bool borderBox, double pbX,
                        Lin avail, Lin minC, Lin maxC, Lin& out, bool& percent) {
    if (raw.empty() || raw == autoWord) return LenKind::Auto;
    if (raw == "min-content") { out = minC; return LenKind::Value; }
    if (raw == "max-content") { out = maxC; return LenKind::Value; }
    char* end = nullptr;
    const double v = std::strtod(raw.c_str(), &end);
    if (end == raw.c_str() || !std::isfinite(v)) return LenKind::Unsupported;
    const std::string unit(end);
    Lin box;
    if (unit == "px" || (unit.empty() && v == 0.0)) {
        box = constLin(v);
    } else if (unit == "%") {
        box = (v / 100.0) * avail;
        percent = true;
    } else {
        return LenKind::Unsupported;
    }
    out = borderBox ? box : box + constLin(pbX);
    return LenKind::Value;
}

double marginPx(const dom::Element* el, const char* prop) {
    const std::string raw = compStyle(el, prop);
    if (raw == "auto") return 0.0;  // auto margins take no space when there is none to spare
    return parsePx(raw, 0.0);
}

// grid-template-columns as px and fr tracks, with repeat(<count>, ...) expanded.
bool parseTracks(const std::string& raw, std::vector<GridTrackSpec>& out, std::string& why) {
    out.clear();
    if (raw.empty() || raw == "none") return true;
    std::vector<std::string> toks;
    {
        std::string cur;
        int paren = 0;
        for (char ch : raw) {
            if (ch == '(') ++paren;
            if (ch == ')') --paren;
            if (std::isspace(static_cast<unsigned char>(ch)) && paren == 0) {
                if (!cur.empty()) toks.push_back(cur);
                cur.clear();
            } else {
                cur.push_back(ch);
            }
        }
        if (!cur.empty()) toks.push_back(cur);
    }
    auto one = [&](const std::string& t) -> bool {
        char* end = nullptr;
        const double v = std::strtod(t.c_str(), &end);
        if (end == t.c_str() || !std::isfinite(v) || v < 0.0) return false;
        const std::string unit(end);
        if (unit == "fr") { out.push_back({true, v}); return true; }
        if (unit == "px") { out.push_back({false, v}); return true; }
        return false;
    };
    for (const std::string& t : toks) {
        if (t.rfind("repeat(", 0) == 0 && t.back() == ')') {
            const std::string inner = t.substr(7, t.size() - 8);
            const size_t comma = inner.find(',');
            if (comma == std::string::npos) { why = "grid track '" + t + "'"; return false; }
            char* end = nullptr;
            const long n = std::strtol(inner.c_str(), &end, 10);
            if (end == inner.c_str() || n < 1 || n > 64) { why = "grid track '" + t + "' (auto-fill / auto-fit)"; return false; }
            std::istringstream iss(inner.substr(comma + 1));
            std::vector<std::string> sub;
            std::string s;
            while (iss >> s) sub.push_back(s);
            for (long k = 0; k < n; ++k) {
                for (const std::string& st : sub) {
                    if (!one(st)) { why = "grid track '" + st + "'"; return false; }
                }
            }
            continue;
        }
        if (!one(t)) { why = "grid track '" + t + "' (only px and fr tracks are modelled)"; return false; }
    }
    return true;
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
    double lo = it.pbX;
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
        outer[k] = it.mLeft + it.mRight;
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
        auto inner = [&](size_t k) { return std::max(0.0, base[k] - cm.items[first + k].pbX); };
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
            const bool fixed = (i % C) < cm.colTracks.size() && !cm.colTracks[i % C].isFr;
            w[i] = gridItemWidth(cm.items[i], tracks[i % C], fixed, W, F);
        }
        return w;
    }
    if (cm.isColumn) {
        for (size_t i = 0; i < n; ++i) {
            const FlexItemModel& it = cm.items[i];
            const double room = avail - it.mLeft - it.mRight;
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
            const double hyp = clampSize(it.base.at(W, F), loAt(it, true, W, F), hiAt(it, W, F)) + it.mLeft + it.mRight;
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
    return (it.widthAuto ? lo : clampSize(it.widthSpec.at(W, F), lo, hiAt(it, W, F))) + it.mLeft + it.mRight;
}

// CSS Grid 12.7 for px and fr column tracks: an fr track (minmax(auto, <n>fr)) is at least the
// largest minimum contribution of its items, and shares what the fixed tracks and gaps leave.
std::vector<double> gridTracksAt(const ContainerModel& cm, double W, double F, std::vector<double>* baseOut) {
    const size_t C = std::max<size_t>(1, cm.colTracks.size());
    std::vector<double> base(C, 0.0), width(C, 0.0);
    std::vector<bool> flexible(C, false);
    for (size_t i = 0; i < cm.items.size(); ++i) {
        base[i % C] = std::max(base[i % C], gridContribution(cm.items[i], W, F));
    }
    double leftover = cm.avail().at(W, F) - (C > 1 ? cm.colGap * static_cast<double>(C - 1) : 0.0);
    double sumFr = 0.0;
    for (size_t c = 0; c < C; ++c) {
        const GridTrackSpec t = c < cm.colTracks.size() ? cm.colTracks[c] : GridTrackSpec{true, 1.0};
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
    const double room = track - it.mLeft - it.mRight;
    double lo = loAt(it, true, W, F);
    // In a fixed track the content-based minimum is held to the track (CSS Grid 6.6).
    if (fixedTrack && it.minAuto) lo = std::max(it.pbX, std::min(lo, room));
    const double hi = hiAt(it, W, F);
    if (!it.widthAuto) return clampSize(it.widthSpec.at(W, F), lo, hi);
    if (it.stretch) return clampSize(room, lo, hi);
    return clampSize(std::min(it.maxContent.at(W, F), std::max(it.minContent.at(W, F), room)), lo, hi);
}

std::vector<Lin> itemForms(const ContainerModel& cm, const FlexItemModel& it) {
    std::vector<Lin> f = {it.base, it.minContent, it.maxContent, constLin(it.pbX),
                          cm.avail() - constLin(it.mLeft + it.mRight)};
    if (!it.widthAuto) f.push_back(it.widthSpec);
    if (!it.minAuto) f.push_back(it.minSpec);
    if (it.hasMax) f.push_back(it.maxSpec);
    if (it.hasWordMetrics) f.push_back(it.word + constLin(it.pbX));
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
    auto inBox = [&](double W, double F) {
        return W >= W0 - 1e-9 && W <= W1 + 1e-9 && F >= F0 - 1e-9 && F <= F1 + 1e-9;
    };
    auto add = [&](double W, double F) {
        if (std::isfinite(W) && std::isfinite(F) && inBox(W, F)) {
            pts.push_back({std::clamp(W, W0, W1), std::clamp(F, F0, F1)});
        }
    };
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
    const std::string wrap = compStyle(root, "flex-wrap");
    cm.flexWrap = cm.display == "flex" && (wrap == "wrap" || wrap == "wrap-reverse");
    auto unsupported = [&](const std::string& why) { if (cm.unsupported.empty()) cm.unsupported = why; };

    const std::string wm = compStyle(root, "writing-mode");
    if (!wm.empty() && wm != "horizontal-tb") unsupported("writing-mode " + wm);
    if (cm.isColumn && cm.flexWrap) unsupported("a wrapping column flex container");

    {
        std::string which;
        if (hasPercent(root, {"padding-left", "padding-right"}, which)) unsupported("container " + which);
    }
    const auto& rb = root->layoutBox();
    cm.padL = rb.padding.left; cm.padR = rb.padding.right;
    cm.borderL = rb.border.left; cm.borderR = rb.border.right;
    cm.inset = cm.padL + cm.padR + cm.borderL + cm.borderR;
    auto gapPx = [&](const char* prop) -> double {
        const std::string g = compStyle(root, prop);
        if (g.empty() || g == "normal") return 0.0;
        if (g.find('%') != std::string::npos || g.find('(') != std::string::npos) {
            unsupported(std::string(prop) + " " + g);
            return 0.0;
        }
        return parsePx(g, 0.0);
    };
    cm.colGap = gapPx("column-gap");
    cm.rowGap = gapPx("row-gap");
    if (cm.display == "grid") {
        std::string why;
        if (!parseTracks(compStyle(root, "grid-template-columns"), cm.colTracks, why)) unsupported(why);
        const std::string flow = compStyle(root, "grid-auto-flow");
        if (!flow.empty() && flow != "row") unsupported("grid-auto-flow " + flow);
        if (cm.colTracks.empty()) cm.colTracks.push_back({true, 1.0});
    }
    const std::string alignItems = compStyle(root, "align-items");
    const Lin avail = cm.avail();

    std::vector<std::pair<int, FlexItemModel>> ordered;
    for (dom::Node* ch : root->childNodes()) {
        if (ch->nodeType() == dom::NodeType::Text) {
            for (char c : static_cast<const dom::TextNode*>(ch)->data()) {
                if (!std::isspace(static_cast<unsigned char>(c))) {
                    unsupported("text directly inside the container (an anonymous item)");
                    break;
                }
            }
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
        {
            std::string which;
            if (hasPercent(cel, {"padding-left", "padding-right", "margin-left", "margin-right"}, which)) {
                unsupported(which + " on " + it.selector);
            }
        }
        const auto& cb = cel->layoutBox();
        it.mLeft = marginPx(cel, "margin-left");
        it.mRight = marginPx(cel, "margin-right");
        it.mTop = marginPx(cel, "margin-top");
        it.mBottom = marginPx(cel, "margin-bottom");
        it.pbX = cb.padding.left + cb.padding.right + cb.border.left + cb.border.right;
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
        it.minContent = Lin{it.pbX + minC * (1.0 - fK), 0.0, minC * fK};
        it.maxContent = Lin{it.pbX + maxC * (1.0 - fK), 0.0, maxC * fK};

        const bool borderBox = compStyle(cel, "box-sizing") == "border-box";
        auto value = [&](const char* prop, const char* autoWord, Lin& out) -> LenKind {
            const std::string raw = compStyle(cel, prop);
            const LenKind k = parseWidthValue(raw, autoWord, borderBox, it.pbX, avail, it.minContent,
                                              it.maxContent, out, cm.hasPercent);
            if (k == LenKind::Unsupported) unsupported(std::string(prop) + ": " + raw + " on " + it.selector);
            return k;
        };
        it.widthAuto = value("width", "auto", it.widthSpec) != LenKind::Value;
        it.minAuto = value("min-width", "auto", it.minSpec) != LenKind::Value;
        it.hasMax = value("max-width", "none", it.maxSpec) == LenKind::Value;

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
            const bool autoMargin = compStyle(cel, "margin-left") == "auto" || compStyle(cel, "margin-right") == "auto";
            it.stretch = (as.empty() || as == "normal" || as == "stretch" || as == "legacy") && !autoMargin;
        }

        measureElementWordBounds(cel, cfg, it);
        if (it.hasWordMetrics) {
            const double dF = cfg.fontScaleMax - cfg.fontScaleMin;
            const double slope = dF > 1e-9 ? (it.wordWAtFMax - it.wordWAtFMin) / dF : 0.0;
            it.word = Lin{it.wordWAtFMin - slope * cfg.fontScaleMin, 0.0, slope};
        }

        // Values at the current width and F = 1, which the repair heuristics read.
        const double curW = rb.contentRect.width + cm.inset;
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

    // The model at the container's current width must give the widths the engine laid out:
    // anything it misreads (placement or sizes computed style does not show) shows here.
    if (cm.unsupported.empty() && !cm.items.empty()) {
        const double W0 = rb.contentRect.width + cm.inset;
        const std::vector<double> w = layoutWidthsAt(cm, W0, 1.0);
        for (size_t i = 0; i < cm.items.size(); ++i) {
            const auto& cb = cm.items[i].el->layoutBox();
            const double live = cb.contentRect.width + cm.items[i].pbX;
            if (std::abs(live - w[i]) > 1.0) {
                char buf[160];
                std::snprintf(buf, sizeof(buf), " is %.1fpx wide at the current width %.1fpx, and the model gives %.1fpx",
                              live, W0, w[i]);
                unsupported(cm.items[i].selector + buf);
                break;
            }
        }
    }
    return cm;
}

}  // namespace bro::bronze_host::verify_layout_detail
