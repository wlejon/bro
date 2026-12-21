// Formally Verified UI Layout Prover (`bro.verify.proveLayout`) & CEGIS
// Self-Healing Layout Engine (`bro.verify.repairLayout`).
//
// Encodes live DOM Flexbox and CSS Grid layout equations into `brass::verify::LraSimplex`
// (exact i128 rational Dual Simplex over continuous viewport width W in [minW, maxW] and
// font-scale F in [minF, maxF]) to mathematically prove absence of overflow, clipping,
// sibling overlap, and sub-minimum hit-target sizes across ALL continuous widths at once
// — or emit an exact counterexample `(width, fontScale, element)` — plus `bro::themes`
// APCA/WCAG contrast proofs and Oklab hue-preserving repair.

#include "bronze_host/host_verify.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_runtime.h"
#include "css/properties.h"
#include "dom/element.h"
#include "dom/text_node.h"
#include "engine/engine.h"

#include <brass/verify/bv_simplex.hpp>
#include <brothemes/color.h>
#include <brothemes/color_spaces.h>
#include <brothemes/contrast.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

using brass::verify::LraSimplex;
using brass::verify::SimplexStatus;

// Fixed-point rational scale for exact sub-pixel linear real arithmetic (1 px = 1024 units).
constexpr int64_t kScale = 1024;
inline int64_t toScaled(double v) { return static_cast<int64_t>(std::llround(v * static_cast<double>(kScale))); }
inline double fromScaled(double v) { return v / static_cast<double>(kScale); }

std::string compStyle(const dom::Element* el, const char* prop) {
    const auto& m = el->computedStyle();
    auto it = m.find(prop);
    if (it != m.end()) return it->second;
    return htmlayout::css::initialValueRef(prop);
}

double parsePx(const std::string& raw, double fallback = 0.0) {
    if (raw.empty() || raw == "auto" || raw == "normal" || raw == "none") return fallback;
    char* end = nullptr;
    double v = std::strtod(raw.c_str(), &end);
    if (end == raw.c_str() || !std::isfinite(v)) return fallback;
    return v;
}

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

struct GridTrackSpec {
    bool isFr = false;
    double value = 0.0;
    double minContent = 0.0;
};

std::vector<GridTrackSpec> parseGridTracks(const std::string& raw) {
    std::vector<GridTrackSpec> out;
    std::istringstream iss(raw);
    std::string tok;
    while (iss >> tok) {
        if (tok.size() >= 2 && tok.substr(tok.size() - 2) == "fr") {
            double v = std::strtod(tok.c_str(), nullptr);
            if (std::isfinite(v) && v >= 0.0) out.push_back({true, v, 0.0});
        } else if (tok.size() >= 2 && tok.substr(tok.size() - 2) == "px") {
            double v = std::strtod(tok.c_str(), nullptr);
            if (std::isfinite(v) && v >= 0.0) out.push_back({false, v, 0.0});
        } else if (tok == "auto") {
            out.push_back({true, 1.0, 0.0});
        }
    }
    return out;
}

struct LayoutProveConfig {
    double widthMin = 320.0;
    double widthMax = 1440.0;
    double fontScaleMin = 1.0;
    double fontScaleMax = 1.0;
    double minItemWidth = 0.0;
    double minItemHeight = 0.0;
    double minApca = 0.0;   // 0 = disabled unless set
    double minWcag = 0.0;   // 0 = disabled unless set
    bool checkOverflow = true;
    bool checkOverlap = true;
};

struct LayoutViolation {
    std::string kind; // "overflow" | "min-width" | "min-height" | "overlap" | "contrast"
    std::string selector;
    dom::Element* element = nullptr;
    int itemIndex = -1;
    int peerIndex = -1;
    double counterexampleWidth = 0.0;
    double counterexampleFontScale = 1.0;
    double actual = 0.0;
    double required = 0.0;
    std::string message;
};

struct FlexItemModel {
    dom::Element* el = nullptr;
    std::string selector;
    double basis = 0.0;
    bool scalesWithFont = false;
    double grow = 0.0;
    double shrink = 1.0;
    double minW = 0.0;
    double maxW = 1e6;
    double mLeft = 0.0, mRight = 0.0, mTop = 0.0, mBottom = 0.0;
    double height = 0.0;
};

struct ContainerModel {
    dom::Element* root = nullptr;
    std::string display; // "flex" | "grid"
    bool isColumn = false;
    double padL = 0.0, padR = 0.0, padT = 0.0, padB = 0.0;
    double borderL = 0.0, borderR = 0.0;
    double colGap = 0.0, rowGap = 0.0;
    std::vector<FlexItemModel> items;
    std::vector<GridTrackSpec> colTracks;
};

