// bro.verify.proveLayout's checks for one flex or grid container, each decided over every
// container width in [widthMin, widthMax] and font scale in [fontScaleMin, fontScaleMax]:
//
// - A counterexample is a point where the CSS sizing of host_verify_layout_model.cpp breaks
//   the property.
// - A proof is either a bound that holds over the whole box (extremes of the piecewise-linear
//   bound found at criticalPoints), or exact evaluation at the narrowest width where item
//   widths grow with the container (no percentages, and nothing that scales with the font
//   when the font scale varies).
// - Anything else is reported as unsupported: the check was not decided.

#include "bronze_host/host_verify_layout_internal.h"

#include <algorithm>
#include <cstdio>
#include <functional>

namespace bro::bronze_host::verify_layout_detail {

void proveContrastSubtree(dom::Element* el, const LayoutProveConfig& cfg, std::vector<LayoutViolation>& out);

namespace {

constexpr double kTol = 0.5;     // px: below this, a difference is layout round-off
constexpr size_t kMaxExact = 6000;

struct Ctx {
    const ContainerModel& cm;
    const LayoutProveConfig& cfg;
    int depth;
    LayoutProveReport& rep;
    std::string cSel;
    std::vector<std::pair<double, double>> pts;
    std::vector<std::vector<double>> widths;   // exact item widths at each of pts (first kMaxExact)
    bool monotone = false;                     // item widths grow with W, F does not matter

