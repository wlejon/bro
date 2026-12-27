// bro.verify.proveLayout and bro.verify.repairLayout: the JS surface, APCA / WCAG contrast
// checks, Oklab hue-preserving colour repair, and the repair loop (CSS edits per container,
// then prove again). The layout model and its checks are in host_verify_layout_model.cpp and
// host_verify_layout_checks.cpp; text metrics, nesting and @media regimes in
// host_verify_layout_tree.cpp.

#include "bronze_host/host_verify_layout_internal.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_runtime.h"
#include "css/properties.h"
#include "dom/element.h"
#include "dom/text_node.h"
#include "embed/embed_options.h"
#include "engine/engine.h"

#include <brothemes/color.h>
#include <brothemes/color_spaces.h>
#include <brothemes/contrast.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace verify_layout_detail {

std::string compStyle(const dom::Element* el, const char* prop) {
    const auto& m = el->computedStyle();
    auto it = m.find(prop);
    if (it != m.end()) return it->second;
    return htmlayout::css::initialValueRef(prop);
}

double parsePx(const std::string& raw, double fallback) {
    if (raw.empty() || raw == "auto" || raw == "normal" || raw == "none") return fallback;
    char* end = nullptr;
    double v = std::strtod(raw.c_str(), &end);
    if (end == raw.c_str() || !std::isfinite(v)) return fallback;
    return v;
}

bool hasDirectText(const dom::Element* el) {
    for (const dom::Node* n : el->childNodes()) {
        if (n->nodeType() == dom::NodeType::Text) {
            for (char c : static_cast<const dom::TextNode*>(n)->data()) {
                if (!std::isspace(static_cast<unsigned char>(c))) return true;
            }
        }
    }
    return false;
}

bool isFlexOrGrid(const dom::Element* el) {
    if (!el) return false;
    const std::string d = compStyle(el, "display");
    return d == "flex" || d == "inline-flex" || d == "grid" || d == "inline-grid";
}

namespace {

bool parseCssRgba(const std::string& raw, bro::themes::Color& out, float& alpha) {
    if (raw.empty() || raw == "transparent" || raw == "none") { alpha = 0.0f; return false; }
    if (raw.rfind("rgba(", 0) == 0 || raw.rfind("rgb(", 0) == 0) {
        double r = 0, g = 0, b = 0, a = 1.0;
        const size_t open = raw.find('(');
        const char* p = raw.c_str() + open + 1;
        char* end = nullptr;
        r = std::strtod(p, &end); if (end == p) return false;
        while (*end == ' ' || *end == ',' || *end == '/') ++end;
        p = end; g = std::strtod(p, &end); if (end == p) return false;
        while (*end == ' ' || *end == ',' || *end == '/') ++end;
        p = end; b = std::strtod(p, &end); if (end == p) return false;
        while (*end == ' ' || *end == ',' || *end == '/') ++end;
        if (*end && *end != ')') {
            p = end; double av = std::strtod(p, &end);
            if (end != p) a = av;
        }
        out = bro::themes::Color{
            static_cast<uint8_t>(std::clamp(std::lround(r), 0L, 255L)),
            static_cast<uint8_t>(std::clamp(std::lround(g), 0L, 255L)),
            static_cast<uint8_t>(std::clamp(std::lround(b), 0L, 255L)),
        };
        alpha = static_cast<float>(std::clamp(a, 0.0, 1.0));
        return alpha > 0.01f;
    }
    if (auto parsed = bro::themes::parse_color(raw)) {
        out = *parsed;
        alpha = 1.0f;
        return true;
    }
    alpha = 0.0f;
    return false;
}

bro::themes::Color effectiveBackground(const dom::Element* el) {
    bro::themes::Color bg{255, 255, 255};
    std::vector<std::pair<bro::themes::Color, float>> layers;
    for (const dom::Node* cur = el; cur; cur = cur->parentNode()) {
        if (cur->nodeType() != dom::NodeType::Element) continue;
        const auto* e = static_cast<const dom::Element*>(cur);
        bro::themes::Color c;
        float a = 0.0f;
        if (parseCssRgba(compStyle(e, "background-color"), c, a)) {
            layers.emplace_back(c, a);
            if (a >= 0.99f) break;
        }
    }
    for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
        const float a = it->second;
        bg.r = static_cast<uint8_t>(std::lround(it->first.r * a + bg.r * (1.0f - a)));
        bg.g = static_cast<uint8_t>(std::lround(it->first.g * a + bg.g * (1.0f - a)));
        bg.b = static_cast<uint8_t>(std::lround(it->first.b * a + bg.b * (1.0f - a)));
    }
    return bg;
}

}  // namespace