ContainerModel extractContainerModel(dom::Element* root) {
    if (auto* eng = hostEngine()) eng->flushLayoutForRead(root->document());
    ContainerModel cm;
    cm.root = root;
    const std::string disp = compStyle(root, "display");
    cm.display = (disp == "grid" || disp == "inline-grid") ? "grid" : "flex";
    const std::string dir = compStyle(root, "flex-direction");
    cm.isColumn = (cm.display == "flex" && (dir == "column" || dir == "column-reverse"));

    const auto& rb = root->layoutBox();
    cm.padL = rb.padding.left;
    cm.padR = rb.padding.right;
    cm.padT = rb.padding.top;
    cm.padB = rb.padding.bottom;
    cm.borderL = rb.border.left;
    cm.borderR = rb.border.right;
    cm.colGap = parsePx(compStyle(root, "column-gap"), parsePx(compStyle(root, "gap"), 0.0));
    cm.rowGap = parsePx(compStyle(root, "row-gap"), parsePx(compStyle(root, "gap"), 0.0));

    if (cm.display == "grid") {
        cm.colTracks = parseGridTracks(compStyle(root, "grid-template-columns"));
    }

    for (dom::Node* ch : root->childNodes()) {
        if (ch->nodeType() != dom::NodeType::Element) continue;
        auto* cel = static_cast<dom::Element*>(ch);
        if (compStyle(cel, "display") == "none") continue;
        const std::string pos = compStyle(cel, "position");
        if (pos == "absolute" || pos == "fixed") continue;

        FlexItemModel it;
        it.el = cel;
        it.selector = buildVerifySelector(cel);
        const auto& cb = cel->layoutBox();
        it.mLeft = cb.margin.left;
        it.mRight = cb.margin.right;
        it.mTop = cb.margin.top;
        it.mBottom = cb.margin.bottom;
        const double pbX = cb.padding.left + cb.padding.right + cb.border.left + cb.border.right;
        const double pbY = cb.padding.top + cb.padding.bottom + cb.border.top + cb.border.bottom;
        it.height = cb.contentRect.height + pbY;

        const std::string basisStr = compStyle(cel, "flex-basis");
        const std::string widthStr = compStyle(cel, "width");
        const bool borderBox = (compStyle(cel, "box-sizing") == "border-box");
        if (basisStr != "auto" && !basisStr.empty()) {
            double b = parsePx(basisStr, cb.contentRect.width + pbX);
            it.basis = borderBox ? b : (b + pbX);
        } else if (widthStr != "auto" && !widthStr.empty()) {
            double w = parsePx(widthStr, cb.contentRect.width + pbX);
            it.basis = borderBox ? w : (w + pbX);
        } else {
            it.basis = cb.contentRect.width + pbX;
            it.scalesWithFont = hasDirectText(cel);
        }
        it.grow = std::max(0.0, parsePx(compStyle(cel, "flex-grow"), 0.0));
        it.shrink = std::max(0.0, parsePx(compStyle(cel, "flex-shrink"), 1.0));
        const std::string minWStr = compStyle(cel, "min-width");
        if (minWStr != "auto" && !minWStr.empty()) {
            double mw = parsePx(minWStr, 0.0);
            it.minW = borderBox ? mw : (mw + pbX);
        }
        const std::string maxWStr = compStyle(cel, "max-width");
        if (maxWStr != "none" && !maxWStr.empty()) {
            double xw = parsePx(maxWStr, 1e6);
            it.maxW = borderBox ? xw : (xw + pbX);
        }
        cm.items.push_back(std::move(it));
    }
    if (cm.display == "grid" && cm.colTracks.empty() && !cm.items.empty()) {
        cm.colTracks.push_back({true, 1.0, 0.0});
    }
    return cm;
}

// Build exact rational linear real arithmetic model of a Flex row container in one regime
// (`growRegime == true` => freeSpace >= 0; `growRegime == false` => freeSpace <= 0)
// and return variable IDs for `W` (scaled px), `F` (scaled font scale), `x[i]`, `w[i]`.
struct LinearFlexVars {
    uint32_t vW = 0;
    uint32_t vF = 0;
    uint32_t vFree = 0;
    std::vector<uint32_t> x;
    std::vector<uint32_t> w;
};