    void violation(const char* kind, int i, int peer, double W, double F, double actual, double required,
                   const std::string& msg) {
        LayoutViolation v;
        v.kind = kind;
        v.selector = i >= 0 ? cm.items[i].selector : cSel;
        v.containerSelector = cSel;
        v.element = i >= 0 ? cm.items[peer >= 0 ? peer : i].el : cm.root;
        v.container = cm.root;
        v.depth = depth;
        v.itemIndex = i;
        v.peerIndex = peer;
        v.counterexampleWidth = W;
        v.counterexampleFontScale = F;
        v.actual = actual;
        v.required = required;
        v.message = msg;
        rep.violations.push_back(std::move(v));
    }
    void undecided(int i, const char* check, const std::string& why) {
        rep.unsupported.push_back({i >= 0 ? cm.items[i].selector : cSel, check, why});
    }
    // The point where f is largest.
    std::pair<double, size_t> maxOver(const std::function<double(double, double)>& f) const {
        double best = -kInf;
        size_t at = 0;
        for (size_t p = 0; p < pts.size(); ++p) {
            const double v = f(pts[p].first, pts[p].second);
            if (v > best) { best = v; at = p; }
        }
        return {best, at};
    }
};

std::string fmt(const char* f, double a = 0, double b = 0, double c = 0, double d = 0) {
    char buf[200];
    std::snprintf(buf, sizeof(buf), f, a, b, c, d);
    return buf;
}

// Item i is at least `need(W, F)` wide everywhere: proven by `lower` (a bound built from item i's
// own forms), refuted at a point, or decided by exact evaluation where widths are monotone.
// Returns false when undecided.
bool decideAtLeast(Ctx& x, int i, const char* kind, const std::function<double(double, double)>& lower,
                   const std::function<double(double, double)>& need, const std::string& what) {
    const auto [slack, at] = x.maxOver([&](double W, double F) { return need(W, F) - lower(W, F); });
    (void)at;
    if (slack <= kTol) return true;
    for (size_t p = 0; p < x.widths.size(); ++p) {
        const auto [W, F] = x.pts[p];
        const double w = x.widths[p][i], n = need(W, F);
        if (w < n - kTol) {
            x.violation(kind, i, -1, W, F, w, n,
                        x.cm.items[i].selector + fmt(" is %.1fpx wide at width=%.1fpx fontScale=%.2f, ", w, W, F) + what);
            return true;
        }
    }
    if (x.monotone && x.widths.size() == x.pts.size()) return true;
    x.undecided(i, kind, "a bound on its width over the box does not settle it, and its width need not grow with the container's here");
    return false;
}

void checkRowNowrap(Ctx& x) {
    const ContainerModel& cm = x.cm;
    const int N = static_cast<int>(cm.items.size());
    const double gaps = N > 1 ? cm.colGap * (N - 1) : 0.0;
    if (x.cfg.checkOverflow) {
        const auto [excess, at] = x.maxOver([&](double W, double F) {
            double s = gaps - cm.avail().at(W, F);
            for (const auto& it : cm.items) {
                s += flexFloorAt(it, W, F) + it.mLeftLin.at(W, F) + it.mRightLin.at(W, F);
            }
            return s;
        });
        if (excess > kTol) {
            const auto [W, F] = x.pts[at];
            const std::vector<double> w = layoutWidthsAt(cm, W, F);
            const double right = W - cm.padR - cm.borderR;
            double pos = cm.padL + cm.borderL;
            int flagged = 0;
            for (int i = 0; i < N; ++i) {
                const double mL = cm.items[i].mLeftLin.at(W, F);
                const double mR = cm.items[i].mRightLin.at(W, F);
                pos += mL;
                const double edge = pos + w[i];
                if (edge > right + kTol || (i == N - 1 && flagged == 0)) {
                    x.violation("overflow", i, -1, W, F, edge + mR, right,
                                cm.items[i].selector + fmt(" overflows its container at width=%.1fpx fontScale=%.2f (right=%.1fpx > %.1fpx): the items cannot shrink enough",
                                                           W, F, edge + mR, right));
                    ++flagged;
                }
                pos = edge + mR + cm.colGap;
            }
        }
    }
}

void checkOverlapPairs(Ctx& x, double gap, bool vertical) {
    const ContainerModel& cm = x.cm;
    for (size_t i = 0; i + 1 < cm.items.size(); ++i) {
        const size_t j = i + 1;
        if (cm.display == "grid") {
            const size_t C = std::max<size_t>(1, cm.colTracks.size());
            if (i / C != j / C) continue;
        }
        const auto [minSpace, atSp] = x.maxOver([&](double W, double F) {
            const double sp = vertical
                ? (cm.items[i].mBottom + gap + cm.items[j].mTop)
                : (cm.items[i].mRightLin.at(W, F) + gap + cm.items[j].mLeftLin.at(W, F));
            return -sp;
        });
        const double space = -minSpace;
        if (space >= -kTol) continue;
        double W = x.pts[atSp].first;
        double F = x.pts[atSp].second;
        double worstOverlap = -space;
        if (cm.flexWrap) {
            // Under flex-wrap, adjacent items overlap only when they land on the same flex line.
            // With percentage or calc() widths, items can share a line at narrow widths and wrap
            // apart at wide widths (or vice versa), so check every critical point in x.pts.
            bool foundSameLine = false;
            worstOverlap = -1.0;
            std::vector<int> lineOf;
            for (const auto& [pw, pf] : x.pts) {
                layoutWidthsAt(cm, pw, pf, nullptr, &lineOf);
                if (lineOf[i] != lineOf[j]) continue;
                const double sp = vertical
                    ? (cm.items[i].mBottom + gap + cm.items[j].mTop)
                    : (cm.items[i].mRightLin.at(pw, pf) + gap + cm.items[j].mLeftLin.at(pw, pf));
                if (sp < -kTol && (-sp) > worstOverlap) {
                    foundSameLine = true;
                    worstOverlap = -sp;
                    W = pw;
                    F = pf;
                }
            }
            if (!foundSameLine) {
                if (!cm.hasPercent) {
                    // Fixed widths never grow with W, so widthMax holds the most per line.
                    layoutWidthsAt(cm, x.cfg.widthMax, x.cfg.fontScaleMin, nullptr, &lineOf);
                    if (lineOf[i] != lineOf[j]) continue;
                }
                // With percentage/calc widths, prove separation only if the two items'
                // minimum outer hypothetical widths exceed avail across the whole domain.
                bool alwaysSeparated = true;
                for (const auto& [pw, pf] : x.pts) {
                    const double avail = std::max(0.0, pw - cm.inset);
                    const double hi = clampSize(cm.items[i].base.at(pw, pf), loAt(cm.items[i], true, pw, pf),
                                                hiAt(cm.items[i], pw, pf)) +
                                      cm.items[i].mLeftLin.at(pw, pf) + cm.items[i].mRightLin.at(pw, pf);
                    const double hj = clampSize(cm.items[j].base.at(pw, pf), loAt(cm.items[j], true, pw, pf),
                                                hiAt(cm.items[j], pw, pf)) +
                                      cm.items[j].mLeftLin.at(pw, pf) + cm.items[j].mRightLin.at(pw, pf);
                    if (hi + gap + hj <= avail + kTol) {
                        alwaysSeparated = false;
                        break;
                    }
                }
                if (alwaysSeparated) continue;
                x.undecided(static_cast<int>(i), "overlap",
                            "flex-wrap with percentage/calc widths and negative margins may share a line");
                continue;
            }
        }
        x.violation("overlap", static_cast<int>(i), static_cast<int>(j), W, F, worstOverlap, 0.0,
                    cm.items[i].selector + " overlaps " + cm.items[j].selector + fmt(" by %.1fpx (negative margins)", worstOverlap));
    }
}

}  // namespace

void proveSingleContainer(dom::Element* root, const LayoutProveConfig& cfg, int depth,
                          ContainerModel& cm, LayoutProveReport& rep) {
    cm = extractContainerModel(root, cfg);
    if (rep.display.empty()) rep.display = cm.display;
    const int N = static_cast<int>(cm.items.size());
    rep.checkedItems += N;
    rep.checkedContainers += 1;
    if (depth == 0) proveContrastSubtree(root, cfg, rep.violations);

    Ctx x{cm, cfg, depth, rep, buildVerifySelector(root), {}, {}, false};
    if (!cm.unsupported.empty()) {
        x.undecided(-1, "container", cm.unsupported);
        for (auto& it : cm.items) it.derivedWMin = it.derivedWMax = 0.0;  // nothing nested is proved under it
        return;
    }
    if (N == 0) return;

    bool scales = false;
    for (const auto& it : cm.items) scales = scales || it.scalesWithFont;
    const bool fFixed = cfg.fontScaleMax - cfg.fontScaleMin < 1e-9;
    // (Not under flex-wrap: an item that moves up a line can get narrower as the container widens.)
    x.monotone = !cm.hasPercent && (fFixed || !scales) && !cm.flexWrap;

    std::vector<std::vector<Lin>> groups;
    if (cm.display == "grid") {
        const size_t C = std::max<size_t>(1, cm.colTracks.size());
        groups.resize(C);
        for (size_t i = 0; i < cm.items.size(); ++i) {
            for (const Lin& l : itemForms(cm, cm.items[i])) groups[i % C].push_back(l);
        }
    } else {
        for (const auto& it : cm.items) groups.push_back(itemForms(cm, it));
    }
    bool truncated = false;
    auto refreshPoints = [&]() {
        x.pts = criticalPoints(groups, cfg, &truncated);
        x.widths.clear();
        for (size_t p = 0; p < x.pts.size() && p < kMaxExact; ++p) {
            x.widths.push_back(layoutWidthsAt(cm, x.pts[p].first, x.pts[p].second));
        }
    };
    refreshPoints();
    auto giveUpIfTruncated = [&]() {
        if (!truncated) return false;
        x.undecided(-1, "container", "too many items and sizes to list the critical points with the font scale varying");
        for (auto& it : cm.items) it.derivedWMin = it.derivedWMax = 0.0;
        cm.unsupported = "too many critical points";
        return true;
    };
    if (giveUpIfTruncated()) return;

    const Lin avail = cm.avail();
    const double thr = cfg.minItemWidth;
    auto exactW = [&](int i) { return [&x, i](double W, double F) { return layoutWidthsAt(x.cm, W, F)[i]; }; };
    std::vector<std::function<double(double, double)>> lower(N), upper(N), upperAlt(N), cap(N);

    if (cm.display == "flex" && cm.isColumn) {
        // Column items are sized by their own forms alone: their widths are exact bounds.
        for (int i = 0; i < N; ++i) lower[i] = upper[i] = exactW(i);
        if (cfg.checkOverflow) {
            for (int i = 0; i < N; ++i) {
                const auto& it = cm.items[i];
                const auto [excess, at] = x.maxOver([&](double W, double F) {
                    return layoutWidthsAt(cm, W, F)[i] + it.mLeftLin.at(W, F) + it.mRightLin.at(W, F) - avail.at(W, F);
                });
                if (excess > kTol) {
                    const auto [W, F] = x.pts[at];
                    x.violation("overflow", i, -1, W, F, avail.at(W, F) + excess, avail.at(W, F),
                                it.selector + fmt(" is wider than its column container at width=%.1fpx fontScale=%.2f (by %.1fpx)", W, F, excess));
                }
            }
        }
        if (cfg.checkOverlap) checkOverlapPairs(x, cm.rowGap, true);
    } else if (cm.display == "flex" && !cm.flexWrap) {
        const double gaps = N > 1 ? cm.colGap * (N - 1) : 0.0;
        for (int i = 0; i < N; ++i) {
            const auto& it = cm.items[i];
            lower[i] = [&cm, i](double W, double F) { return flexFloorAt(cm.items[i], W, F); };
            // At most its clamped base (no growth), or all the room the others' minimums leave,
            // and at most `cap` (max-width, which the minimum beats). Each is maximized apart:
            // where the item's own terms meet a sum over the others is not a critical point.
            upper[i] = [&cm, i](double W, double F) {
                const auto& a = cm.items[i];
                return clampSize(a.base.at(W, F), loAt(a, true, W, F), hiAt(a, W, F));
            };
            upperAlt[i] = [&cm, i, gaps, avail](double W, double F) {
                const auto& a = cm.items[i];
                double others = 0.0;
                for (size_t j = 0; j < cm.items.size(); ++j) {
                    if (static_cast<int>(j) != i) {
                        others += flexFloorAt(cm.items[j], W, F) +
                                  cm.items[j].mLeftLin.at(W, F) + cm.items[j].mRightLin.at(W, F);
                    }
                }
                return avail.at(W, F) - gaps - others - a.mLeftLin.at(W, F) - a.mRightLin.at(W, F);
            };
            if (it.hasMax) {
                cap[i] = [&cm, i](double W, double F) {
                    return std::max(hiAt(cm.items[i], W, F), loAt(cm.items[i], true, W, F));
                };
            }
        }
        checkRowNowrap(x);
        if (cfg.checkOverlap) checkOverlapPairs(x, cm.colGap, false);
    } else if (cm.display == "flex") {
        for (int i = 0; i < N; ++i) {
            lower[i] = [&cm, i, avail](double W, double F) {
                const auto& a = cm.items[i];
                const double lo = loAt(a, true, W, F), hi = hiAt(a, W, F);
                const double room = avail.at(W, F) - a.mLeftLin.at(W, F) - a.mRightLin.at(W, F);
                return std::min(clampSize(a.base.at(W, F), lo, hi),
                                std::max(flexFloorAt(a, W, F), room));
            };
            upper[i] = [&cm, i, avail](double W, double F) {
                const auto& a = cm.items[i];
                const double lo = loAt(a, true, W, F), hi = hiAt(a, W, F);
                const double room = avail.at(W, F) - a.mLeftLin.at(W, F) - a.mRightLin.at(W, F);
                return std::min(std::max(hi, lo), std::max(clampSize(a.base.at(W, F), lo, hi), room));
            };
        }
        if (cfg.checkOverflow) {
            for (int i = 0; i < N; ++i) {
                const auto& it = cm.items[i];
                const auto [excess, at] = x.maxOver([&](double W, double F) {
                    return flexFloorAt(it, W, F) + it.mLeftLin.at(W, F) + it.mRightLin.at(W, F) - avail.at(W, F);
                });
                if (excess > kTol) {
                    const auto [W, F] = x.pts[at];
                    x.violation("overflow", i, -1, W, F, avail.at(W, F) + excess, avail.at(W, F),
                                it.selector + fmt(" is wider than a whole line of its wrapping container at width=%.1fpx fontScale=%.2f (by %.1fpx)", W, F, excess));
                }
            }
        }
        if (cfg.checkOverlap) checkOverlapPairs(x, cm.colGap, false);
        if (cfg.maxWrapLines > 0) {
            // Lines only increase as the container narrows and the items grow with the font.
            int lines = 0;
            double W = cfg.widthMin, F = cfg.fontScaleMax;
            if (!cm.hasPercent) {
                layoutWidthsAt(cm, W, F, &lines);
            } else {
                for (const auto& [pW, pF] : x.pts) {
                    int l = 0;
                    layoutWidthsAt(cm, pW, pF, &l);
                    if (l > lines) { lines = l; W = pW; F = pF; }
                }
            }
            if (lines > cfg.maxWrapLines) {
                x.violation("wrap-lines", -1, -1, W, F, lines, cfg.maxWrapLines,
                            x.cSel + fmt(" wraps into %.0f lines at width=%.1fpx fontScale=%.2f (maxWrapLines=%.0f)", lines, W, F, cfg.maxWrapLines));
            } else if (cm.hasPercent) {
                x.undecided(-1, "wrap-lines", "percentage sizes: the line count need not fall as the container widens");
            }
        }
    } else {
        // Grid: column c is at least its base (its items' largest minimum contribution), and at
        // least its fr share of what the fixed tracks, the gaps and the other fr columns' bases leave.
        const size_t C = std::max<size_t>(1, cm.colTracks.size());
        const double gaps = C > 1 ? cm.colGap * static_cast<double>(C - 1) : 0.0;
        double sumFr = 0.0, fixedSum = 0.0;
        for (const auto& t : cm.colTracks) (t.isFr ? sumFr : fixedSum) += t.value;
        auto colBase = [&cm, C](size_t c, double W, double F) {
            double b = 0.0;
            for (size_t i = c; i < cm.items.size(); i += C) b = std::max(b, gridContribution(cm.items[i], W, F));
            return b;
        };
        auto othersBase = [&cm, C, colBase](size_t c, double W, double F) {
            double s = 0.0;
            for (size_t d = 0; d < C; ++d) if (d != c && cm.colTracks[d].isFr) s += colBase(d, W, F);
            return s;
        };
        std::vector<double> trackLow(C), trackHigh(C);
        for (size_t c = 0; c < C; ++c) {
            if (!cm.colTracks[c].isFr) { trackLow[c] = trackHigh[c] = cm.colTracks[c].value; continue; }
            const double fr = cm.colTracks[c].value;
            const double minBase = -x.maxOver([&](double W, double F) { return -colBase(c, W, F); }).first;
            const double minShare = -x.maxOver([&](double W, double F) {
                return -(fr / std::max(1.0, sumFr)) * (avail.at(W, F) - gaps - fixedSum - othersBase(c, W, F));
            }).first;
            trackLow[c] = std::max(minBase, minShare);
            const double maxBase = x.maxOver([&](double W, double F) { return colBase(c, W, F); }).first;
            const double maxRest = x.maxOver([&](double W, double F) {
                return avail.at(W, F) - gaps - fixedSum - othersBase(c, W, F);
            }).first;
            trackHigh[c] = std::max(maxBase, maxRest);
        }
        // An item's width against these constant tracks bends where its own sizes cross them.
        for (size_t i = 0; i < cm.items.size(); ++i) {
            const size_t c = i % C;
            const Lin mLin = cm.items[i].mLeftLin + cm.items[i].mRightLin;
            groups[c].push_back(constLin(trackLow[c]) - mLin);
            groups[c].push_back(constLin(trackHigh[c]) - mLin);
        }
        refreshPoints();
        if (giveUpIfTruncated()) return;
        for (int i = 0; i < N; ++i) {
            const size_t c = static_cast<size_t>(i) % C;
            const bool fixed = !cm.colTracks[c].isFr;
            const double lowT = trackLow[c], highT = trackHigh[c];
            // An item's width does not fall as its track widens.
            lower[i] = [&cm, i, lowT, fixed](double W, double F) { return gridItemWidth(cm.items[i], lowT, fixed, W, F); };
            upper[i] = [&cm, i, highT, fixed](double W, double F) { return gridItemWidth(cm.items[i], highT, fixed, W, F); };
        }
        if (cfg.checkOverflow) {
            const auto [excess, at] = x.maxOver([&](double W, double F) {
                double s = fixedSum + gaps - avail.at(W, F);
                for (size_t c = 0; c < C; ++c) if (cm.colTracks[c].isFr) s += colBase(c, W, F);
                return s;
            });
            if (excess > kTol) {
                const auto [W, F] = x.pts[at];
                const int last = static_cast<int>(std::min<size_t>(C, cm.items.size())) - 1;
                x.violation("overflow", last, -1, W, F, avail.at(W, F) + excess, avail.at(W, F),
                            x.cSel + fmt(" grid columns need %.1fpx more than its width=%.1fpx at fontScale=%.2f: the fr columns cannot go below their content",
                                         excess, W, F));
            }
            for (int i = 0; i < N; ++i) {
                const size_t c = static_cast<size_t>(i) % C;
                if (cm.colTracks[c].isFr) continue;
                const auto& it = cm.items[i];
                const double track = cm.colTracks[c].value;
                const auto [over, at2] = x.maxOver([&](double W, double F) {
                    return gridItemWidth(it, track, true, W, F) +
                           it.mLeftLin.at(W, F) + it.mRightLin.at(W, F) - track;
                });
                if (over > kTol) {
                    const auto [W, F] = x.pts[at2];
                    x.violation("overflow", i, -1, W, F, track + over, track,
                                it.selector + fmt(" is wider than its %.1fpx grid column (by %.1fpx)", track, over));
                }
            }
        }
        if (cfg.checkOverlap) checkOverlapPairs(x, cm.colGap, false);
    }

    if (thr > 0.0) {
        for (int i = 0; i < N; ++i) {
            decideAtLeast(x, i, "min-width", lower[i], [thr](double, double) { return thr; },
                          fmt("below minItemWidth %.1fpx", thr));
        }
    }
    if (cfg.checkTextOverflow) {
        for (int i = 0; i < N; ++i) {
            const auto& it = cm.items[i];
            if (!it.hasWordMetrics) continue;
            decideAtLeast(x, i, "text-overflow", lower[i],
                          [&it](double W, double F) { return it.word.at(0.0, F) + it.pbXLin.at(W, F); },
                          "narrower than its longest unbreakable text (HarfBuzz)");
        }
    }

    // Width intervals for the containers nested in the items.
    for (int i = 0; i < N; ++i) {
        auto& it = cm.items[i];
        if (x.monotone) {
            double lo = kInf, hi = -kInf;
            for (size_t p = 0; p < x.widths.size(); ++p) {
                lo = std::min(lo, x.widths[p][i]);
                hi = std::max(hi, x.widths[p][i]);
            }
            it.derivedWMin = lo;
            it.derivedWMax = hi;
        } else {
            it.derivedWMin = -x.maxOver([&](double W, double F) { return -lower[i](W, F); }).first;
            it.derivedWMax = x.maxOver([&](double W, double F) { return upper[i](W, F); }).first;
            if (upperAlt[i]) it.derivedWMax = std::max(it.derivedWMax, x.maxOver(upperAlt[i]).first);
            if (cap[i]) it.derivedWMax = std::min(it.derivedWMax, x.maxOver(cap[i]).first);
        }
        it.derivedWMin = std::max(0.0, it.derivedWMin);
        it.derivedWMax = std::max(it.derivedWMin, it.derivedWMax);
    }
}

}  // namespace bro::bronze_host::verify_layout_detail
