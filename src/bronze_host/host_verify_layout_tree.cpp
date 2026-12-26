// bro.verify.proveLayout beyond one container:
//   1. HarfBuzz widths of an item's longest unbreakable text at fontScaleMin and fontScaleMax
//   2. Nested flex / grid containers, proved over the widths their parent can give them
//   3. @media (width) regimes: the width range split where the page's media queries change,
//      each regime proved with the styles that hold in it

#include "bronze_host/host_verify_layout_internal.h"

#include "bronze_host/host_runtime.h"
#include "dom/document.h"
#include "dom/text_node.h"
#include "engine/engine.h"
#include "render/renderer.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace bro::bronze_host::verify_layout_detail {

namespace {

constexpr int kMaxDepth = 8;

std::string collectDirectText(const dom::Element* el) {
    std::string out;
    for (const dom::Node* n : el->childNodes()) {
        if (n->nodeType() == dom::NodeType::Text) {
            if (!out.empty()) out.push_back(' ');
            out += static_cast<const dom::TextNode*>(n)->data();
        }
    }
    return out;
}

int parseFontWeight(const std::string& raw) {
    if (raw == "bold" || raw == "bolder") return 700;
    if (raw == "normal" || raw == "lighter" || raw.empty()) return 400;
    int w = std::atoi(raw.c_str());
    return (w >= 100 && w <= 1000) ? w : 400;
}

std::string firstFontFamily(const std::string& raw) {
    if (raw.empty()) return "sans-serif";
    size_t comma = raw.find(',');
    std::string first = (comma == std::string::npos) ? raw : raw.substr(0, comma);
    auto trim = [](std::string& s) {
        while (!s.empty() && (std::isspace(static_cast<unsigned char>(s.front())) || s.front() == '"' || s.front() == '\''))
            s.erase(s.begin());
        while (!s.empty() && (std::isspace(static_cast<unsigned char>(s.back())) || s.back() == '"' || s.back() == '\''))
            s.pop_back();
    };
    trim(first);
    return first.empty() ? "sans-serif" : first;
}

// The viewport widths where a width media query of the CSS changes. Only @media preludes are
// read; a length there in em or rem is 16px each (media queries use the initial font size).
// A max-width bound turns off just above its value.
// Returns false when the CSS has a query on the width that is not a width bound (aspect-ratio,
// orientation, a container query).
bool scanCssMediaBreakpoints(const std::string& css, std::set<double>& out) {
    bool modelled = css.find("@container") == std::string::npos;
    size_t pos = 0;
    while ((pos = css.find("@media", pos)) != std::string::npos) {
        const size_t brace = css.find('{', pos);
        if (brace == std::string::npos) break;
        const std::string prelude = css.substr(pos + 6, brace - pos - 6);
        pos = brace;
        if (prelude.find("aspect-ratio") != std::string::npos || prelude.find("orientation") != std::string::npos) {
            modelled = false;
        }
        if (prelude.find("width") == std::string::npos) continue;
        for (size_t i = 0; i < prelude.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(prelude[i])) || (i > 0 && (std::isalnum(static_cast<unsigned char>(prelude[i - 1])) || prelude[i - 1] == '.'))) {
                continue;
            }
            char* end = nullptr;
            const double v = std::strtod(prelude.c_str() + i, &end);
            const size_t after = static_cast<size_t>(end - prelude.c_str());
            double px = -1.0;
            if (prelude.compare(after, 2, "px") == 0) px = v;
            else if (prelude.compare(after, 3, "rem") == 0 || prelude.compare(after, 2, "em") == 0) px = v * 16.0;
            if (px > 0.0) {
                // "max-width: X" (or "width <= X") holds up to X: the change is just above it.
                const size_t key = prelude.rfind("width", i);
                const std::string head = key == std::string::npos ? "" : prelude.substr(key >= 4 ? key - 4 : 0, i - (key >= 4 ? key - 4 : 0));
                const bool upper = head.find("max") != std::string::npos || head.find('<') != std::string::npos;
                out.insert(upper ? px + 0.01 : px);
            }
            i = after;
        }
    }
    return modelled;
}