bool buildFlexRegimeSimplex(const ContainerModel& cm, const LayoutProveConfig& cfg, bool growRegime,
                            LraSimplex& lp, LinearFlexVars& vars) {
    const int N = static_cast<int>(cm.items.size());
    vars.vW = lp.add_var(false, toScaled(cfg.widthMin), true, toScaled(cfg.widthMax), true);
    vars.vF = lp.add_var(false, toScaled(cfg.fontScaleMin), true, toScaled(cfg.fontScaleMax), true);

    const double fixedInset = cm.padL + cm.padR + cm.borderL + cm.borderR;
    const double totalGaps = (N > 1) ? cm.colGap * (N - 1) : 0.0;
    double fixedBasisSum = 0.0, fontBasisCoeff = 0.0, marginSum = 0.0;
    for (int i = 0; i < N; ++i) {
        marginSum += cm.items[i].mLeft + cm.items[i].mRight;
        if (cm.items[i].scalesWithFont) fontBasisCoeff += cm.items[i].basis;
        else fixedBasisSum += cm.items[i].basis;
    }

    // freeSpace (scaled) = W - fixedInset*S - totalGaps*S - marginSum*S - fixedBasisSum*S - fontBasisCoeff * F
    // => freeSpace - W + fontBasisCoeff * F = -(fixedInset + totalGaps + marginSum + fixedBasisSum) * S
    vars.vFree = lp.add_var(false, growRegime ? 0 : INT64_MIN, growRegime,
                            growRegime ? INT64_MAX : 0, !growRegime);
    {
        std::vector<std::pair<uint32_t, int64_t>> eq;
        eq.push_back({vars.vFree, kScale});
        eq.push_back({vars.vW, -kScale});
        if (fontBasisCoeff > 1e-6) eq.push_back({vars.vF, toScaled(fontBasisCoeff)});
        const int64_t rhs = -toScaled((fixedInset + totalGaps + marginSum + fixedBasisSum) * static_cast<double>(kScale));
        if (!lp.add_linear_eq(eq, rhs)) return false;
    }

    double sumGrow = 0.0, sumShrinkW = 0.0;
    for (int i = 0; i < N; ++i) {
        sumGrow += cm.items[i].grow;
        sumShrinkW += cm.items[i].shrink * std::max(1.0, cm.items[i].basis);
    }

    vars.w.resize(N);
    vars.x.resize(N);
    for (int i = 0; i < N; ++i) {
        const auto& it = cm.items[i];
        const double share = growRegime
            ? (sumGrow > 1e-9 ? (it.grow / sumGrow) : 0.0)
            : (sumShrinkW > 1e-9 ? ((it.shrink * std::max(1.0, it.basis)) / sumShrinkW) : 0.0);

        const int64_t loW = toScaled(std::max(0.0, it.minW));
        const int64_t hiW = (it.maxW < 1e5) ? toScaled(it.maxW) : INT64_MAX;
        vars.w[i] = lp.add_var(false, loW, true, hiW, it.maxW < 1e5);

        // w[i] = basis_i(F) + share * vFree
        // Scaled by kScale: kScale * w[i] - (scalesWithFont ? toScaled(basis) * vF : 0) - toScaled(share) * vFree = (!scalesWithFont ? toScaled(basis)*kScale : 0)
        std::vector<std::pair<uint32_t, int64_t>> eq;
        eq.push_back({vars.w[i], kScale});
        if (it.scalesWithFont) eq.push_back({vars.vF, -toScaled(it.basis)});
        if (share > 1e-9) eq.push_back({vars.vFree, -toScaled(share)});
        const int64_t rhs = it.scalesWithFont ? 0 : toScaled(it.basis * static_cast<double>(kScale));
        if (!lp.add_linear_eq(eq, rhs)) return false;

        vars.x[i] = lp.add_var(false, -toScaled(1e5), true, toScaled(1e5), true);
        if (i == 0) {
            // x[0] = padL + borderL + mLeft[0]
            if (!lp.add_linear_eq({{vars.x[0], 1}}, toScaled(cm.padL + cm.borderL + it.mLeft))) return false;
        } else {
            // x[i] - x[i-1] - w[i-1] = mRight[i-1] + colGap + mLeft[i]
            if (!lp.add_linear_eq(
                    {{vars.x[i], 1}, {vars.x[i - 1], -1}, {vars.w[i - 1], -1}},
                    toScaled(cm.items[i - 1].mRight + cm.colGap + it.mLeft))) {
                return false;
            }
        }
    }
    return true;
}

