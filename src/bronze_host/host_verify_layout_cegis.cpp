// CEGIS (Counterexample-Guided Inductive Synthesis) continuous layout repair:
// takes counterexample (width, fontScale) points produced by `bro.verify.proveLayout`,
// optimizes continuous CSS parameters (column-gap, horizontal padding, grid tracks,
// flex-basis, min-width, flex-shrink) via projected Adam over the exact CSS sizing
// model (`layoutWidthsAt` / `gridTracksAt`) while minimizing L2 drift from the
// designer's initial layout, and commits only the minimal changed properties back
// onto the live DOM.

#include "bronze_host/host_verify_layout_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

namespace bro::bronze_host::verify_layout_detail {

namespace {

enum class ParamKind {
    ColGap,
    PadLeft,
    PadRight,
    GridTrack,   // colTracks[index]
    FlexBasis,   // items[index].base (constant px)
    ItemWidth,   // items[index].widthSpec (constant px, column flex)
    ItemMinW,    // items[index].minSpec (constant px)
    ItemShrink,  // items[index].shrink
};

struct LayoutParam {
    ParamKind kind;
    int index = -1;
    bool isFr = false;
    double init = 0.0;
    double val = 0.0;
    double lo = 0.0;
    double hi = 1e4;
    double scale = 100.0;
};

std::string fmtNum2(double v) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    return buf;
}

ContainerModel applyParamsToModel(const ContainerModel& base, const std::vector<LayoutParam>& ps) {
    ContainerModel cm = base;
    for (const auto& p : ps) {
        switch (p.kind) {
            case ParamKind::ColGap:
                cm.colGap = constLin(p.val);
                break;
            case ParamKind::PadLeft:
                cm.inset = cm.inset - cm.padL + constLin(p.val);
                cm.padL = constLin(p.val);
                break;
            case ParamKind::PadRight:
                cm.inset = cm.inset - cm.padR + constLin(p.val);
                cm.padR = constLin(p.val);
                break;
            case ParamKind::GridTrack:
                if (p.index >= 0 && p.index < static_cast<int>(cm.colTracks.size())) {
                    cm.colTracks[p.index].value = p.val;
                }
                break;
            case ParamKind::FlexBasis:
                if (p.index >= 0 && p.index < static_cast<int>(cm.items.size())) {
                    cm.items[p.index].base = constLin(p.val);
                    cm.items[p.index].basis = p.val;
                }
                break;
            case ParamKind::ItemWidth:
                if (p.index >= 0 && p.index < static_cast<int>(cm.items.size())) {
                    cm.items[p.index].widthAuto = false;
                    cm.items[p.index].widthSpec = constLin(p.val);
                    cm.items[p.index].base = constLin(p.val);
                    cm.items[p.index].basis = p.val;
                }
                break;
            case ParamKind::ItemMinW:
                if (p.index >= 0 && p.index < static_cast<int>(cm.items.size())) {
                    cm.items[p.index].minAuto = false;
                    cm.items[p.index].minSpec = constLin(p.val);
                    cm.items[p.index].minW = p.val;
                }
                break;
            case ParamKind::ItemShrink:
                if (p.index >= 0 && p.index < static_cast<int>(cm.items.size())) {
                    cm.items[p.index].shrink = p.val;
                }
                break;
        }
    }
    return cm;
}

double evalWitnessLoss(const ContainerModel& cm,
                       const LayoutProveConfig& cfg,
                       const std::vector<std::pair<double, double>>& witnesses) {
    const int N = static_cast<int>(cm.items.size());
    if (N == 0) return 0.0;
    const double margin = 1.0; // 1 px safety margin so prover clears float tolerance cleanly
    double loss = 0.0;

    for (const auto& [W, F] : witnesses) {
        const double avail = std::max(0.0, cm.avail().at(W, F));
        if (cm.display == "grid" && !cm.colTracks.empty()) {
            const int C = static_cast<int>(cm.colTracks.size());
            const auto tracks = gridTracksAt(cm, W, F);
            double totalTrack = (C > 1) ? cm.colGap.at(W, F) * (C - 1) : 0.0;
            for (double t : tracks) totalTrack += t;
            const double over = totalTrack - avail + margin;
            if (over > 0.0) loss += over * over;
            for (int i = 0; i < N; ++i) {
                const int c = i % C;
                const bool clampAutoMin = !cm.colTracks[c].isFr || !cm.colTracks[c].minIsAuto;
                const double iw = gridItemWidth(cm.items[i], tracks[c], clampAutoMin, W, F);
                if (cfg.minItemWidth > 0.0) {
                    const double def = cfg.minItemWidth + margin - iw;
                    if (def > 0.0) loss += def * def;
                }
                if (cm.items[i].hasWordMetrics) {
                    const double req = cm.items[i].word.at(W, F) + cm.items[i].pbXLin.at(W, F) + margin;
                    const double def = req - iw;
                    if (def > 0.0) loss += def * def;
                }
            }
        } else if (cm.display == "flex" && cm.isColumn) {
            const auto widths = layoutWidthsAt(cm, W, F);
            for (int i = 0; i < N; ++i) {
                const double outer = widths[i] + cm.items[i].mLeftLin.at(W, F) + cm.items[i].mRightLin.at(W, F);
                const double over = outer - avail + margin;
                if (over > 0.0) loss += over * over;
                if (cfg.minItemWidth > 0.0) {
                    const double def = cfg.minItemWidth + margin - widths[i];
                    if (def > 0.0) loss += def * def;
                }
                if (cm.items[i].hasWordMetrics) {
                    const double req = cm.items[i].word.at(W, F) + cm.items[i].pbXLin.at(W, F) + margin;
                    const double def = req - widths[i];
                    if (def > 0.0) loss += def * def;
                }
            }
        } else if (cm.display == "flex" && !cm.isColumn) {
            int lines = 1;
            std::vector<int> lineOf;
            const auto widths = layoutWidthsAt(cm, W, F, &lines, &lineOf);
            if (!cm.flexWrap) {
                double sum = (N > 1) ? cm.colGap.at(W, F) * (N - 1) : 0.0;
                for (int i = 0; i < N; ++i) {
                    sum += widths[i] + cm.items[i].mLeftLin.at(W, F) + cm.items[i].mRightLin.at(W, F);
                }
                const double over = sum - avail + margin;
                if (over > 0.0) loss += over * over;
            } else {
                for (int i = 0; i < N; ++i) {
                    const double outer = widths[i] + cm.items[i].mLeftLin.at(W, F) + cm.items[i].mRightLin.at(W, F);
                    const double over = outer - avail + margin;
                    if (over > 0.0) loss += over * over;
                }
            }
            for (int i = 0; i < N; ++i) {
                if (cfg.minItemWidth > 0.0) {
                    const double def = cfg.minItemWidth + margin - widths[i];
                    if (def > 0.0) loss += def * def;
                }
                if (cm.items[i].hasWordMetrics) {
                    const double req = cm.items[i].word.at(W, F) + cm.items[i].pbXLin.at(W, F) + margin;
                    const double def = req - widths[i];
                    if (def > 0.0) loss += def * def;
                }
            }
        }
    }
    return loss;
}

}  // namespace