void proveContrastSubtree(dom::Element* el, const LayoutProveConfig& cfg, std::vector<LayoutViolation>& out) {
    if (cfg.minApca <= 0.0 && cfg.minWcag <= 0.0) return;
    if (hasDirectText(el)) {
        bro::themes::Color fg{0, 0, 0};
        float fgA = 1.0f;
        if (parseCssRgba(compStyle(el, "color"), fg, fgA)) {
            const bro::themes::Color bg = effectiveBackground(el);
            const float apca = bro::themes::apca_contrast_abs(fg, bg);
            const float wcag = bro::themes::wcag_contrast_ratio(fg, bg);
            if ((cfg.minApca > 0.0 && apca < static_cast<float>(cfg.minApca)) ||
                (cfg.minWcag > 0.0 && wcag < static_cast<float>(cfg.minWcag))) {
                LayoutViolation v;
                v.kind = "contrast";
                v.selector = buildVerifySelector(el);
                v.element = el;
                v.actual = cfg.minApca > 0.0 ? apca : wcag;
                v.required = cfg.minApca > 0.0 ? cfg.minApca : cfg.minWcag;
                char buf[192];
                std::snprintf(buf, sizeof(buf), "%s: contrast APCA=%.1f WCAG=%.2f below target",
                              v.selector.c_str(), apca, wcag);
                v.message = buf;
                out.push_back(std::move(v));
            }
        }
    }
    for (dom::Node* ch : el->childNodes()) {
        if (ch->nodeType() == dom::NodeType::Element) {
            proveContrastSubtree(static_cast<dom::Element*>(ch), cfg, out);
        }
    }
}

namespace {

bro::themes::Color repairColorOklab(bro::themes::Color fg, bro::themes::Color bg,
                                    double minApca, double minWcag) {
    const auto meets = [&](bro::themes::Color c) -> bool {
        if (minApca > 0.0 && bro::themes::apca_contrast_abs(c, bg) < static_cast<float>(minApca)) return false;
        if (minWcag > 0.0 && bro::themes::wcag_contrast_ratio(c, bg) < static_cast<float>(minWcag)) return false;
        return true;
    };
    if (meets(fg)) return fg;

    const auto labFg = bro::themes::to_oklab(fg);
    const auto labBg = bro::themes::to_oklab(bg);
    bro::themes::Color best = fg;
    float bestDist = 1e9f;
    bool found = false;

    for (int dir : {-1, 1}) {
        const float targetL = (dir < 0) ? 0.0f : 1.0f;
        for (int step = 1; step <= 64; ++step) {
            const float t = static_cast<float>(step) / 64.0f;
            const float L = labFg.l + t * (targetL - labFg.l);
            const float chromaScale = std::max(0.15f, 1.0f - 0.5f * t);
            bro::themes::Color cand = bro::themes::from_oklab({L, labFg.a * chromaScale, labFg.b * chromaScale});
            if (meets(cand)) {
                const float d = std::abs(L - labFg.l);
                if (!found || d < bestDist) { best = cand; bestDist = d; found = true; }
                break;
            }
        }
    }
    if (found) return best;
    return (labBg.l > 0.5f) ? bro::themes::Color{0, 0, 0} : bro::themes::Color{255, 255, 255};
}

std::string fmtNum(double v) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.4f", v);
    return buf;
}