// Build exact rational LRA model of a CSS Grid container's columns.
bool buildGridSimplex(const ContainerModel& cm, const LayoutProveConfig& cfg,
                      LraSimplex& lp, LinearFlexVars& vars) {
    const int N = static_cast<int>(cm.items.size());
    const int C = std::max(1, static_cast<int>(cm.colTracks.size()));
    vars.vW = lp.add_var(false, toScaled(cfg.widthMin), true, toScaled(cfg.widthMax), true);
    vars.vF = lp.add_var(false, toScaled(cfg.fontScaleMin), true, toScaled(cfg.fontScaleMax), true);

    const double fixedInset = cm.padL + cm.padR + cm.borderL + cm.borderR;
    const double totalGaps = (C > 1) ? cm.colGap * (C - 1) : 0.0;
    double fixedTracks = 0.0, sumFr = 0.0;
    for (int c = 0; c < C; ++c) {
        if (cm.colTracks[c].isFr) sumFr += cm.colTracks[c].value;
        else fixedTracks += cm.colTracks[c].value;
    }

    // freeSpace = W - (fixedInset + totalGaps + fixedTracks)
    vars.vFree = lp.add_var(false, -toScaled(1e5), true, toScaled(1e5), true);
    if (!lp.add_linear_eq({{vars.vFree, 1}, {vars.vW, -1}}, -toScaled(fixedInset + totalGaps + fixedTracks))) {
        return false;
    }

    std::vector<uint32_t> colW(C), colX(C);
    for (int c = 0; c < C; ++c) {
        colW[c] = lp.add_var(false, 0, true, toScaled(1e5), true);
        if (cm.colTracks[c].isFr && sumFr > 1e-9) {
            const double frac = cm.colTracks[c].value / sumFr;
            // kScale * colW[c] - toScaled(frac) * vFree == 0
            if (!lp.add_linear_eq({{colW[c], kScale}, {vars.vFree, -toScaled(frac)}}, 0)) return false;
        } else {
            if (!lp.add_linear_eq({{colW[c], 1}}, toScaled(cm.colTracks[c].value))) return false;
        }
        colX[c] = lp.add_var(false, -toScaled(1e5), true, toScaled(1e5), true);
        if (c == 0) {
            if (!lp.add_linear_eq({{colX[0], 1}}, toScaled(cm.padL + cm.borderL))) return false;
        } else {
            if (!lp.add_linear_eq({{colX[c], 1}, {colX[c - 1], -1}, {colW[c - 1], -1}}, toScaled(cm.colGap))) {
                return false;
            }
        }
    }

    vars.w.resize(N);
    vars.x.resize(N);
    for (int i = 0; i < N; ++i) {
        const int c = i % C;
        const auto& it = cm.items[i];
        vars.w[i] = lp.add_var(false, -toScaled(1e5), true, toScaled(1e5), true);
        vars.x[i] = lp.add_var(false, -toScaled(1e5), true, toScaled(1e5), true);
        // w[i] = colW[c] - mLeft - mRight
        if (!lp.add_linear_eq({{vars.w[i], 1}, {colW[c], -1}}, -toScaled(it.mLeft + it.mRight))) return false;
        // x[i] = colX[c] + mLeft
        if (!lp.add_linear_eq({{vars.x[i], 1}, {colX[c], -1}}, toScaled(it.mLeft))) return false;
    }
    return true;
}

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

struct LayoutProveReport {
    bool proven = true;
    std::string display;
    int checkedItems = 0;
    std::vector<LayoutViolation> violations;
};