void collectStyleSheets(dom::Node* node, std::string& cssAccum) {
    if (!node) return;
    if (node->nodeType() == dom::NodeType::Element) {
        auto* el = static_cast<dom::Element*>(node);
        std::string tag = el->tagName();
        for (char& c : tag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (tag == "style") {
            for (dom::Node* ch : el->childNodes()) {
                if (ch->nodeType() == dom::NodeType::Text) {
                    cssAccum += static_cast<const dom::TextNode*>(ch)->data();
                    cssAccum.push_back('\n');
                }
            }
        }
    }
    for (dom::Node* ch : node->childNodes()) collectStyleSheets(ch, cssAccum);
}

bool containsFlexOrGrid(const dom::Element* el, int depth = 0) {
    if (!el || depth > 64) return false;
    for (const dom::Node* n : el->childNodes()) {
        if (n->nodeType() != dom::NodeType::Element) continue;
        const auto* c = static_cast<const dom::Element*>(n);
        if (compStyle(c, "display") == "none") continue;
        if (isFlexOrGrid(c) || containsFlexOrGrid(c, depth + 1)) return true;
    }
    return false;
}

bool isBlockLevelInFlow(const dom::Element* el) {
    const std::string d = compStyle(el, "display");
    const std::string pos = compStyle(el, "position");
    const std::string fl = compStyle(el, "float");
    return (d == "block" || d == "flex" || d == "grid" || d == "flow-root" || d == "list-item") &&
           pos != "absolute" && pos != "fixed" && (fl.empty() || fl == "none");
}

bool isBlockContainerDisplay(const std::string& d) {
    return d == "block" || d == "flow-root" || d == "list-item" || d == "inline-block";
}

bool hasNonConstantHorizEdges(const dom::Element* el, bool checkMargin) {
    auto bad = [&](const char* prop) {
        const std::string v = compStyle(el, prop);
        return v.find('%') != std::string::npos || v.find('(') != std::string::npos;
    };
    if (bad("padding-left") || bad("padding-right")) return true;
    if (checkMargin && (bad("margin-left") || bad("margin-right"))) return true;
    return false;
}

bool inFontUnits(const dom::Element* el, const char* prop) {
    const std::string v = compStyle(el, prop);
    size_t at = v.size();
    while (at > 0 && std::isalpha(static_cast<unsigned char>(v[at - 1]))) --at;
    return at > 0 && isFontUnit(v.substr(at));
}

// Horizontal padding and border by font scale: padding in em, rem and the like goes with it.
// (The box has them at 1.)
Lin insetOf(const dom::Element* el) {
    const auto& b = el->layoutBox();
    Lin in = constLin(b.border.left + b.border.right);
    const auto add = [&](const char* prop, double px) { in = in + (inFontUnits(el, prop) ? Lin{0.0, 0.0, px} : constLin(px)); };
    add("padding-left", b.padding.left);
    add("padding-right", b.padding.right);
    return in;
}

// What the only-by-font-scale bounds of a box say of a child that fills its content box.
std::vector<Lin> floorsInside(const std::vector<Lin>& floors, const dom::Element* parent, const dom::Element* child) {
    const std::string w = compStyle(child, "width"), pos = compStyle(child, "position");
    if ((!w.empty() && w != "auto") || pos == "absolute" || pos == "fixed") return {};
    const Lin off = insetOf(parent) + constLin(parsePx(compStyle(child, "margin-left"), 0.0) + parsePx(compStyle(child, "margin-right"), 0.0));
    std::vector<Lin> in;
    for (const Lin& f : floors) in.push_back(f - off);
    return in;
}

bool isAbsContainingBlock(const dom::Element* el) {
    if (!el) return false;
    const std::string pos = compStyle(el, "position");
    if (pos == "relative" || pos == "absolute" || pos == "fixed" || pos == "sticky") return true;
    const std::string tr = compStyle(el, "transform");
    if (!tr.empty() && tr != "none") return true;
    const std::string fl = compStyle(el, "filter");
    if (!fl.empty() && fl != "none") return true;
    const std::string ct = compStyle(el, "contain");
    if (ct.find("layout") != std::string::npos || ct.find("paint") != std::string::npos ||
        ct == "strict" || ct == "content") {
        return true;
    }
    return false;
}

bool parseStrictSignedPx(const std::string& raw, double& out) {
    if (raw.empty() || raw == "auto") { out = 0.0; return true; }
    char* end = nullptr;
    const double v = std::strtod(raw.c_str(), &end);
    if (end == raw.c_str() || !std::isfinite(v)) return false;
    const std::string u(end);
    if (u == "px" || (u.empty() && v == 0.0)) { out = v; return true; }
    return false;
}

bool viewportOffset(dom::Element* root, const LayoutProveConfig& cfg, double& offset);

bool parentMatchesViewportExactly(const dom::Element* parent, const LayoutProveConfig& cfg) {
    if (!parent) return false;
    std::string tag = parent->tagName();
    for (char& c : tag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (tag != "body" && tag != "html") return false;
    const auto& plb = parent->layoutBox();
    if (plb.padding.left + plb.padding.right + plb.border.left + plb.border.right > 0.5) return false;
    double off = 0.0;
    if (!viewportOffset(const_cast<dom::Element*>(parent), cfg, off)) return false;
    return std::abs(off) <= 0.5;
}

// The border-box widths a child takes inside a parent whose border-box spans [parentMin, parentMax]
// and whose content box spans [innerMin, innerMax]. Supports in-flow block-level children and
// inset-positioned (position: absolute/fixed; left + right) frames whose containing block is verified.
bool childWidthRange(const dom::Element* parent, const dom::Element* el,
                     double parentMin, double parentMax, double innerMin, double innerMax,
                     const LayoutProveConfig& cfg, double& lo, double& hi) {
    const auto& b = el->layoutBox();
    double mL = 0.0, mR = 0.0;
    if (!parseStrictSignedPx(compStyle(el, "margin-left"), mL)) return false;
    if (!parseStrictSignedPx(compStyle(el, "margin-right"), mR)) return false;
    const double m = mL + mR;
    const double pb = b.padding.left + b.padding.right + b.border.left + b.border.right;
    const Lin pbLin = insetOf(el);
    const bool borderBox = compStyle(el, "box-sizing") == "border-box";
    const std::string minW = compStyle(el, "min-width");
    if (!minW.empty() && minW != "auto" && minW != "0" && minW != "0px") return false;
    const std::string maxW = compStyle(el, "max-width");
    if (!maxW.empty() && maxW != "none") return false;
    const std::string w = compStyle(el, "width");
    const std::string pos = compStyle(el, "position");
    const std::string fl = compStyle(el, "float");
    if ((pos == "absolute" || pos == "fixed") && (fl.empty() || fl == "none")) {
        if (pos == "fixed") {
            if (!parentMatchesViewportExactly(parent, cfg)) return false;
        } else {
            const bool parentIsCb = isAbsContainingBlock(parent);
            if (!parentIsCb) {
                if (!parentMatchesViewportExactly(parent, cfg)) return false;
                if (auto* pNode = parent->parentNode(); pNode && pNode->nodeType() == dom::NodeType::Element) {
                    if (isAbsContainingBlock(static_cast<const dom::Element*>(pNode))) return false;
                }
            }
        }
        const std::string ls = compStyle(el, "left");
        const std::string rs = compStyle(el, "right");
        if (ls.empty() || ls == "auto" || rs.empty() || rs == "auto") return false;
        double lv = 0.0, rv = 0.0;
        if (!parseStrictSignedPx(ls, lv) || !parseStrictSignedPx(rs, rv)) return false;
        if (!w.empty() && w != "auto") return false;
        const auto& plb = parent->layoutBox();
        const double pBorderH = plb.border.left + plb.border.right;
        const double cbMin = std::max(0.0, parentMin - pBorderH);
        const double cbMax = std::max(cbMin, parentMax - pBorderH);
        const double cbCur = plb.contentRect.width + plb.padding.left + plb.padding.right;
        const double liveW = b.contentRect.width + pb;
        const double predCur = std::max(0.0, cbCur - lv - rv - m);
        if (std::abs(liveW - predCur) > 1.0) return false;
        lo = std::max(0.0, cbMin - lv - rv - m);
        hi = std::max(lo, cbMax - lv - rv - m);
        return true;
    }
    if (!isBlockLevelInFlow(el)) return false;
    if (w.empty() || w == "auto") {
        lo = std::max(0.0, innerMin - m);
        hi = std::max(lo, innerMax - m);
        return true;
    }
    char* end = nullptr;
    const double v = std::strtod(w.c_str(), &end);
    if (end == w.c_str()) return false;
    const std::string unit(end);
    if (unit == "px") {
        lo = borderBox ? v : v + pbLin.at(0.0, cfg.fontScaleMin);
        hi = borderBox ? v : v + pbLin.at(0.0, cfg.fontScaleMax);
        return true;
    }
    if (unit == "%") {
        lo = innerMin * v / 100.0 + (borderBox ? 0.0 : pbLin.at(0.0, cfg.fontScaleMin));
        hi = innerMax * v / 100.0 + (borderBox ? 0.0 : pbLin.at(0.0, cfg.fontScaleMax));
        return true;
    }
    return false;
}

void walkNestedContainers(dom::Element* el, double wMin, double wMax, const std::vector<Lin>& floors,
                          const LayoutProveConfig& cfg,
                          int depth, LayoutProveReport& rep) {
    if (!el || compStyle(el, "display") == "none") return;
    if (depth > kMaxDepth) {
        if (isFlexOrGrid(el) || containsFlexOrGrid(el)) {
            rep.unsupported.push_back({buildVerifySelector(el), "container", "nested deeper than 8 containers"});
        }
        return;
    }
    if (isFlexOrGrid(el)) {
        LayoutProveConfig subCfg = cfg;
        subCfg.widthMin = std::max(1.0, wMin);
        subCfg.widthMax = std::max(subCfg.widthMin, wMax);
        subCfg.widthFloors = floors;
        subCfg.checkMedia = false;  // the media viewport is the outer regime's
        subCfg.minApca = 0.0;       // contrast was checked over the whole subtree once
        subCfg.minWcag = 0.0;
        ContainerModel subCm;
        proveSingleContainer(el, subCfg, depth, subCm, rep);
        if (cfg.recursive && !subCm.items.empty() && subCm.unsupported.empty()) {
            proveNestedContainers(subCm, subCfg, depth, rep);
        }
        return;
    }
    // A block container: its children share its content box (or padding box for positioned frames).
    if (!isBlockContainerDisplay(compStyle(el, "display")) || hasNonConstantHorizEdges(el, false)) {
        if (containsFlexOrGrid(el)) {
            rep.unsupported.push_back({buildVerifySelector(el), "container",
                                       "intermediate wrapper is not a constant-padded block container"});
        }
        return;
    }
    const Lin inset = insetOf(el);
    const double innerMin = std::max(0.0, wMin - inset.at(0.0, cfg.fontScaleMax));
    const double innerMax = std::max(innerMin, wMax - inset.at(0.0, cfg.fontScaleMin));
    for (dom::Node* ch : el->childNodes()) {
        if (ch->nodeType() != dom::NodeType::Element) continue;
        auto* cel = static_cast<dom::Element*>(ch);
        if (compStyle(cel, "display") == "none") continue;
        if (!isFlexOrGrid(cel) && !containsFlexOrGrid(cel)) continue;
        double lo = 0.0, hi = 0.0;
        if (!childWidthRange(el, cel, wMin, wMax, innerMin, innerMax, cfg, lo, hi)) {
            rep.unsupported.push_back({buildVerifySelector(cel), "container",
                                       "a nested flex/grid container whose width does not follow its parent's in a way the prover models"});
            continue;
        }
        walkNestedContainers(cel, lo, hi, floorsInside(floors, el, cel), cfg, depth, rep);
    }
}

// How much narrower the container's border box is than the viewport, when its width follows
// the viewport's: every box from it up to the root is an in-flow block with width auto.
bool viewportOffset(dom::Element* root, const LayoutProveConfig& cfg, double& offset) {
    auto* eng = hostEngine();
    if (!eng) return false;
    for (dom::Node* n = root; n && n->nodeType() == dom::NodeType::Element; n = n->parentNode()) {
        auto* e = static_cast<dom::Element*>(n);
        if (n != root && isFlexOrGrid(e)) return false;
        if (!isBlockLevelInFlow(e)) return false;
        const std::string w = compStyle(e, "width");
        if (!w.empty() && w != "auto" && w != "100%" && w != "100vw") return false;
        const std::string mx = compStyle(e, "max-width");
        if (!mx.empty() && mx != "none") return false;
        const std::string mn = compStyle(e, "min-width");
        if (!mn.empty() && mn != "auto" && mn != "0" && mn != "0px") return false;
        if (hasNonConstantHorizEdges(e, true)) return false;
        if (cfg.fontScaleMin != 1.0 || cfg.fontScaleMax != 1.0) {
            if (n != root && (inFontUnits(e, "padding-left") || inFontUnits(e, "padding-right"))) return false;
            if (inFontUnits(e, "margin-left") || inFontUnits(e, "margin-right")) return false;
        }
        const std::string tag = e->tagName();
        if (tag == "html" || tag == "HTML") break;
    }
    eng->flushLayoutForRead(root->document());
    const auto& b = root->layoutBox();
    const double cur = b.contentRect.width + b.padding.left + b.padding.right + b.border.left + b.border.right;
    offset = static_cast<double>(eng->viewportWidth()) - cur;
    return true;
}

LayoutProveReport proveOneRegime(dom::Element* root, const LayoutProveConfig& cfg) {
    LayoutProveReport rep;
    if (!isFlexOrGrid(root)) {
        rep.display = compStyle(root, "display");
        proveContrastSubtree(root, cfg, rep.violations);
        if (!cfg.recursive) {
            rep.unsupported.push_back({buildVerifySelector(root), "container",
                                       "root element is not a flex or grid container (pass recursive: true or a flex/grid element)"});
        } else if (!isBlockContainerDisplay(rep.display) || hasNonConstantHorizEdges(root, false)) {
            rep.unsupported.push_back({buildVerifySelector(root), "container",
                                       "root element is not a constant-padded block, flex, or grid container"});
        } else {
            walkNestedContainers(root, cfg.widthMin, cfg.widthMax, {}, cfg, 0, rep);
            if (rep.checkedContainers == 0 && rep.unsupported.empty() && rep.violations.empty()) {
                rep.unsupported.push_back({buildVerifySelector(root), "container",
                                           "no flex or grid containers found under non-flex/grid root"});
            }
        }
        rep.proven = rep.violations.empty() && rep.unsupported.empty();
        return rep;
    }
    ContainerModel cm;
    proveSingleContainer(root, cfg, 0, cm, rep);
    if (cfg.recursive && !cm.items.empty() && cm.unsupported.empty()) {
        proveNestedContainers(cm, cfg, 0, rep);
    }
    rep.proven = rep.violations.empty() && rep.unsupported.empty();
    return rep;
}

std::string trimTrackWs(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::vector<std::string> splitTrackTokens(const std::string& raw) {
    std::vector<std::string> toks;
    std::string cur;
    int paren = 0;
    for (char ch : raw) {
        if (ch == '(') ++paren;
        else if (ch == ')') --paren;
        if (std::isspace(static_cast<unsigned char>(ch)) && paren == 0) {
            if (!cur.empty()) toks.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(ch);
        }
    }
    if (!cur.empty()) toks.push_back(cur);
    return toks;
}

bool parsePxToken(const std::string& t, double& out) {
    char* end = nullptr;
    const double v = std::strtod(t.c_str(), &end);
    if (end == t.c_str() || !std::isfinite(v) || v < 0.0) return false;
    const std::string unit(end);
    if (unit == "px" || (unit.empty() && v == 0.0)) { out = v; return true; }
    return false;
}

bool parseFrToken(const std::string& t, double& out) {
    char* end = nullptr;
    const double v = std::strtod(t.c_str(), &end);
    if (end == t.c_str() || !std::isfinite(v) || v <= 0.0) return false;
    if (std::string(end) == "fr") { out = v; return true; }
    return false;
}

bool parseSingleTrackSpec(const std::string& t, GridTrackSpec& out) {
    double v = 0.0;
    if (parseFrToken(t, v)) { out = {true, true, 0.0, v}; return true; }
    if (parsePxToken(t, v)) { out = {false, false, v, v}; return true; }
    if (t.rfind("minmax(", 0) == 0 && t.size() > 8 && t.back() == ')') {
        const std::string inner = t.substr(7, t.size() - 8);
        const size_t comma = inner.find(',');
        if (comma == std::string::npos) return false;
        const std::string minS = trimTrackWs(inner.substr(0, comma));
        const std::string maxS = trimTrackWs(inner.substr(comma + 1));
        double maxV = 0.0;
        if (parseFrToken(maxS, maxV)) {
            if (minS == "auto") { out = {true, true, 0.0, maxV}; return true; }
            double minV = 0.0;
            if (parsePxToken(minS, minV)) { out = {true, false, minV, maxV}; return true; }
            return false;
        }
        if (parsePxToken(maxS, maxV)) {
            double minV = 0.0;
            if (parsePxToken(minS, minV) && minV <= maxV) {
                out = {false, false, maxV, maxV};
                return true;
            }
        }
    }
    return false;
}

}  // namespace

bool parseGridTracks(const std::string& raw, ContainerModel& cm, std::string& why) {
    cm.colTracks.clear();
    cm.autoRepeatGrid = false;
    cm.autoRepeatFit = false;
    if (raw.empty() || raw == "none") return true;
    const std::vector<std::string> toks = splitTrackTokens(raw);
    for (size_t ti = 0; ti < toks.size(); ++ti) {
        const std::string& t = toks[ti];
        if (t.rfind("repeat(", 0) == 0 && t.back() == ')') {
            const std::string inner = t.substr(7, t.size() - 8);
            int pd = 0;
            size_t comma = std::string::npos;
            for (size_t j = 0; j < inner.size(); ++j) {
                if (inner[j] == '(') ++pd;
                else if (inner[j] == ')') --pd;
                else if (inner[j] == ',' && pd == 0) { comma = j; break; }
            }
            if (comma == std::string::npos) { why = "grid track '" + t + "'"; return false; }
            const std::string countS = trimTrackWs(inner.substr(0, comma));
            const std::vector<std::string> sub = splitTrackTokens(inner.substr(comma + 1));
            if (sub.empty()) { why = "grid track '" + t + "'"; return false; }
            if (countS == "auto-fill" || countS == "auto-fit") {
                if (toks.size() != 1 || sub.size() != 1) {
                    why = "grid track '" + t + "' (multi-track auto-fill / auto-fit)";
                    return false;
                }
                GridTrackSpec spec;
                if (!parseSingleTrackSpec(sub[0], spec)) { why = "grid track '" + t + "'"; return false; }
                const double patPx = spec.isFr ? (!spec.minIsAuto ? spec.minPx : 0.0) : spec.value;
                if (patPx <= 0.0) {
                    why = "grid track '" + t + "' (auto-fill / auto-fit requires positive fixed minimum)";
                    return false;
                }
                cm.autoRepeatGrid = true;
                cm.autoRepeatFit = (countS == "auto-fit");
                cm.autoRepeatTrack = spec;
                return true;
            }
            char* end = nullptr;
            const long n = std::strtol(countS.c_str(), &end, 10);
            if (end == countS.c_str() || *end != '\0' || n < 1 || n > 64) {
                why = "grid track '" + t + "'";
                return false;
            }
            for (long k = 0; k < n; ++k) {
                for (const std::string& st : sub) {
                    GridTrackSpec spec;
                    if (!parseSingleTrackSpec(st, spec)) { why = "grid track '" + st + "'"; return false; }
                    cm.colTracks.push_back(spec);
                    if (cm.colTracks.size() > 64) { why = "more than 64 grid columns"; return false; }
                }
            }
            continue;
        }
        GridTrackSpec spec;
        if (!parseSingleTrackSpec(t, spec)) {
            why = "grid track '" + t + "' (only px, fr, and minmax(px|auto, fr|px) tracks are modelled)";
            return false;
        }
        cm.colTracks.push_back(spec);
        if (cm.colTracks.size() > 64) { why = "more than 64 grid columns"; return false; }
    }
    return true;
}

void measureElementWordBounds(dom::Element* el, const LayoutProveConfig& cfg, FlexItemModel& it, std::string& why) {
    if (!el || !hasDirectText(el)) return;
    const std::string ow = compStyle(el, "overflow-wrap");
    const std::string wb = compStyle(el, "word-break");
    if (ow == "break-word" || ow == "anywhere" || wb == "break-all") return; // words can break freely
    std::string ovx = compStyle(el, "overflow-x");
    if (ovx.empty()) ovx = compStyle(el, "overflow");
    if (ovx == "auto" || ovx == "scroll") return; // horizontally scrollable
    if (compStyle(el, "text-overflow") == "ellipsis" && !ovx.empty() && ovx != "visible") return; // intentional ellipsis truncation

    const std::string text = collectDirectText(el);
    if (text.empty()) return;
    auto* eng = hostEngine();
    render::Renderer* r = eng ? eng->renderer() : nullptr;
    if (!r) return;

    const std::string fam = firstFontFamily(compStyle(el, "font-family"));
    const double baseSize = std::max(6.0, parsePx(compStyle(el, "font-size"), 16.0));
    const int weight = parseFontWeight(compStyle(el, "font-weight"));
    const bool italic = (compStyle(el, "font-style") == "italic" || compStyle(el, "font-style") == "oblique");
    const std::string ws = compStyle(el, "white-space");
    const bool nowrap = (ws == "nowrap" || ws == "pre");

    const Lin letters = spacingOf(el, "letter-spacing", why), gaps = spacingOf(el, "word-spacing", why);
    if (!why.empty()) return;
    auto measureAt = [&](double fScale) -> double {
        render::FontRef fr;
        fr.family = fam;
        fr.size = static_cast<float>(baseSize * fScale);
        fr.weight = weight;
        fr.italic = italic;
        const auto width = [&](const std::string& s) {
            double chars = 0.0, spaces = 0.0;
            for (char c : s) {
                if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) ++chars;
                if (c == ' ') ++spaces;
            }
            return static_cast<double>(r->measureText(s, fr).width) + chars * letters.at(0.0, fScale) + spaces * gaps.at(0.0, fScale);
        };
        if (nowrap) return width(text);
        double maxWord = 0.0;
        std::istringstream iss(text);
        std::string word;
        while (iss >> word) {
            maxWord = std::max(maxWord, width(word));
        }
        return maxWord;
    };

    const double wMin = measureAt(cfg.fontScaleMin);
    const double wMax = (std::abs(cfg.fontScaleMax - cfg.fontScaleMin) < 1e-6) ? wMin : measureAt(cfg.fontScaleMax);
    if (wMin > 0.5 || wMax > 0.5) {
        // (Between the two the widest word is no wider than the line through them.)
        const double dF = cfg.fontScaleMax - cfg.fontScaleMin;
        const double slope = dF > 1e-9 ? (wMax - wMin) / dF : 0.0;
        it.hasWordMetrics = true;
        it.word = Lin{wMin - slope * cfg.fontScaleMin, 0.0, slope};
    }
}

void proveNestedContainers(const ContainerModel& cm, const LayoutProveConfig& cfg,
                           int depth, LayoutProveReport& rep) {
    for (const auto& it : cm.items) {
        if (!it.el) continue;
        if (isFlexOrGrid(it.el)) {
            walkNestedContainers(it.el, it.derivedWMin, it.derivedWMax, it.derivedFloors, cfg, depth + 1, rep);
            continue;
        }
        if (!containsFlexOrGrid(it.el)) continue;
        if (hasNonConstantHorizEdges(it.el, false)) {
            rep.unsupported.push_back({it.selector, "container",
                                       "nested container wrapper has percentage or calc horizontal padding"});
            continue;
        }
        // The item lays its children out as a block in its content box.
        const Lin inset = insetOf(it.el);
        const double innerMin = std::max(0.0, it.derivedWMin - inset.at(0.0, cfg.fontScaleMax));
        const double innerMax = std::max(innerMin, it.derivedWMax - inset.at(0.0, cfg.fontScaleMin));
        for (dom::Node* ch : it.el->childNodes()) {
            if (ch->nodeType() != dom::NodeType::Element) continue;
            auto* cel = static_cast<dom::Element*>(ch);
            if (compStyle(cel, "display") == "none") continue;
            if (!isFlexOrGrid(cel) && !containsFlexOrGrid(cel)) continue;
            double lo = 0.0, hi = 0.0;
            if (!childWidthRange(it.el, cel, it.derivedWMin, it.derivedWMax, innerMin, innerMax, cfg, lo, hi)) {
                rep.unsupported.push_back({buildVerifySelector(cel), "container",
                                           "a nested flex/grid container whose width does not follow its parent's in a way the prover models"});
                continue;
            }
            walkNestedContainers(cel, lo, hi, floorsInside(it.derivedFloors, it.el, cel), cfg, depth + 1, rep);
        }
    }
}

LayoutProveReport runProveLayoutFull(dom::Element* root, const LayoutProveConfig& cfg) {
    if (auto* eng = hostEngine(); eng && root) eng->flushLayoutForRead(root->document());
    // Width media queries, as container widths: W = viewport - offset.
    std::set<double> viewportBps;
    bool queriesModelled = true;
    if (cfg.checkMedia && root && root->document()) {
        // Every sheet in the cascade (linked, manifest, constructed), and the <style> elements'
        // text in case one has not reached it yet.
        std::string css;
        for (const std::string& s : root->document()->cascadeSheetSources()) {
            css += s;
            css.push_back('\n');
        }
        collectStyleSheets(root->document()->documentElement(), css);
        if (!css.empty()) queriesModelled = scanCssMediaBreakpoints(css, viewportBps);
    }
    auto noteQueries = [&](LayoutProveReport& rep) {
        if (queriesModelled) return;
        rep.unsupported.push_back({buildVerifySelector(root), "media",
                                   "the page's CSS has container queries, or aspect-ratio / orientation media queries"});
        rep.proven = false;
    };
    double offset = 0.0;
    const bool follows = viewportOffset(root, cfg, offset);
    std::vector<double> bps;
    for (double b : cfg.extraBreakpoints) {
        if (b > cfg.widthMin + 0.01 && b < cfg.widthMax - 0.01) bps.push_back(b);
    }
    bool mediaUnsupported = false;
    for (double v : viewportBps) {
        if (!follows) { mediaUnsupported = true; break; }
        const double b = v - offset;
        if (b > cfg.widthMin + 0.01 && b < cfg.widthMax - 0.01) bps.push_back(b);
    }
    std::sort(bps.begin(), bps.end());
    bps.erase(std::unique(bps.begin(), bps.end()), bps.end());

    if (bps.empty()) {
        LayoutProveReport rep = proveOneRegime(root, cfg);
        if (mediaUnsupported) {
            rep.unsupported.push_back({buildVerifySelector(root), "media",
                                       "the page has width media queries, and this container's width does not follow the viewport's"});
            rep.proven = false;
        }
        noteQueries(rep);
        rep.regimes.push_back({cfg.widthMin, cfg.widthMax, rep.proven, static_cast<int>(rep.violations.size())});
        return rep;
    }

    std::vector<std::pair<double, double>> intervals;
    double cur = cfg.widthMin;
    for (double b : bps) {
        intervals.push_back({cur, std::max(cur, b - 0.01)});
        cur = b;
    }
    intervals.push_back({cur, cfg.widthMax});

    auto* eng = hostEngine();
    dom::Document* doc = root ? root->document() : nullptr;
    const float origW = eng ? static_cast<float>(eng->viewportWidth()) : 1280.0f;
    const float origH = eng ? static_cast<float>(eng->viewportHeight()) : 720.0f;

    LayoutProveReport combined;
    for (size_t ri = 0; ri < intervals.size(); ++ri) {
        const double lo = intervals[ri].first;
        const double hi = intervals[ri].second;
        if (doc && eng) {
            doc->setMediaViewport(static_cast<float>(0.5 * (lo + hi) + offset), origH);
            eng->flushLayoutForRead(doc);
        }
        LayoutProveConfig rCfg = cfg;
        rCfg.widthMin = lo;
        rCfg.widthMax = hi;
        rCfg.checkMedia = false;

        LayoutProveReport sub = proveOneRegime(root, rCfg);
        if (combined.display.empty()) combined.display = sub.display;
        combined.checkedItems = std::max(combined.checkedItems, sub.checkedItems);
        combined.checkedContainers = std::max(combined.checkedContainers, sub.checkedContainers);
        combined.regimes.push_back({lo, hi, sub.proven, static_cast<int>(sub.violations.size())});
        for (auto& v : sub.violations) {
            // (Colours that no media query changes fail the same way in every regime: once is enough.)
            const bool seen = v.kind == "contrast" &&
                std::any_of(combined.violations.begin(), combined.violations.end(), [&](const LayoutViolation& o) {
                    return o.kind == "contrast" && o.element == v.element && o.message == v.message;
                });
            if (!seen) combined.violations.push_back(std::move(v));
        }
        for (auto& u : sub.unsupported) combined.unsupported.push_back(std::move(u));
    }

    if (doc && eng) {
        doc->setMediaViewport(origW, origH);
        eng->flushLayoutForRead(doc);
    }
    noteQueries(combined);
    combined.proven = combined.violations.empty() && combined.unsupported.empty();
    return combined;
}

}  // namespace bro::bronze_host::verify_layout_detail