bool repairOneContainer(dom::Element* container, const LayoutProveConfig& cfg,
                        const std::vector<LayoutViolation>& cViols,
                        std::vector<StyleEdit>& edits) {
    bool changed = false;
    ContainerModel cm = extractContainerModel(container, cfg);
    const int N = static_cast<int>(cm.items.size());

    // 1. Repair negative-margin overlaps
    for (const auto& v : cViols) {
        if (v.kind == "overlap") {
            if (v.element && parsePx(compStyle(v.element, "margin-left"), 0.0) < 0.0) {
                applyInlineEdit(v.element, "margin-left", "0px", edits);
                changed = true;
            }
            if (v.itemIndex >= 0 && v.itemIndex < N && cm.items[v.itemIndex].el &&
                parsePx(compStyle(cm.items[v.itemIndex].el, "margin-right"), 0.0) < 0.0) {
                applyInlineEdit(cm.items[v.itemIndex].el, "margin-right", "0px", edits);
                changed = true;
            }
        }
    }

    // 2. Repair HarfBuzz text-overflow via overflow-wrap: break-word (guaranteed safe across all widths)
    for (const auto& v : cViols) {
        if (v.kind == "text-overflow" && v.element) {
            applyInlineEdit(v.element, "overflow-wrap", "break-word", edits);
            changed = true;
        }
    }

    // 3. Repair Flexbox overflow / minItemWidth
    if (cm.display == "flex" && N > 0) {
        bool hasOverflow = false, hasMinW = false;
        for (const auto& v : cViols) {
            if (v.kind == "overflow") hasOverflow = true;
            if (v.kind == "min-width") hasMinW = true;
        }
        if (hasOverflow || hasMinW) {
            const double availMin = std::max(1.0, cm.avail().at(cfg.widthMin, cfg.fontScaleMax));
            double sumMargins = 0.0;
            for (const auto& it : cm.items) sumMargins += std::max(0.0, it.mLeft) + std::max(0.0, it.mRight);
            double curGap = cm.colGap.at(cfg.widthMin, cfg.fontScaleMax);
            double totalGap = (N > 1) ? curGap * (N - 1) : 0.0;
            const double minNeeded = (cfg.minItemWidth > 0.0 ? (cfg.minItemWidth + 1.0) : 20.0) * N;
            if (!cm.flexWrap && availMin - sumMargins - totalGap < minNeeded && N > 1 && curGap > 0.0) {
                const double newGap = std::max(0.0, (availMin - sumMargins - minNeeded) / (N - 1));
                applyInlineEdit(container, "gap", fmtPx(newGap), edits);
                totalGap = newGap * (N - 1);
                changed = true;
            }
            const double budget = std::max(1.0, availMin - sumMargins - totalGap);
            if (hasOverflow) {
                double sumBasis = 0.0;
                for (int i = 0; i < N; ++i) sumBasis += cm.items[i].basis;
                for (int i = 0; i < N; ++i) {
                    if (!cm.items[i].el) continue;
                    if (cm.items[i].shrink <= 1e-6) {
                        applyInlineEdit(cm.items[i].el, "flex-shrink", "1", edits);
                        changed = true;
                    }
                    const double itemBudget = cm.flexWrap ? std::max(1.0, availMin - cm.items[i].mLeft - cm.items[i].mRight) : (budget / N);
                    // The minimum it cannot shrink past: min-width, or its content (min-width: auto).
                    const double floorNow = loAt(cm.items[i], true, cfg.widthMin, cfg.fontScaleMax);
                    if (cm.items[i].minW > itemBudget || floorNow > itemBudget) {
                        applyInlineEdit(cm.items[i].el, "min-width", fmtPx(std::max(cfg.minItemWidth, itemBudget * 0.95)), edits);
                        changed = true;
                    }
                }
                if (!changed && !cm.flexWrap && sumBasis > budget) {
                    const double scale = (budget * 0.98) / sumBasis;
                    for (int i = 0; i < N; ++i) {
                        if (!cm.items[i].el) continue;
                        const double nb = std::max(cfg.minItemWidth, cm.items[i].basis * scale);
                        applyInlineEdit(cm.items[i].el, "flex-basis", fmtPx(nb), edits);
                        changed = true;
                    }
                }
            }
            if (hasMinW && cfg.minItemWidth > 0.0 && !cm.flexWrap) {
                const double reqPer = cfg.minItemWidth + 1.0;
                if (reqPer * N <= budget) {
                    const double surplus = budget - reqPer * N;
                    double sumWeight = 0.0;
                    std::vector<double> weights(N, 1.0);
                    for (int i = 0; i < N; ++i) { weights[i] = std::max(1.0, cm.items[i].basis); sumWeight += weights[i]; }
                    for (int i = 0; i < N; ++i) {
                        if (!cm.items[i].el) continue;
                        const double targetB = reqPer + surplus * (weights[i] / sumWeight);
                        applyInlineEdit(cm.items[i].el, "flex-basis", fmtPx(targetB), edits);
                        applyInlineEdit(cm.items[i].el, "flex-shrink", "1", edits);
                        applyInlineEdit(cm.items[i].el, "min-width", fmtPx(reqPer), edits);
                    }
                    changed = true;
                }
            }
        }
    }

    // 4. Repair CSS Grid fr track balance
    if (cm.display == "grid" && !cm.colTracks.empty()) {
        const int C = static_cast<int>(cm.colTracks.size());
        bool hasGridIssue = false;
        for (const auto& v : cViols) {
            if (v.kind == "overflow" || v.kind == "min-width") hasGridIssue = true;
        }
        if (hasGridIssue) {
            const double availMin = std::max(1.0, cm.avail().at(cfg.widthMin, cfg.fontScaleMax));
            std::vector<double> maxMarginCol(C, 0.0);
            for (int i = 0; i < N; ++i) {
                maxMarginCol[i % C] = std::max(maxMarginCol[i % C],
                                               std::max(0.0, cm.items[i].mLeft) + std::max(0.0, cm.items[i].mRight));
            }
            double reqTrackSum = 0.0;
            std::vector<double> reqTrack(C, 0.0);
            for (int c = 0; c < C; ++c) {
                reqTrack[c] = (cfg.minItemWidth > 0.0 ? (cfg.minItemWidth + 1.0) : 1.0) + maxMarginCol[c];
                reqTrackSum += reqTrack[c];
            }
            const double curGap = cm.colGap.at(cfg.widthMin, cfg.fontScaleMax);
            double totalGap = (C > 1) ? curGap * (C - 1) : 0.0;
            if (availMin - totalGap < reqTrackSum && C > 1 && curGap > 0.0) {
                const double ng = std::max(0.0, (availMin - reqTrackSum) / (C - 1));
                applyInlineEdit(container, "column-gap", fmtPx(ng), edits);
                totalGap = ng * (C - 1);
                changed = true;
            }
            const double freeMin = std::max(1.0, availMin - totalGap);
            std::vector<double> curFr(C, 1.0);
            double sumCurFr = 0.0;
            for (int c = 0; c < C; ++c) {
                curFr[c] = cm.colTracks[c].isFr ? std::max(0.05, cm.colTracks[c].value) : std::max(0.05, cm.colTracks[c].value / 100.0);
                sumCurFr += curFr[c];
            }
            std::vector<double> newFr(C, 1.0);
            if (reqTrackSum <= freeMin) {
                const double extra = freeMin - reqTrackSum;
                for (int c = 0; c < C; ++c) {
                    const double wTarget = reqTrack[c] + extra * (curFr[c] / sumCurFr);
                    newFr[c] = (wTarget / freeMin) * static_cast<double>(C);
                }
            }
            std::ostringstream oss;
            for (int c = 0; c < C; ++c) {
                if (c > 0) oss << " ";
                oss << fmtNum(newFr[c]) << "fr";
            }
            applyInlineEdit(container, "grid-template-columns", oss.str(), edits);
            changed = true;
        }
    }
    return changed;
}

}  // namespace