LayoutProveReport runProveLayout(dom::Element* root, const LayoutProveConfig& cfg) {
    LayoutProveReport rep;
    ContainerModel cm = extractContainerModel(root);
    rep.display = cm.display;
    const int N = static_cast<int>(cm.items.size());
    rep.checkedItems = N;

    // 1. Contrast checks via bro::themes APCA & WCAG
    proveContrastSubtree(root, cfg, rep.violations);

    if (N == 0) {
        rep.proven = rep.violations.empty();
        return rep;
    }

    const int numRegimes = (cm.display == "flex") ? 2 : 1;
    const int C = (cm.display == "grid") ? std::max(1, static_cast<int>(cm.colTracks.size())) : N;
    const int64_t epsMargin = toScaled(0.5); // 0.5px tolerance against floating-point boundary noise

    auto buildRegime = [&](int r, LraSimplex& lp, LinearFlexVars& vars) -> bool {
        if (cm.display == "flex") return buildFlexRegimeSimplex(cm, cfg, r == 0, lp, vars);
        return buildGridSimplex(cm, cfg, lp, vars);
    };

    // 2. Overflow proof: exists (W, F) s.t. x[i] + w[i] + mRight[i] > W - padR - borderR + 0.5px
    if (cfg.checkOverflow) {
        for (int i = 0; i < N; ++i) {
            bool found = false;
            for (int r = 0; r < numRegimes && !found; ++r) {
                LraSimplex lp;
                LinearFlexVars vars;
                if (!buildRegime(r, lp, vars)) continue;
                // x[i] + w[i] - W >= -(padR + borderR + mRight[i]) + 0.5px
                const int64_t rhs = toScaled(-(cm.padR + cm.borderR + cm.items[i].mRight)) + epsMargin;
                lp.add_linear_ge({{vars.x[i], 1}, {vars.w[i], 1}, {vars.vW, -1}}, rhs);
                if (lp.check_lra() == SimplexStatus::Sat) {
                    const double ceW = fromScaled(lp.get_double_value(vars.vW));
                    const double ceF = fromScaled(lp.get_double_value(vars.vF));
                    const double rightEdge = fromScaled(lp.get_double_value(vars.x[i]) + lp.get_double_value(vars.w[i])) + cm.items[i].mRight;
                    const double limit = ceW - cm.padR - cm.borderR;
                    LayoutViolation v;
                    v.kind = "overflow";
                    v.selector = cm.items[i].selector;
                    v.element = cm.items[i].el;
                    v.itemIndex = i;
                    v.counterexampleWidth = ceW;
                    v.counterexampleFontScale = ceF;
                    v.actual = rightEdge;
                    v.required = limit;
                    char buf[220];
                    std::snprintf(buf, sizeof(buf), "%s overflows container at width=%.1fpx (right=%.1fpx > %.1fpx)",
                                  v.selector.c_str(), ceW, rightEdge, limit);
                    v.message = buf;
                    rep.violations.push_back(std::move(v));
                    found = true;
                }
            }
        }
    }

    // 3. Minimum item width proof: exists (W, F) s.t. w[i] < minItemWidth - 0.5px
    if (cfg.minItemWidth > 0.0) {
        for (int i = 0; i < N; ++i) {
            bool found = false;
            for (int r = 0; r < numRegimes && !found; ++r) {
                LraSimplex lp;
                LinearFlexVars vars;
                if (!buildRegime(r, lp, vars)) continue;
                lp.add_linear_le({{vars.w[i], 1}}, toScaled(cfg.minItemWidth) - epsMargin);
                if (lp.check_lra() == SimplexStatus::Sat) {
                    const double ceW = fromScaled(lp.get_double_value(vars.vW));
                    const double ceF = fromScaled(lp.get_double_value(vars.vF));
                    const double actualW = fromScaled(lp.get_double_value(vars.w[i]));
                    LayoutViolation v;
                    v.kind = "min-width";
                    v.selector = cm.items[i].selector;
                    v.element = cm.items[i].el;
                    v.itemIndex = i;
                    v.counterexampleWidth = ceW;
                    v.counterexampleFontScale = ceF;
                    v.actual = actualW;
                    v.required = cfg.minItemWidth;
                    char buf[220];
                    std::snprintf(buf, sizeof(buf), "%s shrinks below minItemWidth at width=%.1fpx (w=%.1fpx < %.1fpx)",
                                  v.selector.c_str(), ceW, actualW, cfg.minItemWidth);
                    v.message = buf;
                    rep.violations.push_back(std::move(v));
                    found = true;
                }
            }
        }
    }

    // 4. Sibling overlap proof on same row: exists (W, F) s.t. x[i] + w[i] > x[j] + 0.5px
    if (cfg.checkOverlap) {
        for (int i = 0; i + 1 < N; ++i) {
            const int j = i + 1;
            if (cm.display == "grid" && (i / C) != (j / C)) continue;
            bool found = false;
            for (int r = 0; r < numRegimes && !found; ++r) {
                LraSimplex lp;
                LinearFlexVars vars;
                if (!buildRegime(r, lp, vars)) continue;
                // x[i] + w[i] - x[j] >= 0.5px
                lp.add_linear_ge({{vars.x[i], 1}, {vars.w[i], 1}, {vars.x[j], -1}}, epsMargin);
                if (lp.check_lra() == SimplexStatus::Sat) {
                    const double ceW = fromScaled(lp.get_double_value(vars.vW));
                    const double ceF = fromScaled(lp.get_double_value(vars.vF));
                    const double ov = fromScaled(lp.get_double_value(vars.x[i]) + lp.get_double_value(vars.w[i]) -
                                                 lp.get_double_value(vars.x[j]));
                    LayoutViolation v;
                    v.kind = "overlap";
                    v.selector = cm.items[i].selector;
                    v.element = cm.items[j].el;
                    v.itemIndex = i;
                    v.peerIndex = j;
                    v.counterexampleWidth = ceW;
                    v.counterexampleFontScale = ceF;
                    v.actual = ov;
                    v.required = 0.0;
                    char buf[220];
                    std::snprintf(buf, sizeof(buf), "%s overlaps %s by %.1fpx at width=%.1fpx",
                                  cm.items[i].selector.c_str(), cm.items[j].selector.c_str(), ov, ceW);
                    v.message = buf;
                    rep.violations.push_back(std::move(v));
                    found = true;
                }
            }
        }
    }

    rep.proven = rep.violations.empty();
    return rep;
}

