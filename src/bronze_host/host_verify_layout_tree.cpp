// Whole-page extensions for bro.verify.proveLayout / repairLayout:
//   1. Exact HarfBuzz text-metric word-width bounds across [fontScaleMin, fontScaleMax]
//   2. `flex-wrap: wrap` multi-line container proving (item fit, text-overflow, maxWrapLines)
//   3. Nested parent->child container tree proving with derived [childWMin, childWMax] propagation
//   4. Automatic `<style>` `@media (min-width/max-width)` breakpoint partitioning

#include "bronze_host/host_verify_layout_internal.h"

#include "bronze_host/host_runtime.h"
#include "dom/document.h"
#include "dom/text_node.h"
#include "engine/engine.h"
#include "render/renderer.h"

#include <brass/verify/bv_simplex.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace bro::bronze_host::verify_layout_detail {

namespace {

using brass::verify::LraSimplex;
using brass::verify::SimplexStatus;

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

// Parse all (min-width: Xpx) / (max-width: Xpx) values from CSS text.
void scanCssMediaBreakpoints(const std::string& css, double lo, double hi, std::set<double>& out) {
    auto scanKey = [&](const char* key) {
        const size_t klen = std::strlen(key);
        size_t pos = 0;
        while ((pos = css.find(key, pos)) != std::string::npos) {
            pos += klen;
            while (pos < css.size() && (std::isspace(static_cast<unsigned char>(css[pos])) || css[pos] == ':')) ++pos;
            char* end = nullptr;
            double v = std::strtod(css.c_str() + pos, &end);
            if (end != css.c_str() + pos && std::isfinite(v) && v > lo + 1.0 && v < hi - 1.0) {
                out.insert(v);
            }
        }
    };
    scanKey("min-width");
    scanKey("max-width");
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

// Walk down through non-flex/grid block wrappers (subtracting their padding/border/margin)
// to find nested flex/grid containers directly governed by an ancestor's width interval.
void walkNestedContainers(dom::Element* el, double wMin, double wMax, const LayoutProveConfig& cfg,
                          int depth, LayoutProveReport& rep) {
    if (!el || depth > 8 || wMax <= 1.0) return;
    if (compStyle(el, "display") == "none") return;

    if (isFlexOrGrid(el)) {
        LayoutProveConfig subCfg = cfg;
        subCfg.widthMin = std::max(1.0, wMin);
        subCfg.widthMax = std::max(subCfg.widthMin, wMax);
        subCfg.checkMedia = false; // media viewport already set by outer driver
        subCfg.minApca = 0.0;      // contrast already checked across entire subtree once
        subCfg.minWcag = 0.0;
        ContainerModel subCm;
        proveSingleContainer(el, subCfg, depth, subCm, rep);
        if (cfg.recursive && !subCm.items.empty()) {
            proveNestedContainers(subCm, subCfg, depth, rep);
        }
        return;
    }

    // Block / wrapper element: subtract horizontal padding + border + child margins
    const auto& lb = el->layoutBox();
    const double inset = lb.padding.left + lb.padding.right + lb.border.left + lb.border.right;
    const double innerMin = std::max(1.0, wMin - inset);
    const double innerMax = std::max(innerMin, wMax - inset);
    for (dom::Node* ch : el->childNodes()) {
        if (ch->nodeType() != dom::NodeType::Element) continue;
        auto* cel = static_cast<dom::Element*>(ch);
        if (compStyle(cel, "display") == "none") continue;
        const auto& cb = cel->layoutBox();
        const double cmarg = cb.margin.left + cb.margin.right;
        walkNestedContainers(cel, std::max(1.0, innerMin - cmarg), std::max(1.0, innerMax - cmarg),
                             cfg, depth, rep);
    }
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

void proveFlexWrapContainer(const ContainerModel& cm, const LayoutProveConfig& cfg,
                            int depth, LayoutProveReport& rep) {
    const int N = static_cast<int>(cm.items.size());
    const std::string cSel = buildVerifySelector(cm.root);
    const double inset = cm.padL + cm.padR + cm.borderL + cm.borderR;

    for (int i = 0; i < N; ++i) {
        const auto& it = cm.items[i];
        const double itemFixedW = std::max(it.minW, it.basis);
        // Under flex-wrap, an item overflows horizontally only if its own effective minimum width
        // (or HarfBuzz unbreakable word width) exceeds available container width W - inset.
        if (cfg.checkOverflow) {
            const double minAvail = cfg.widthMin - inset - it.mLeft - it.mRight;
            const double reqW = (it.shrink > 1e-9) ? it.minW : itemFixedW;
            if (reqW > minAvail + 0.5) {
                LayoutViolation v;
                v.kind = "overflow";
                v.selector = it.selector;
                v.containerSelector = cSel;
                v.element = it.el;
                v.container = cm.root;
                v.depth = depth;
                v.itemIndex = i;
                v.counterexampleWidth = cfg.widthMin;
                v.counterexampleFontScale = cfg.fontScaleMax;
                v.actual = reqW;
                v.required = std::max(0.0, minAvail);
                char buf[240];
                std::snprintf(buf, sizeof(buf), "%s exceeds flex-wrap container at width=%.1fpx (item=%.1fpx > %.1fpx)",
                              it.selector.c_str(), cfg.widthMin, reqW, minAvail);
                v.message = buf;
                rep.violations.push_back(std::move(v));
            }
        }
        if (cfg.checkTextOverflow && it.hasWordMetrics) {
            const double maxItemAvail = std::min(it.maxW, std::max(0.0, cfg.widthMin - inset - it.mLeft - it.mRight)) - it.pbX;
            if (it.wordWAtFMax > maxItemAvail + 0.5) {
                LayoutViolation v;
                v.kind = "text-overflow";
                v.selector = it.selector;
                v.containerSelector = cSel;
                v.element = it.el;
                v.container = cm.root;
                v.depth = depth;
                v.itemIndex = i;
                v.counterexampleWidth = cfg.widthMin;
                v.counterexampleFontScale = cfg.fontScaleMax;
                v.actual = it.wordWAtFMax;
                v.required = std::max(0.0, maxItemAvail);
                char buf[240];
                std::snprintf(buf, sizeof(buf), "%s HarfBuzz word (%.1fpx) overflows box (%.1fpx) at width=%.1fpx fontScale=%.2f",
                              it.selector.c_str(), it.wordWAtFMax, maxItemAvail, cfg.widthMin, cfg.fontScaleMax);
                v.message = buf;
                rep.violations.push_back(std::move(v));
            }
        }
        if (cfg.minItemWidth > 0.0) {
            const double wAtMin = std::min(itemFixedW, std::max(0.0, cfg.widthMin - inset - it.mLeft - it.mRight));
            if (wAtMin < cfg.minItemWidth - 0.5) {
                LayoutViolation v;
                v.kind = "min-width";
                v.selector = it.selector;
                v.containerSelector = cSel;
                v.element = it.el;
                v.container = cm.root;
                v.depth = depth;
                v.itemIndex = i;
                v.counterexampleWidth = cfg.widthMin;
                v.counterexampleFontScale = cfg.fontScaleMin;
                v.actual = wAtMin;
                v.required = cfg.minItemWidth;
                char buf[220];
                std::snprintf(buf, sizeof(buf), "%s below minItemWidth under flex-wrap at width=%.1fpx (%.1fpx < %.1fpx)",
                              it.selector.c_str(), cfg.widthMin, wAtMin, cfg.minItemWidth);
                v.message = buf;
                rep.violations.push_back(std::move(v));
            }
        }
    }

    // Optional maxWrapLines check at worst-case narrowest viewport widthMin
    if (cfg.maxWrapLines > 0 && N > 0) {
        const double avail = std::max(1.0, cfg.widthMin - inset);
        int lines = 1;
        double curLineW = 0.0;
        for (int i = 0; i < N; ++i) {
            const double iw = std::max(cm.items[i].minW, cm.items[i].basis) + cm.items[i].mLeft + cm.items[i].mRight;
            if (curLineW > 0.0 && curLineW + cm.colGap + iw > avail + 0.5) {
                ++lines;
                curLineW = iw;
            } else {
                curLineW += (curLineW > 0.0 ? cm.colGap : 0.0) + iw;
            }
        }
        if (lines > cfg.maxWrapLines) {
            LayoutViolation v;
            v.kind = "wrap-lines";
            v.selector = cSel;
            v.containerSelector = cSel;
            v.element = cm.root;
            v.container = cm.root;
            v.depth = depth;
            v.counterexampleWidth = cfg.widthMin;
            v.counterexampleFontScale = cfg.fontScaleMax;
            v.actual = static_cast<double>(lines);
            v.required = static_cast<double>(cfg.maxWrapLines);
            char buf[200];
            std::snprintf(buf, sizeof(buf), "%s wraps into %d lines at width=%.1fpx (maxWrapLines=%d)",
                          cSel.c_str(), lines, cfg.widthMin, cfg.maxWrapLines);
            v.message = buf;
            rep.violations.push_back(std::move(v));
        }
    }
}

void computeItemWidthBounds(ContainerModel& cm, const LayoutProveConfig& cfg) {
    const int N = static_cast<int>(cm.items.size());
    if (N == 0) return;
    const double inset = cm.padL + cm.padR + cm.borderL + cm.borderR;

    if (cm.display == "grid" && !cm.colTracks.empty()) {
        const int C = static_cast<int>(cm.colTracks.size());
        const double totalGaps = (C > 1) ? cm.colGap * (C - 1) : 0.0;
        double fixedTracks = 0.0, sumFr = 0.0;
        for (int c = 0; c < C; ++c) {
            if (cm.colTracks[c].isFr) sumFr += cm.colTracks[c].value;
            else fixedTracks += cm.colTracks[c].value;
        }
        const double freeMin = std::max(0.0, cfg.widthMin - inset - totalGaps - fixedTracks);
        const double freeMax = std::max(freeMin, cfg.widthMax - inset - totalGaps - fixedTracks);
        for (int i = 0; i < N; ++i) {
            const int c = i % C;
            const double colMin = cm.colTracks[c].isFr && sumFr > 1e-9 ? freeMin * (cm.colTracks[c].value / sumFr) : cm.colTracks[c].value;
            const double colMax = cm.colTracks[c].isFr && sumFr > 1e-9 ? freeMax * (cm.colTracks[c].value / sumFr) : cm.colTracks[c].value;
            const double marg = cm.items[i].mLeft + cm.items[i].mRight;
            cm.items[i].derivedWMin = std::max(0.0, colMin - marg);
            cm.items[i].derivedWMax = std::max(cm.items[i].derivedWMin, colMax - marg);
        }
        return;
    }

    if (cm.flexWrap) {
        for (int i = 0; i < N; ++i) {
            const double marg = cm.items[i].mLeft + cm.items[i].mRight;
            const double b = std::max(cm.items[i].minW, cm.items[i].basis);
            cm.items[i].derivedWMin = std::min(b, std::max(0.0, cfg.widthMin - inset - marg));
            cm.items[i].derivedWMax = std::min(cm.items[i].maxW, std::max(b, cfg.widthMax - inset - marg));
        }
        return;
    }

    const double totalGaps = (N > 1) ? cm.colGap * (N - 1) : 0.0;
    double basisSum = 0.0, marginSum = 0.0, sumGrow = 0.0, sumShrinkW = 0.0;
    for (int i = 0; i < N; ++i) {
        basisSum += cm.items[i].basis;
        marginSum += cm.items[i].mLeft + cm.items[i].mRight;
        sumGrow += cm.items[i].grow;
        sumShrinkW += cm.items[i].shrink * std::max(1.0, cm.items[i].basis);
    }
    auto evalAtW = [&](int i, double W) -> double {
        const double free = W - inset - totalGaps - marginSum - basisSum;
        double w = cm.items[i].basis;
        if (free >= 0.0 && sumGrow > 1e-9) w += free * (cm.items[i].grow / sumGrow);
        else if (free < 0.0 && sumShrinkW > 1e-9) w += free * ((cm.items[i].shrink * std::max(1.0, cm.items[i].basis)) / sumShrinkW);
        return std::clamp(w, cm.items[i].minW, cm.items[i].maxW);
    };
    for (int i = 0; i < N; ++i) {
        const double a = evalAtW(i, cfg.widthMin);
        const double b = evalAtW(i, cfg.widthMax);
        cm.items[i].derivedWMin = std::min(a, b);
        cm.items[i].derivedWMax = std::max(a, b);
    }
}

void proveTextOverflowInSimplex(const ContainerModel& cm, const LayoutProveConfig& cfg,
                                int depth, LayoutProveReport& rep) {
    if (!cfg.checkTextOverflow) return;
    const std::string cSel = buildVerifySelector(cm.root);
    for (int i = 0; i < static_cast<int>(cm.items.size()); ++i) {
        const auto& it = cm.items[i];
        if (!it.hasWordMetrics) continue;
        // Exact worst-case check over continuous [widthMin, widthMax] x [fontScaleMin, fontScaleMax]:
        // Smallest available content width is derivedWMin - pbX; largest HarfBuzz word width is wordWAtFMax.
        const double availContent = std::max(0.0, it.derivedWMin - it.pbX);
        if (it.wordWAtFMax > availContent + 0.5) {
            LayoutViolation v;
            v.kind = "text-overflow";
            v.selector = it.selector;
            v.containerSelector = cSel;
            v.element = it.el;
            v.container = cm.root;
            v.depth = depth;
            v.itemIndex = i;
            v.counterexampleWidth = cfg.widthMin;
            v.counterexampleFontScale = cfg.fontScaleMax;
            v.actual = it.wordWAtFMax;
            v.required = availContent;
            char buf[240];
            std::snprintf(buf, sizeof(buf),
                          "%s HarfBuzz word (%.1fpx at %.2fx) overflows content box (%.1fpx) at width=%.1fpx",
                          it.selector.c_str(), it.wordWAtFMax, cfg.fontScaleMax, availContent, cfg.widthMin);
            v.message = buf;
            rep.violations.push_back(std::move(v));
        }
    }
}

void proveNestedContainers(const ContainerModel& cm, const LayoutProveConfig& cfg,
                           int depth, LayoutProveReport& rep) {
    for (const auto& it : cm.items) {
        if (!it.el) continue;
        const double wMin = std::max(1.0, it.derivedWMin);
        const double wMax = std::max(wMin, it.derivedWMax);
        if (isFlexOrGrid(it.el)) {
            walkNestedContainers(it.el, wMin, wMax, cfg, depth + 1, rep);
        } else {
            // Check nested containers inside non-flex/grid item children
            const auto& lb = it.el->layoutBox();
            const double innerMin = std::max(1.0, wMin - lb.padding.left - lb.padding.right - lb.border.left - lb.border.right);
            const double innerMax = std::max(innerMin, wMax - lb.padding.left - lb.padding.right - lb.border.left - lb.border.right);
            for (dom::Node* ch : it.el->childNodes()) {
                if (ch->nodeType() != dom::NodeType::Element) continue;
                auto* cel = static_cast<dom::Element*>(ch);
                const auto& cb = cel->layoutBox();
                const double m = cb.margin.left + cb.margin.right;
                walkNestedContainers(cel, std::max(1.0, innerMin - m), std::max(1.0, innerMax - m),
                                     cfg, depth + 1, rep);
            }
        }
    }
}

std::vector<double> extractMediaBreakpoints(dom::Element* root, const LayoutProveConfig& cfg) {
    std::set<double> pts;
    for (double b : cfg.extraBreakpoints) {
        if (b > cfg.widthMin + 1.0 && b < cfg.widthMax - 1.0) pts.insert(b);
    }
    if (cfg.checkMedia && root && root->document()) {
        std::string css;
        collectStyleSheets(root->document()->documentElement(), css);
        if (!css.empty()) scanCssMediaBreakpoints(css, cfg.widthMin, cfg.widthMax, pts);
    }
    return std::vector<double>(pts.begin(), pts.end());
}

LayoutProveReport runProveLayoutFull(dom::Element* root, const LayoutProveConfig& cfg) {
    const std::vector<double> bps = extractMediaBreakpoints(root, cfg);
    if (bps.empty()) {
        LayoutProveReport rep;
        ContainerModel cm;
        proveSingleContainer(root, cfg, 0, cm, rep);
        if (cfg.recursive && !cm.items.empty()) {
            proveNestedContainers(cm, cfg, 0, rep);
        }
        rep.proven = rep.violations.empty();
        rep.regimes.push_back({cfg.widthMin, cfg.widthMax, rep.proven, static_cast<int>(rep.violations.size())});
        return rep;
    }

    // Partition [widthMin, widthMax] across @media breakpoints and evaluate each regime!
    std::vector<std::pair<double, double>> intervals;
    double cur = cfg.widthMin;
    for (double b : bps) {
        intervals.push_back({cur, std::max(cur, b - 0.5)});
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
        const float mid = static_cast<float>(0.5 * (lo + hi));
        if (doc && eng) {
            doc->setMediaViewport(mid, origH);
            eng->flushLayoutForRead(doc);
        }
        LayoutProveConfig rCfg = cfg;
        rCfg.widthMin = lo;
        rCfg.widthMax = hi;
        rCfg.checkMedia = false;
        if (ri > 0) { rCfg.minApca = 0.0; rCfg.minWcag = 0.0; } // avoid duplicate contrast issues across regimes

        LayoutProveReport sub;
        ContainerModel cm;
        proveSingleContainer(root, rCfg, 0, cm, sub);
        if (cfg.recursive && !cm.items.empty()) {
            proveNestedContainers(cm, rCfg, 0, sub);
        }
        if (combined.display.empty()) combined.display = sub.display;
        combined.checkedItems = std::max(combined.checkedItems, sub.checkedItems);
        combined.checkedContainers = std::max(combined.checkedContainers, sub.checkedContainers);
        combined.regimes.push_back({lo, hi, sub.violations.empty(), static_cast<int>(sub.violations.size())});
        for (auto& v : sub.violations) combined.violations.push_back(std::move(v));
    }

    if (doc && eng) {
        doc->setMediaViewport(origW, origH);
        eng->flushLayoutForRead(doc);
    }
    combined.proven = combined.violations.empty();
    return combined;
}

}  // namespace bro::bronze_host::verify_layout_detail