void applyInlineEdit(dom::Element* el, const std::string& prop, const std::string& value,
                     std::vector<StyleEdit>& edits) {
    const std::string prev = el->style().getProperty(prop);
    if (prev == value) return;
    el->style().setProperty(prop, value);
    edits.push_back({buildVerifySelector(el), prop, prev, value});
}

std::string fmtPx(double v) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.2fpx", v);
    return buf;
}

}  // namespace verify_layout_detail

namespace {

using namespace verify_layout_detail;

LayoutProveConfig parseProveConfig(const ev::Options& oP) {
    LayoutProveConfig cfg;
    auto rd = [&](const char* k, double& dst) {
        Value v = oP.get(k);
        if (ev::isNumber(v) && std::isfinite(ev::toDouble(v))) dst = ev::toDouble(v);
    };
    auto rb = [&](const char* k, bool& dst) {
        Value v = oP.get(k);
        if (ev::isBool(v)) dst = ev::toBool(v);
    };
    Value wr = oP.get("widthRange");
    if (ev::isObject(wr)) {
        ev::Persistent a(wr);
        Value v0 = ev::getElement(a.get(), 0), v1 = ev::getElement(a.get(), 1);
        if (ev::isNumber(v0) && ev::isNumber(v1)) {
            cfg.widthMin = std::max(1.0, ev::toDouble(v0));
            cfg.widthMax = std::max(cfg.widthMin, ev::toDouble(v1));
        }
    }
    rd("minWidth", cfg.widthMin);
    rd("maxWidth", cfg.widthMax);
    if (cfg.widthMax < cfg.widthMin) cfg.widthMax = cfg.widthMin;
    Value fr = oP.get("fontScaleRange");
    if (ev::isObject(fr)) {
        ev::Persistent a(fr);
        Value v0 = ev::getElement(a.get(), 0), v1 = ev::getElement(a.get(), 1);
        if (ev::isNumber(v0) && ev::isNumber(v1)) {
            cfg.fontScaleMin = std::max(0.25, ev::toDouble(v0));
            cfg.fontScaleMax = std::max(cfg.fontScaleMin, ev::toDouble(v1));
        }
    }
    rd("minFontScale", cfg.fontScaleMin);
    rd("maxFontScale", cfg.fontScaleMax);
    if (cfg.fontScaleMax < cfg.fontScaleMin) cfg.fontScaleMax = cfg.fontScaleMin;
    rd("minItemWidth", cfg.minItemWidth);
    rd("minApca", cfg.minApca);
    rd("minWcag", cfg.minWcag);
    Value mwl = oP.get("maxWrapLines");
    if (ev::isNumber(mwl)) cfg.maxWrapLines = static_cast<int>(ev::toDouble(mwl));
    rb("checkOverflow", cfg.checkOverflow);
    rb("checkOverlap", cfg.checkOverlap);
    rb("checkTextOverflow", cfg.checkTextOverflow);
    rb("recursive", cfg.recursive);
    rb("checkMedia", cfg.checkMedia);
    Value bps = oP.get("breakpoints");
    if (ev::isArray(bps)) {
        Value lenV = ev::getProperty(bps, "length");
        uint32_t n = ev::isNumber(lenV) ? static_cast<uint32_t>(ev::toDouble(lenV)) : 0u;
        for (uint32_t i = 0; i < n; ++i) {
            Value bv = ev::getElement(bps, i);
            if (ev::isNumber(bv)) cfg.extraBreakpoints.push_back(ev::toDouble(bv));
        }
    }
    return cfg;
}

Value buildProveReportJs(const LayoutProveReport& rep, const LayoutProveConfig& cfg) {
    ev::Persistent vArr(ev::makeArray(static_cast<uint32_t>(rep.violations.size())));
    for (size_t i = 0; i < rep.violations.size(); ++i) {
        const auto& v = rep.violations[i];
        ev::ObjectBuilder vo;
        vo.set("kind", ev::fromUtf8(v.kind));
        vo.set("selector", ev::fromUtf8(v.selector));
        if (!v.containerSelector.empty()) vo.set("containerSelector", ev::fromUtf8(v.containerSelector));
        vo.set("depth", ev::fromDouble(v.depth));
        vo.set("itemIndex", ev::fromDouble(v.itemIndex));
        if (v.peerIndex >= 0) vo.set("peerIndex", ev::fromDouble(v.peerIndex));
        if (v.counterexampleWidth > 0.0) {
            vo.set("counterexampleWidth", ev::fromDouble(v.counterexampleWidth));
            vo.set("counterexampleFontScale", ev::fromDouble(v.counterexampleFontScale));
        }
        vo.set("actual", ev::fromDouble(v.actual));
        vo.set("required", ev::fromDouble(v.required));
        vo.set("message", ev::fromUtf8(v.message));
        vArr.set(ev::setElement(vArr.get(), static_cast<uint32_t>(i), vo.get()));
    }
    ev::Persistent regArr(ev::makeArray(static_cast<uint32_t>(rep.regimes.size())));
    for (size_t i = 0; i < rep.regimes.size(); ++i) {
        ev::ObjectBuilder ro;
        ro.set("widthMin", ev::fromDouble(rep.regimes[i].widthMin));
        ro.set("widthMax", ev::fromDouble(rep.regimes[i].widthMax));
        ro.set("proven", ev::fromBool(rep.regimes[i].proven));
        ro.set("violationCount", ev::fromDouble(rep.regimes[i].violationCount));
        regArr.set(ev::setElement(regArr.get(), static_cast<uint32_t>(i), ro.get()));
    }
    ev::Persistent wr(ev::makeArray(2));
    wr.set(ev::setElement(wr.get(), 0, ev::fromDouble(cfg.widthMin)));
    wr.set(ev::setElement(wr.get(), 1, ev::fromDouble(cfg.widthMax)));
    ev::Persistent fr(ev::makeArray(2));
    fr.set(ev::setElement(fr.get(), 0, ev::fromDouble(cfg.fontScaleMin)));
    fr.set(ev::setElement(fr.get(), 1, ev::fromDouble(cfg.fontScaleMax)));

    ev::Persistent uArr(ev::makeArray(static_cast<uint32_t>(rep.unsupported.size())));
    for (size_t i = 0; i < rep.unsupported.size(); ++i) {
        ev::ObjectBuilder uo;
        uo.set("selector", ev::fromUtf8(rep.unsupported[i].selector));
        uo.set("check", ev::fromUtf8(rep.unsupported[i].check));
        uo.set("reason", ev::fromUtf8(rep.unsupported[i].reason));
        uArr.set(ev::setElement(uArr.get(), static_cast<uint32_t>(i), uo.get()));
    }

    ev::ObjectBuilder o;
    o.set("proven", ev::fromBool(rep.proven));
    o.set("status", ev::fromUtf8(rep.proven ? "PROVEN"
                                 : !rep.violations.empty() ? "COUNTEREXAMPLE" : "UNSUPPORTED"));
    o.set("solver", ev::fromUtf8("css-piecewise-linear"));
    o.set("unsupported", uArr.get());
    o.set("display", ev::fromUtf8(rep.display));
    o.set("checkedItems", ev::fromDouble(rep.checkedItems));
    o.set("checkedContainers", ev::fromDouble(rep.checkedContainers));
    o.set("widthRange", wr.get());
    o.set("fontScaleRange", fr.get());
    o.set("regimes", regArr.get());
    o.set("violations", vArr.get());
    return o.get();
}

}  // namespace