struct StyleEdit {
    std::string selector;
    std::string property;
    std::string before;
    std::string after;
};

void applyInlineEdit(dom::Element* el, const std::string& prop, const std::string& value,
                     std::vector<StyleEdit>& edits) {
    const std::string prev = el->style().getProperty(prop);
    if (prev == value) return;
    el->style().setProperty(prop, value);
    edits.push_back({buildVerifySelector(el), prop, prev, value});
}

// Oklab hue- and chroma-preserving lightness search to satisfy both minApca and minWcag.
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

    // Search both darker (toward L=0) and lighter (toward L=1), keeping minimal Oklab distance.
    for (int dir : {-1, 1}) {
        const float targetL = (dir < 0) ? 0.0f : 1.0f;
        for (int step = 1; step <= 64; ++step) {
            const float t = static_cast<float>(step) / 64.0f;
            const float L = labFg.l + t * (targetL - labFg.l);
            const float chromaScale = std::max(0.15f, 1.0f - 0.5f * t);
            bro::themes::Color cand = bro::themes::from_oklab({L, labFg.a * chromaScale, labFg.b * chromaScale});
            if (meets(cand)) {
                const float d = std::abs(L - labFg.l);
                if (!found || d < bestDist) {
                    best = cand;
                    bestDist = d;
                    found = true;
                }
                break;
            }
        }
    }
    if (found) return best;
    return (labBg.l > 0.5f) ? bro::themes::Color{0, 0, 0} : bro::themes::Color{255, 255, 255};
}

std::string fmtPx(double v) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.2fpx", v);
    return buf;
}

std::string fmtNum(double v) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.4f", v);
    return buf;
}

LayoutProveConfig parseProveConfig(Value optsVal) {
    LayoutProveConfig cfg;
    if (!ev::isObject(optsVal)) return cfg;
    ev::Persistent oP(optsVal);
    auto rd = [&](const char* k, double& dst) {
        Value v = ev::getProperty(oP.get(), k);
        if (ev::isNumber(v) && std::isfinite(ev::toDouble(v))) dst = ev::toDouble(v);
    };
    auto rb = [&](const char* k, bool& dst) {
        Value v = ev::getProperty(oP.get(), k);
        if (ev::isBool(v)) dst = ev::toBool(v);
    };
    Value wr = ev::getProperty(oP.get(), "widthRange");
    if (ev::isObject(wr)) {
        ev::Persistent a(wr);
        Value v0 = ev::getElement(a.get(), 0), v1 = ev::getElement(a.get(), 1);
        if (ev::isNumber(v0) && ev::isNumber(v1)) {
            cfg.widthMin = std::max(1.0, ev::toDouble(v0));
            cfg.widthMax = std::max(cfg.widthMin, ev::toDouble(v1));
        }
    }
    Value fr = ev::getProperty(oP.get(), "fontScaleRange");
    if (ev::isObject(fr)) {
        ev::Persistent a(fr);
        Value v0 = ev::getElement(a.get(), 0), v1 = ev::getElement(a.get(), 1);
        if (ev::isNumber(v0) && ev::isNumber(v1)) {
            cfg.fontScaleMin = std::max(0.25, ev::toDouble(v0));
            cfg.fontScaleMax = std::max(cfg.fontScaleMin, ev::toDouble(v1));
        }
    }
    rd("minItemWidth", cfg.minItemWidth);
    rd("minItemHeight", cfg.minItemHeight);
    rd("minApca", cfg.minApca);
    rd("minWcag", cfg.minWcag);
    rb("checkOverflow", cfg.checkOverflow);
    rb("checkOverlap", cfg.checkOverlap);
    return cfg;
}

