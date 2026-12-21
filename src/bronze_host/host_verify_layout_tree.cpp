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

// The border-box widths a block-level child takes in a content box between innerMin and
// innerMax. False when its width is not one the prover follows.
bool childWidthRange(const dom::Element* el, double innerMin, double innerMax, double& lo, double& hi) {
    const auto& b = el->layoutBox();
    const double m = parsePx(compStyle(el, "margin-left") == "auto" ? "0" : compStyle(el, "margin-left"), 0.0) +
                     parsePx(compStyle(el, "margin-right") == "auto" ? "0" : compStyle(el, "margin-right"), 0.0);
    const double pb = b.padding.left + b.padding.right + b.border.left + b.border.right;
    const bool borderBox = compStyle(el, "box-sizing") == "border-box";
    const std::string w = compStyle(el, "width");
    if (!compStyle(el, "min-width").empty() && compStyle(el, "min-width") != "auto" &&
        compStyle(el, "min-width") != "0px") {
        return false;
    }
    if (!compStyle(el, "max-width").empty() && compStyle(el, "max-width") != "none") return false;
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
        lo = hi = borderBox ? v : v + pb;
        return true;
    }
    if (unit == "%") {
        lo = innerMin * v / 100.0 + (borderBox ? 0.0 : pb);
        hi = innerMax * v / 100.0 + (borderBox ? 0.0 : pb);
        return true;
    }
    return false;
}

void walkNestedContainers(dom::Element* el, double wMin, double wMax, const LayoutProveConfig& cfg,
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
    // A block: its block-level children share its content box.
    const auto& lb = el->layoutBox();
    const double inset = lb.padding.left + lb.padding.right + lb.border.left + lb.border.right;
    const double innerMin = std::max(0.0, wMin - inset);
    const double innerMax = std::max(innerMin, wMax - inset);
    for (dom::Node* ch : el->childNodes()) {
        if (ch->nodeType() != dom::NodeType::Element) continue;
        auto* cel = static_cast<dom::Element*>(ch);
        if (compStyle(cel, "display") == "none") continue;
        if (!isFlexOrGrid(cel) && !containsFlexOrGrid(cel)) continue;
        double lo = 0.0, hi = 0.0;
        if (!isBlockLevelInFlow(cel) || !childWidthRange(cel, innerMin, innerMax, lo, hi)) {
            rep.unsupported.push_back({buildVerifySelector(cel), "container",
                                       "a nested flex/grid container whose width does not follow its parent's in a way the prover models"});
            continue;
        }
        walkNestedContainers(cel, lo, hi, cfg, depth, rep);
    }
}

// How much narrower the container's border box is than the viewport, when its width follows
// the viewport's: every box from it up to the root is an in-flow block with width auto.
bool viewportOffset(dom::Element* root, double& offset) {
    auto* eng = hostEngine();
    if (!eng) return false;
    for (dom::Node* n = root; n && n->nodeType() == dom::NodeType::Element; n = n->parentNode()) {
        auto* e = static_cast<dom::Element*>(n);
        if (n != root && isFlexOrGrid(e)) return false;
        const std::string tag = e->tagName();
        if (tag == "html" || tag == "HTML") break;
        if (!isBlockLevelInFlow(e)) return false;
        const std::string w = compStyle(e, "width");
        if (!w.empty() && w != "auto") return false;
        const std::string mx = compStyle(e, "max-width");
        if (!mx.empty() && mx != "none") return false;
    }
    eng->flushLayoutForRead(root->document());
    const auto& b = root->layoutBox();
    const double cur = b.contentRect.width + b.padding.left + b.padding.right + b.border.left + b.border.right;
    offset = static_cast<double>(eng->viewportWidth()) - cur;
    return true;
}

LayoutProveReport proveOneRegime(dom::Element* root, const LayoutProveConfig& cfg) {
    LayoutProveReport rep;
    ContainerModel cm;
    proveSingleContainer(root, cfg, 0, cm, rep);
    if (cfg.recursive && !cm.items.empty() && cm.unsupported.empty()) {
        proveNestedContainers(cm, cfg, 0, rep);
    }
    rep.proven = rep.violations.empty() && rep.unsupported.empty();
    return rep;
}

}  // namespace

void measureElementWordBounds(dom::Element* el, const LayoutProveConfig& cfg, FlexItemModel& it) {
    if (!el || !hasDirectText(el)) return;
    const std::string ow = compStyle(el, "overflow-wrap");
    const std::string wb = compStyle(el, "word-break");
    if (ow == "break-word" || ow == "anywhere" || wb == "break-all") return; // words can break freely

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

    auto measureAt = [&](double fScale) -> double {
        render::FontRef fr;
        fr.family = fam;
        fr.size = static_cast<float>(baseSize * fScale);
        fr.weight = weight;
        fr.italic = italic;
        if (nowrap) {
            return static_cast<double>(r->measureText(text, fr).width);
        }
        double maxWord = 0.0;
        std::istringstream iss(text);
        std::string word;
        while (iss >> word) {
            maxWord = std::max(maxWord, static_cast<double>(r->measureText(word, fr).width));
        }
        return maxWord;
    };

    const double wMin = measureAt(cfg.fontScaleMin);
    const double wMax = (std::abs(cfg.fontScaleMax - cfg.fontScaleMin) < 1e-6) ? wMin : measureAt(cfg.fontScaleMax);
    if (wMin > 0.5 || wMax > 0.5) {
        it.hasWordMetrics = true;
        it.wordWAtFMin = wMin;
        it.wordWAtFMax = wMax;
    }
}

void proveNestedContainers(const ContainerModel& cm, const LayoutProveConfig& cfg,
                           int depth, LayoutProveReport& rep) {
    for (const auto& it : cm.items) {
        if (!it.el) continue;
        if (isFlexOrGrid(it.el)) {
            walkNestedContainers(it.el, it.derivedWMin, it.derivedWMax, cfg, depth + 1, rep);
            continue;
        }
        if (!containsFlexOrGrid(it.el)) continue;
        // The item lays its children out as a block in its content box.
        const auto& lb = it.el->layoutBox();
        const double inset = lb.padding.left + lb.padding.right + lb.border.left + lb.border.right;
        const double innerMin = std::max(0.0, it.derivedWMin - inset);
        const double innerMax = std::max(innerMin, it.derivedWMax - inset);
        for (dom::Node* ch : it.el->childNodes()) {
            if (ch->nodeType() != dom::NodeType::Element) continue;
            auto* cel = static_cast<dom::Element*>(ch);
            if (compStyle(cel, "display") == "none") continue;
            if (!isFlexOrGrid(cel) && !containsFlexOrGrid(cel)) continue;
            double lo = 0.0, hi = 0.0;
            if (!isBlockLevelInFlow(cel) || !childWidthRange(cel, innerMin, innerMax, lo, hi)) {
                rep.unsupported.push_back({buildVerifySelector(cel), "container",
                                           "a nested flex/grid container whose width does not follow its parent's in a way the prover models"});
                continue;
            }
            walkNestedContainers(cel, lo, hi, cfg, depth + 1, rep);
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
    const bool follows = viewportOffset(root, offset);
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