Value jsVerifyProveLayout(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.verify.proveLayout: expects (element, opts?)");
    dom::Element* root = hostElementOf(args[0]);
    if (!root) return ev::throwTypeError("bro.verify.proveLayout: argument 0 must be a DOM Element");
    const LayoutProveConfig cfg = parseProveConfig(ev::Options(
        args.size() >= 2 ? args[1] : ev::undefined(), "bro.verify.proveLayout",
        {"widthRange", "fontScaleRange", "minWidth", "maxWidth", "minFontScale", "maxFontScale", "minItemWidth",
         "recursive", "checkOverflow", "checkOverlap", "checkTextOverflow", "checkMedia", "breakpoints",
         "maxWrapLines", "minWcag", "minApca"}));
    LayoutProveReport rep = runProveLayoutFull(root, cfg);
    return buildProveReportJs(rep, cfg);
}

Value jsVerifyRepairLayout(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.verify.repairLayout: expects (element, opts?)");
    dom::Element* root = hostElementOf(args[0]);
    if (!root) return ev::throwTypeError("bro.verify.repairLayout: argument 0 must be a DOM Element");
    const ev::Options opts(
        args.size() >= 2 ? args[1] : ev::undefined(), "bro.verify.repairLayout",
        {"widthRange", "fontScaleRange", "minWidth", "maxWidth", "minFontScale", "maxFontScale", "minItemWidth",
         "recursive", "checkOverflow", "checkOverlap", "checkTextOverflow", "checkMedia", "breakpoints",
         "maxWrapLines", "minWcag", "minApca", "maxIters", "mode", "cegis", "fidelityWeight"});
    const LayoutProveConfig cfg = parseProveConfig(opts);
    int maxIters = 6;
    double fidelityWeight = 0.05;
    const double mi = opts.number("maxIters", 0.0);
    if (mi >= 1) maxIters = static_cast<int>(std::min(16.0, mi));
    const bool useCegis = opts.string("mode") == "cegis" || opts.flag("cegis", false);
    const double fw = opts.number("fidelityWeight", fidelityWeight);
    if (fw >= 0.0) fidelityWeight = fw;

    std::vector<StyleEdit> edits;
    std::unordered_map<dom::Element*, std::vector<std::pair<double, double>>> cegisWitnesses;
    LayoutProveReport rep = runProveLayoutFull(root, cfg);
    const int initialViolations = static_cast<int>(rep.violations.size());
    int iters = 0;

    while (!rep.violations.empty() && iters < maxIters) {
        ++iters;
        bool changed = false;

        // 1. Repair contrast violations via Oklab hue-preserving lightness projection
        for (const auto& v : rep.violations) {
            if (v.kind == "contrast" && v.element) {
                bro::themes::Color fg{0, 0, 0};
                float a = 1.0f;
                if (parseCssRgba(compStyle(v.element, "color"), fg, a)) {
                    const bro::themes::Color bg = effectiveBackground(v.element);
                    const bro::themes::Color repCol = repairColorOklab(fg, bg, cfg.minApca, cfg.minWcag);
                    char cbuf[48];
                    std::snprintf(cbuf, sizeof(cbuf), "rgb(%u, %u, %u)", repCol.r, repCol.g, repCol.b);
                    applyInlineEdit(v.element, "color", cbuf, edits);
                    changed = true;
                }
            }
        }

        // 2. Group structural violations by container (deepest first!) and repair each container
        std::vector<dom::Element*> containers;
        for (const auto& v : rep.violations) {
            dom::Element* c = v.container ? v.container : root;
            if (v.kind == "contrast") continue;
            if (std::find(containers.begin(), containers.end(), c) == containers.end()) {
                containers.push_back(c);
            }
        }
        // Sort deepest containers first so child repairs settle before parent re-proving
        std::sort(containers.begin(), containers.end(), [&](dom::Element* a, dom::Element* b) {
            int da = 0, db = 0;
            for (const auto& v : rep.violations) {
                if ((v.container ? v.container : root) == a) da = std::max(da, v.depth);
                if ((v.container ? v.container : root) == b) db = std::max(db, v.depth);
            }
            return da > db;
        });

        for (dom::Element* cont : containers) {
            std::vector<LayoutViolation> subset;
            double subWMin = cfg.widthMin;
            for (const auto& v : rep.violations) {
                if ((v.container ? v.container : root) == cont && v.kind != "contrast") {
                    subset.push_back(v);
                    if (v.counterexampleWidth > 0.0 && v.depth > 0) subWMin = std::min(subWMin, v.counterexampleWidth);
                }
            }
            LayoutProveConfig subCfg = cfg;
            subCfg.widthMin = std::max(1.0, subWMin);
            if (useCegis) {
                if (repairContainerCegis(cont, subCfg, subset, cegisWitnesses[cont], edits, fidelityWeight)) {
                    changed = true;
                } else if (repairOneContainer(cont, subCfg, subset, edits)) {
                    changed = true;
                }
            } else {
                if (repairOneContainer(cont, subCfg, subset, edits)) changed = true;
            }
        }

        if (!changed) break;
        rep = runProveLayoutFull(root, cfg);
    }

    ev::Persistent editsArr(ev::makeArray(static_cast<uint32_t>(edits.size())));
    for (size_t i = 0; i < edits.size(); ++i) {
        ev::ObjectBuilder eo;
        eo.set("selector", ev::fromUtf8(edits[i].selector));
        eo.set("property", ev::fromUtf8(edits[i].property));
        eo.set("before", ev::fromUtf8(edits[i].before));
        eo.set("after", ev::fromUtf8(edits[i].after));
        editsArr.set(ev::setElement(editsArr.get(), static_cast<uint32_t>(i), eo.get()));
    }

    size_t totalWitnesses = 0;
    for (const auto& [_, ws] : cegisWitnesses) totalWitnesses += ws.size();
    ev::Persistent repJs(buildProveReportJs(rep, cfg));
    ev::ObjectBuilder out;
    out.set("ok", ev::fromBool(rep.proven));
    out.set("proven", ev::fromBool(rep.proven));
    out.set("status", ev::fromUtf8(rep.proven ? "PROVEN"
                                   : !rep.violations.empty() ? "COUNTEREXAMPLE" : "UNSUPPORTED"));
    out.set("mode", ev::fromUtf8(useCegis ? "cegis" : "heuristic"));
    out.set("counterexamplesSeen", ev::fromDouble(static_cast<double>(totalWitnesses)));
    out.set("iterations", ev::fromDouble(iters));
    out.set("initialViolations", ev::fromDouble(initialViolations));
    out.set("remainingViolations", ev::fromDouble(static_cast<double>(rep.violations.size())));
    out.set("edits", editsArr.get());
    out.set("report", repJs.get());
    return out.get();
}

}  // namespace bro::bronze_host