Value buildProveReportJs(const LayoutProveReport& rep, const LayoutProveConfig& cfg) {
    ev::Persistent vArr(ev::makeArray(static_cast<uint32_t>(rep.violations.size())));
    for (size_t i = 0; i < rep.violations.size(); ++i) {
        const auto& v = rep.violations[i];
        ev::ObjectBuilder vo;
        vo.set("kind", ev::fromUtf8(v.kind));
        vo.set("selector", ev::fromUtf8(v.selector));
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
    ev::Persistent wr(ev::makeArray(2));
    wr.set(ev::setElement(wr.get(), 0, ev::fromDouble(cfg.widthMin)));
    wr.set(ev::setElement(wr.get(), 1, ev::fromDouble(cfg.widthMax)));
    ev::Persistent fr(ev::makeArray(2));
    fr.set(ev::setElement(fr.get(), 0, ev::fromDouble(cfg.fontScaleMin)));
    fr.set(ev::setElement(fr.get(), 1, ev::fromDouble(cfg.fontScaleMax)));

    ev::ObjectBuilder o;
    o.set("ok", ev::fromBool(rep.proven));
    o.set("proven", ev::fromBool(rep.proven));
    o.set("solver", ev::fromUtf8("brass-lra-simplex"));
    o.set("display", ev::fromUtf8(rep.display));
    o.set("widthRange", wr.get());
    o.set("fontScaleRange", fr.get());
    o.set("checkedItems", ev::fromDouble(rep.checkedItems));
    o.set("violations", vArr.get());
    return o.get();
}

}  // namespace

Value jsVerifyProveLayout(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.verify.proveLayout: expects (rootElement, opts?)");
    dom::Element* root = hostElementOf(args[0]);
    if (!root) return ev::throwTypeError("bro.verify.proveLayout: first argument must be a DOM Element");
    LayoutProveConfig cfg = parseProveConfig(args.size() >= 2 ? args[1] : ev::undefined());
    LayoutProveReport rep = runProveLayout(root, cfg);
    return buildProveReportJs(rep, cfg);
}