bool repairContainerCegis(dom::Element* container,
                          const LayoutProveConfig& cfg,
                          const std::vector<LayoutViolation>& cViols,
                          std::vector<std::pair<double, double>>& witnesses,
                          std::vector<StyleEdit>& edits,
                          double fidelityWeight) {
    ContainerModel base = extractContainerModel(container, cfg);
    if (!base.unsupported.empty() || base.items.empty()) return false;

    // Accumulate counterexamples from current violations
    for (const auto& v : cViols) {
        if (v.counterexampleWidth <= 0.0) continue;
        const double W = v.counterexampleWidth;
        const double F = v.counterexampleFontScale;
        bool dup = false;
        for (const auto& [ew, ef] : witnesses) {
            if (std::fabs(ew - W) < 0.25 && std::fabs(ef - F) < 1e-3) { dup = true; break; }
        }
        if (!dup) witnesses.emplace_back(W, F);
    }
    if (witnesses.empty()) witnesses.emplace_back(cfg.widthMin, cfg.fontScaleMax);

    // Parameterize editable continuous CSS properties
    std::vector<LayoutParam> ps;
    // (An edit sets a length in px: what it is where there is the least room.)
    const auto length = [&](ParamKind kind, const Lin& of) {
        const double px = of.at(cfg.widthMin, cfg.fontScaleMax);
        if (px > 0.0) ps.push_back({kind, -1, false, px, px, 0.0, px, std::max(8.0, px)});
    };
    length(ParamKind::ColGap, base.colGap);
    length(ParamKind::PadLeft, base.padL);
    length(ParamKind::PadRight, base.padR);

    const int N = static_cast<int>(base.items.size());
    if (base.display == "grid" && !base.colTracks.empty() && !base.autoRepeatGrid) {
        for (int c = 0; c < static_cast<int>(base.colTracks.size()); ++c) {
            const auto& t = base.colTracks[c];
            if (t.isFr) {
                ps.push_back({ParamKind::GridTrack, c, true, t.value, t.value, 0.1, 20.0, std::max(1.0, t.value)});
            } else {
                const double loPx = std::max(1.0, cfg.minItemWidth);
                ps.push_back({ParamKind::GridTrack, c, false, t.value, t.value, loPx, std::max(t.value, loPx), std::max(40.0, t.value)});
            }
        }
        for (int i = 0; i < N; ++i) {
            if (!base.items[i].el) continue;
            const double floorNow = loAt(base.items[i], true, cfg.widthMin, cfg.fontScaleMax);
            if (!base.items[i].minAuto || floorNow > std::max(1.0, cfg.minItemWidth)) {
                const double initMin = base.items[i].minAuto ? floorNow : base.items[i].minW;
                ps.push_back({ParamKind::ItemMinW, i, false, initMin, initMin, std::max(0.0, cfg.minItemWidth), std::max(initMin, cfg.minItemWidth), std::max(40.0, initMin)});
            }
        }
    } else if (base.display == "flex" && base.isColumn) {
        for (int i = 0; i < N; ++i) {
            const auto& it = base.items[i];
            if (!it.el) continue;
            const bool borderBox = compStyle(it.el, "box-sizing") == "border-box";
            const double minBox = borderBox ? 0.0 : it.pbX;
            if (!it.widthAuto && std::abs(it.widthSpec.w) < 1e-9) {
                const double curW = it.widthSpec.c;
                const double lo = std::max({1.0, cfg.minItemWidth, minBox});
                ps.push_back({ParamKind::ItemWidth, i, false, curW, curW,
                              lo, std::max({curW * 1.5, 40.0, lo}), std::max(40.0, curW)});
            }
            const double floorNow = loAt(it, false, cfg.widthMin, cfg.fontScaleMax);
            if (!it.minAuto || floorNow > 0.0) {
                const double initMin = it.minAuto ? floorNow : it.minW;
                const double lo = std::max({0.0, cfg.minItemWidth, minBox});
                ps.push_back({ParamKind::ItemMinW, i, false, initMin, initMin,
                              lo, std::max({initMin, cfg.minItemWidth, lo}), std::max(40.0, initMin)});
            }
        }
    } else if (base.display == "flex" && !base.isColumn) {
        for (int i = 0; i < N; ++i) {
            const auto& it = base.items[i];
            if (!it.el) continue;
            const bool borderBox = compStyle(it.el, "box-sizing") == "border-box";
            const double minBox = borderBox ? 0.0 : it.pbX;
            const double curBasis = it.basis;
            if (it.base.w == 0.0 && curBasis > 0.0) {
                const double lo = std::max({1.0, cfg.minItemWidth, minBox});
                ps.push_back({ParamKind::FlexBasis, i, false, curBasis, curBasis, lo, std::max({curBasis * 1.5, 40.0, lo}), std::max(40.0, curBasis)});
            }
            const double floorNow = loAt(it, true, cfg.widthMin, cfg.fontScaleMax);
            if (!it.minAuto || floorNow > 0.0) {
                const double initMin = it.minAuto ? floorNow : it.minW;
                const double lo = std::max({0.0, cfg.minItemWidth, minBox});
                ps.push_back({ParamKind::ItemMinW, i, false, initMin, initMin, lo, std::max({initMin, cfg.minItemWidth, lo}), std::max(40.0, initMin)});
            }
            if (it.shrink < 1.0) {
                ps.push_back({ParamKind::ItemShrink, i, false, it.shrink, it.shrink, 0.0, 2.0, 1.0});
            }
        }
    }

    if (ps.empty()) return false;

    const size_t P = ps.size();
    std::vector<double> m(P, 0.0), v(P, 0.0);
    const double beta1 = 0.9, beta2 = 0.999, adamEps = 1e-8;
    const double fid = std::max(0.0, fidelityWeight);

    auto evalObj = [&](const std::vector<LayoutParam>& cand) -> double {
        ContainerModel cm = applyParamsToModel(base, cand);
        double L = evalWitnessLoss(cm, cfg, witnesses);
        for (const auto& p : cand) {
            const double d = (p.val - p.init) / p.scale;
            L += fid * d * d;
        }
        return L;
    };

    bool hasBestFeas = false;
    double bestFeasObj = std::numeric_limits<double>::infinity();
    std::vector<LayoutParam> bestFeasPs;

    for (int step = 1; step <= 200; ++step) {
        const ContainerModel cmNow = applyParamsToModel(base, ps);
        const double violNow = evalWitnessLoss(cmNow, cfg, witnesses);
        if (violNow < 1e-6) {
            double objNow = 0.0;
            for (const auto& p : ps) {
                const double d = (p.val - p.init) / p.scale;
                objNow += fid * d * d;
            }
            if (!hasBestFeas || objNow < bestFeasObj) {
                hasBestFeas = true;
                bestFeasObj = objNow;
                bestFeasPs = ps;
            }
            if (step >= 24) break;
        }

        std::vector<double> grad(P, 0.0);
        for (size_t j = 0; j < P; ++j) {
            const double eps = std::max(1e-3, 1e-3 * ps[j].scale);
            const double saved = ps[j].val;
            const double vp = std::clamp(saved + eps, ps[j].lo, ps[j].hi);
            const double vm = std::clamp(saved - eps, ps[j].lo, ps[j].hi);
            const double denom = vp - vm;
            if (denom > 1e-9) {
                ps[j].val = vp;
                const double fp = evalObj(ps);
                ps[j].val = vm;
                const double fm = evalObj(ps);
                ps[j].val = saved;
                grad[j] = (fp - fm) / denom;
            }
        }

        const double bc1 = 1.0 - std::pow(beta1, static_cast<double>(step));
        const double bc2 = 1.0 - std::pow(beta2, static_cast<double>(step));
        for (size_t j = 0; j < P; ++j) {
            m[j] = beta1 * m[j] + (1.0 - beta1) * grad[j];
            v[j] = beta2 * v[j] + (1.0 - beta2) * grad[j] * grad[j];
            const double lr = (ps[j].kind == ParamKind::ItemShrink || ps[j].isFr) ? 0.06 : (0.04 * ps[j].scale);
            const double stepDelta = lr * (m[j] / bc1) / (std::sqrt(v[j] / bc2) + adamEps);
            ps[j].val = std::clamp(ps[j].val - stepDelta, ps[j].lo, ps[j].hi);
        }
    }
    if (hasBestFeas) ps = std::move(bestFeasPs);

    // Commit only changed properties back to the live DOM
    bool changed = false;
    bool gridTrackChanged = false;
    std::vector<GridTrackSpec> finalTracks = base.colTracks;

    for (const auto& p : ps) {
        const double tol = (p.kind == ParamKind::ItemShrink || p.isFr) ? 1e-2 : 0.25;
        if (std::fabs(p.val - p.init) <= tol) continue;
        switch (p.kind) {
            case ParamKind::ColGap:
                applyInlineEdit(container, "column-gap", fmtPx(p.val), edits);
                changed = true;
                break;
            case ParamKind::PadLeft:
                applyInlineEdit(container, "padding-left", fmtPx(p.val), edits);
                changed = true;
                break;
            case ParamKind::PadRight:
                applyInlineEdit(container, "padding-right", fmtPx(p.val), edits);
                changed = true;
                break;
            case ParamKind::GridTrack:
                if (p.index >= 0 && p.index < static_cast<int>(finalTracks.size())) {
                    finalTracks[p.index].value = p.val;
                    gridTrackChanged = true;
                }
                break;
            case ParamKind::FlexBasis:
                if (p.index >= 0 && p.index < N && base.items[p.index].el) {
                    const auto& it = base.items[p.index];
                    const bool borderBox = compStyle(it.el, "box-sizing") == "border-box";
                    const double cssVal = borderBox ? p.val : std::max(0.0, p.val - it.pbX);
                    applyInlineEdit(it.el, "flex-basis", fmtPx(cssVal), edits);
                    changed = true;
                }
                break;
            case ParamKind::ItemWidth:
                if (p.index >= 0 && p.index < N && base.items[p.index].el) {
                    const auto& it = base.items[p.index];
                    const bool borderBox = compStyle(it.el, "box-sizing") == "border-box";
                    const double cssVal = borderBox ? p.val : std::max(0.0, p.val - it.pbX);
                    applyInlineEdit(it.el, "width", fmtPx(cssVal), edits);
                    changed = true;
                }
                break;
            case ParamKind::ItemMinW:
                if (p.index >= 0 && p.index < N && base.items[p.index].el) {
                    const auto& it = base.items[p.index];
                    const bool borderBox = compStyle(it.el, "box-sizing") == "border-box";
                    const double cssVal = borderBox ? p.val : std::max(0.0, p.val - it.pbX);
                    applyInlineEdit(it.el, "min-width", fmtPx(cssVal), edits);
                    changed = true;
                }
                break;
            case ParamKind::ItemShrink:
                if (p.index >= 0 && p.index < N && base.items[p.index].el) {
                    applyInlineEdit(base.items[p.index].el, "flex-shrink", fmtNum2(p.val), edits);
                    changed = true;
                }
                break;
        }
    }

    if (gridTrackChanged && !finalTracks.empty()) {
        std::ostringstream oss;
        for (size_t c = 0; c < finalTracks.size(); ++c) {
            if (c > 0) oss << " ";
            if (finalTracks[c].isFr && !finalTracks[c].minIsAuto) {
                oss << "minmax(" << fmtPx(finalTracks[c].minPx) << ", " << fmtNum2(finalTracks[c].value) << "fr)";
            } else if (finalTracks[c].isFr) {
                oss << fmtNum2(finalTracks[c].value) << "fr";
            } else {
                oss << fmtPx(finalTracks[c].value);
            }
        }
        applyInlineEdit(container, "grid-template-columns", oss.str(), edits);
        changed = true;
    }

    return changed;
}

}  // namespace bro::bronze_host::verify_layout_detail