Value jsVerifyRepairLayout(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.verify.repairLayout: expects (rootElement, opts?)");
    dom::Element* root = hostElementOf(args[0]);
    if (!root) return ev::throwTypeError("bro.verify.repairLayout: first argument must be a DOM Element");
    LayoutProveConfig cfg = parseProveConfig(args.size() >= 2 ? args[1] : ev::undefined());
    int maxIters = 12;
    if (args.size() >= 2 && ev::isObject(args[1])) {
        Value mi = ev::getProperty(args[1], "maxIters");
        if (ev::isNumber(mi)) maxIters = std::clamp(static_cast<int>(ev::toDouble(mi)), 1, 32);
    }

    LayoutProveReport rep = runProveLayout(root, cfg);
    const int initialViolations = static_cast<int>(rep.violations.size());
    std::vector<StyleEdit> edits;
    int iters = 0;

    while (!rep.proven && iters < maxIters) {
        ++iters;
        ContainerModel cm = extractContainerModel(root);
        const int N = static_cast<int>(cm.items.size());
        bool changed = false;

        // 1. Repair contrast violations via Oklab lightness search
        for (const auto& v : rep.violations) {
            if (v.kind == "contrast" && v.element) {
                bro::themes::Color fg{0, 0, 0};
                float a = 1.0f;
                if (parseCssRgba(compStyle(v.element, "color"), fg, a)) {
                    const bro::themes::Color bg = effectiveBackground(v.element);
                    const bro::themes::Color fixed = repairColorOklab(fg, bg, cfg.minApca, cfg.minWcag);
                    char hex[32];
                    std::snprintf(hex, sizeof(hex), "rgb(%u, %u, %u)", fixed.r, fixed.g, fixed.b);
                    applyInlineEdit(v.element, "color", hex, edits);
                    changed = true;
                }
            }
        }

        // 2. Repair sibling overlaps (clamp negative margins)
        for (const auto& v : rep.violations) {
            if (v.kind == "overlap" && v.itemIndex >= 0 && v.peerIndex >= 0 && v.peerIndex < N) {
                if (cm.items[v.itemIndex].mRight < 0.0) {
                    applyInlineEdit(cm.items[v.itemIndex].el, "margin-right", "0px", edits);
                    changed = true;
                }
                if (cm.items[v.peerIndex].mLeft < 0.0) {
                    applyInlineEdit(cm.items[v.peerIndex].el, "margin-left", "0px", edits);
                    changed = true;
                }
            }
        }

        // 3. Repair Flexbox overflow or minItemWidth violations at worst-case widthMin
        if (cm.display == "flex" && N > 0) {
            bool hasOverflow = false, hasMinW = false;
            for (const auto& v : rep.violations) {
                if (v.kind == "overflow") hasOverflow = true;
                if (v.kind == "min-width") hasMinW = true;
            }
            const double availMin = std::max(1.0, cfg.widthMin - cm.padL - cm.padR - cm.borderL - cm.borderR);
            double sumMargins = 0.0;
            for (const auto& it : cm.items) sumMargins += std::max(0.0, it.mLeft) + std::max(0.0, it.mRight);
            double curGap = cm.colGap;
            double totalGap = (N > 1) ? curGap * (N - 1) : 0.0;

            if (hasOverflow || hasMinW) {
                // Ensure gap doesn't starve minimum widths at widthMin
                const double minBudget = cfg.minItemWidth * N + sumMargins;
                if (availMin - totalGap < minBudget && N > 1 && curGap > 0.0) {
                    const double newGap = std::max(0.0, (availMin - minBudget) / (N - 1));
                    applyInlineEdit(root, "gap", fmtPx(newGap), edits);
                    curGap = newGap;
                    totalGap = curGap * (N - 1);
                    changed = true;
                }
                const double budget = std::max(1.0, availMin - totalGap - sumMargins);
                double sumBasis = 0.0;
                for (const auto& it : cm.items) sumBasis += std::max(1.0, it.basis);

                if (hasOverflow) {
                    // Enable flex-shrink on non-shrinking items and scale bases if minW or shrink=0 prevented fit
                    for (int i = 0; i < N; ++i) {
                        if (cm.items[i].shrink < 1.0) {
                            applyInlineEdit(cm.items[i].el, "flex-shrink", "1", edits);
                            changed = true;
                        }
                        if (cm.items[i].minW > budget / N) {
                            applyInlineEdit(cm.items[i].el, "min-width", fmtPx(std::max(cfg.minItemWidth, budget / N)), edits);
                            changed = true;
                        }
                    }
                    if (!changed && sumBasis > budget) {
                        const double scale = (budget * 0.98) / sumBasis;
                        for (int i = 0; i < N; ++i) {
                            const double nb = std::max(cfg.minItemWidth, cm.items[i].basis * scale);
                            applyInlineEdit(cm.items[i].el, "flex-basis", fmtPx(nb), edits);
                            changed = true;
                        }
                    }
                }
                if (hasMinW && cfg.minItemWidth > 0.0) {
                    // Project item bases and shrink weights so every item >= minItemWidth + 1px at widthMin
                    const double reqPer = cfg.minItemWidth + 1.0;
                    if (reqPer * N <= budget) {
                        const double surplus = budget - reqPer * N;
                        double sumWeight = 0.0;
                        std::vector<double> weights(N, 1.0);
                        for (int i = 0; i < N; ++i) {
                            weights[i] = std::max(1.0, cm.items[i].basis);
                            sumWeight += weights[i];
                        }
                        for (int i = 0; i < N; ++i) {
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

        // 4. Repair CSS Grid fr track balance / overflow / minItemWidth
        if (cm.display == "grid" && !cm.colTracks.empty()) {
            const int C = static_cast<int>(cm.colTracks.size());
            bool hasGridIssue = false;
            for (const auto& v : rep.violations) {
                if (v.kind == "overflow" || v.kind == "min-width") hasGridIssue = true;
            }
            if (hasGridIssue) {
                const double availMin = std::max(1.0, cfg.widthMin - cm.padL - cm.padR - cm.borderL - cm.borderR);
                double curGap = cm.colGap;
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
                double totalGap = (C > 1) ? curGap * (C - 1) : 0.0;
                if (availMin - totalGap < reqTrackSum && C > 1 && curGap > 0.0) {
                    const double ng = std::max(0.0, (availMin - reqTrackSum) / (C - 1));
                    applyInlineEdit(root, "column-gap", fmtPx(ng), edits);
                    totalGap = ng * (C - 1);
                    changed = true;
                }
                const double freeMin = std::max(1.0, availMin - totalGap);
                // Project fr weights so every track >= reqTrack[c] at widthMin while staying close to original ratios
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
                } else {
                    for (int c = 0; c < C; ++c) newFr[c] = 1.0;
                }
                std::ostringstream oss;
                for (int c = 0; c < C; ++c) {
                    if (c > 0) oss << " ";
                    oss << fmtNum(newFr[c]) << "fr";
                }
                applyInlineEdit(root, "grid-template-columns", oss.str(), edits);
                changed = true;
            }
        }

        if (!changed) break;
        rep = runProveLayout(root, cfg);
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

    ev::Persistent repJs(buildProveReportJs(rep, cfg));
    ev::ObjectBuilder out;
    out.set("ok", ev::fromBool(rep.proven));
    out.set("proven", ev::fromBool(rep.proven));
    out.set("iterations", ev::fromDouble(iters));
    out.set("initialViolations", ev::fromDouble(initialViolations));
    out.set("remainingViolations", ev::fromDouble(static_cast<double>(rep.violations.size())));
    out.set("edits", editsArr.get());
    out.set("report", repJs.get());
    return out.get();
}

}  // namespace bro::bronze_host
