// First-class Live DOM Differentiable Layout (`tape.bindDomStyle` & `tape.solveDomLayout`):
//   - Binds live `dom::Element` CSS properties (`width`, `height`, `padding`, `gap`,
//     `margin`, `flexGrow`, `flexShrink`, `flexBasis`, `gridTrack`) directly as
//     trainable `DiffTape` `LiveBinding` parameters.
//   - Solves smooth differentiable CSS Flexbox (`display: flex`) AND CSS Grid
//     (`display: grid` with `fr` tracks, rows/cols, `gap`, `padding`, `margin`)
//     directly from live DOM subtrees, returning `(N, 4)` `[x, y, w, h]` tensors.
//   - `adamStep()` / `sgdStep()` commits optimized CSS inline styles directly back
//     onto the live DOM elements in place!
#include "bronze_host/host_diff_tape_internal.h"
#include "bronze_host/host_element.h"
#include "dom/element.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

float parseCssFloat(const std::string& raw, float fallback) {
    if (raw.empty()) return fallback;
    char* end = nullptr;
    float v = std::strtof(raw.c_str(), &end);
    return (end != raw.c_str() && std::isfinite(v)) ? v : fallback;
}

bool isUnitlessCssProp(const std::string& kebab) {
    return kebab == "flex-grow" || kebab == "flex-shrink" || kebab == "opacity" || kebab == "z-index";
}

std::string formatCssValue(const std::string& kebab, float v) {
    char buf[64];
    if (isUnitlessCssProp(kebab)) {
        std::snprintf(buf, sizeof(buf), "%.4f", v);
    } else {
        std::snprintf(buf, sizeof(buf), "%.2fpx", v);
    }
    return buf;
}

std::vector<float> parseGridFrTracks(const std::string& spec, int fallbackCount) {
    std::vector<float> weights;
    std::istringstream iss(spec);
    std::string tok;
    while (iss >> tok) {
        char* end = nullptr;
        float w = std::strtof(tok.c_str(), &end);
        if (end != tok.c_str() && std::isfinite(w) && w > 0.0f) weights.push_back(w);
    }
    if (weights.empty() && fallbackCount > 0) weights.assign(static_cast<size_t>(fallbackCount), 1.0f);
    return weights;
}

DomPropBinding* findDomBinding(DiffTapeState& st, const dom::Element* el, const std::string& kebabProp) {
    for (auto& b : st.domBindings) {
        if (b.el == el && b.kebabProp == kebabProp) return &b;
    }
    return nullptr;
}

float readScalarF(const brotensor::Tensor* t) {
    float v = 0.0f;
    t->copy_to_host_raw(&v, sizeof(float));
    return v;
}

void writeScalarF(brotensor::Tensor* t, float v) {
    t->copy_from_host_raw(&v, sizeof(float));
}

float readBoundOrStyle(DiffTapeState& st, const dom::Element* el, const std::string& kebabProp,
                       float fallback, int& outSlot) {
    outSlot = -1;
    if (auto* b = findDomBinding(st, el, kebabProp)) {
        outSlot = st.ensureSlot(b->paramJs.get(), b->paramTensor);
        return readScalarF(b->paramTensor);
    }
    return parseCssFloat(el->style().getProperty(kebabProp), fallback);
}

Value js_tapeBindDomStyle(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.bindDomStyle");
    if (!st) return ev::throwTypeError("DiffTape.bindDomStyle: invalid tape");
    if (args.size() < 2) return ev::throwTypeError("DiffTape.bindDomStyle: expects (element, props)");
    dom::Element* el = hostElementOf(args[0]);
    if (!el) return ev::throwTypeError("DiffTape.bindDomStyle: argument 0 must be a DOM Element");

    std::vector<std::string> props;
    if (!readStringArray(args[1], props, "DiffTape.bindDomStyle")) return ev::undefined();

    const brotensor::Device dev = brotensor::default_device();
    ev::ObjectBuilder out;
    for (const std::string& rawProp : props) {
        const std::string kebab = dom::StyleProxy::camelToKebab(rawProp);
        if (auto* ex = findDomBinding(*st, el, kebab)) {
            out.set(rawProp, ex->paramJs.get());
            continue;
        }
        float defVal = (kebab == "flex-shrink") ? 1.0f : 0.0f;
        float initVal = parseCssFloat(el->style().getProperty(kebab), defVal);
        brotensor::Tensor initT = brotensor::Tensor::from_host_on(dev, &initVal, 1, 1);
        brotensor::Tensor* pPtr = nullptr;
        Value pJs = st->registerLiveParam("dom:" + kebab, std::move(initT), nullptr, nullptr, pPtr);

        // Keep persistent JS reference to the element so it stays alive while tape is alive
        ev::Persistent elGuard(args[0]);
        auto elShared = std::make_shared<ev::Persistent>(args[0]);
        st->liveBindings.back().pullFromLive = [elShared, el, kebab, defVal, pPtr]() {
            if (!hostElementOf(elShared->get())) return;
            writeScalarF(pPtr, parseCssFloat(el->style().getProperty(kebab), defVal));
        };
        st->liveBindings.back().pushToLive = [elShared, el, kebab, pPtr]() {
            if (!hostElementOf(elShared->get())) return;
            float v = readScalarF(pPtr);
            if (kebab == "width" || kebab == "height" || kebab == "flex-basis") v = std::max(1.0f, v);
            else if (kebab == "flex-grow" || kebab == "flex-shrink" || kebab == "gap" || kebab == "padding") v = std::max(0.0f, v);
            writeScalarF(pPtr, v);
            el->style().setProperty(kebab, formatCssValue(kebab, v));
        };

        DomPropBinding db;
        db.el = el;
        db.kebabProp = kebab;
        db.paramJs.set(pJs);
        db.paramTensor = pPtr;
        st->domBindings.push_back(std::move(db));
        out.set(rawProp, pJs);
    }
    return out.get();
}

float softplusL(float x, float beta) {
    float bx = beta * x;
    if (bx > 20.0f) return x;
    if (bx < -20.0f) return std::exp(bx) / beta;
    return std::log1p(std::exp(bx)) / beta;
}

float sigmoidL(float z) {
    if (z >= 0.0f) { float e = std::exp(-z); return 1.0f / (1.0f + e); }
    float e = std::exp(z); return e / (1.0f + e);
}

struct FlexItemRec {
    float basis = 0, grow = 0, shrink = 1, cross = 0, margin = 0;
    int sBasis = -1, sGrow = -1, sShrink = -1, sCross = -1, sMargin = -1;
};

struct GridItemRec {
    float margin = 0, weight = 1;
    int col = 0, row = 0;
    int sMargin = -1, sWeight = -1;
};

Value js_tapeSolveDomLayout(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.solveDomLayout");
    if (!st) return ev::throwTypeError("DiffTape.solveDomLayout: invalid tape");
    if (args.empty()) return ev::throwTypeError("DiffTape.solveDomLayout: expects (containerElement, opts?)");
    dom::Element* container = hostElementOf(args[0]);
    if (!container) return ev::throwTypeError("DiffTape.solveDomLayout: argument 0 must be a DOM Element");

    std::vector<dom::Element*> kids = container->children();
    if (kids.empty()) return ev::throwRangeError("DiffTape.solveDomLayout: container has no child elements");
    const int N = static_cast<int>(kids.size());

    float beta = 20.0f;
    if (args.size() >= 2 && ev::isObject(args[1])) {
        beta = std::max(1.0f, static_cast<float>(readOptDouble(args[1], "smoothBeta", 20.0)));
    }

    const std::string display = container->style().getProperty("display");
    const bool isGrid = (display == "grid" || display == "inline-grid");
    const brotensor::Device dev = brotensor::default_device();

    int sW = -1, sH = -1, sPad = -1, sGap = -1;
    const float contW = readBoundOrStyle(*st, container, "width", 400.0f, sW);
    const float contH = readBoundOrStyle(*st, container, "height", 200.0f, sH);
    const float contPad = readBoundOrStyle(*st, container, "padding", 0.0f, sPad);
    const float contGap = readBoundOrStyle(*st, container, "gap", 0.0f, sGap);

    if (!isGrid) {
        // ---- Smooth Differentiable CSS Flexbox over live DOM subtree ----
        const bool isCol = (container->style().getProperty("flex-direction") == "column");
        std::vector<FlexItemRec> items(static_cast<size_t>(N));
        bool anyReq = (sW >= 0 && st->slots[sW].requiresGrad) || (sH >= 0 && st->slots[sH].requiresGrad) ||
                      (sPad >= 0 && st->slots[sPad].requiresGrad) || (sGap >= 0 && st->slots[sGap].requiresGrad);

        for (int i = 0; i < N; ++i) {
            auto* ch = kids[static_cast<size_t>(i)];
            FlexItemRec& it = items[static_cast<size_t>(i)];
            const std::string mainProp = isCol ? "height" : "width";
            const std::string crossProp = isCol ? "width" : "height";
            if (findDomBinding(*st, ch, "flex-basis") || !ch->style().getProperty("flex-basis").empty()) {
                it.basis = readBoundOrStyle(*st, ch, "flex-basis", 50.0f, it.sBasis);
            } else {
                it.basis = readBoundOrStyle(*st, ch, mainProp, 50.0f, it.sBasis);
            }
            it.grow = std::max(0.0f, readBoundOrStyle(*st, ch, "flex-grow", 0.0f, it.sGrow));
            it.shrink = std::max(0.0f, readBoundOrStyle(*st, ch, "flex-shrink", 1.0f, it.sShrink));
            it.cross = readBoundOrStyle(*st, ch, crossProp, isCol ? contW : contH, it.sCross);
            it.margin = readBoundOrStyle(*st, ch, "margin", 0.0f, it.sMargin);
            for (int sl : {it.sBasis, it.sGrow, it.sShrink, it.sCross, it.sMargin}) {
                if (sl >= 0 && st->slots[sl].requiresGrad) anyReq = true;
            }
        }

        const float mainAvail = (isCol ? contH : contW) - 2.0f * contPad - contGap * static_cast<float>(std::max(0, N - 1));
        const float crossAvail = (isCol ? contW : contH) - 2.0f * contPad;
        float sumBasis = 0.0f, sumGrow = 1e-6f, sumShrinkW = 1e-6f;
        for (int i = 0; i < N; ++i) {
            sumBasis += items[i].basis + 2.0f * items[i].margin;
            sumGrow += items[i].grow;
            sumShrinkW += items[i].shrink * items[i].basis;
        }
        const float freeSpace = mainAvail - sumBasis;
        const float posFree = softplusL(freeSpace, beta);
        const float negFree = softplusL(-freeSpace, beta);

        std::vector<float> boxes(static_cast<size_t>(N * 4), 0.0f);
        std::vector<float> mainSz(static_cast<size_t>(N), 0.0f);
        float cursor = contPad;
        for (int i = 0; i < N; ++i) {
            const float m = std::max(1e-3f, items[i].basis + posFree * (items[i].grow / sumGrow)
                                                           - negFree * (items[i].shrink * items[i].basis / sumShrinkW));
            mainSz[i] = m;
            const float cSz = (items[i].cross > 0.0f) ? items[i].cross : std::max(1.0f, crossAvail - 2.0f * items[i].margin);
            const float mPos = cursor + items[i].margin;
            const float cPos = contPad + items[i].margin;
            if (!isCol) {
                boxes[i * 4 + 0] = mPos; boxes[i * 4 + 1] = cPos;
                boxes[i * 4 + 2] = m;    boxes[i * 4 + 3] = cSz;
            } else {
                boxes[i * 4 + 0] = cPos; boxes[i * 4 + 1] = mPos;
                boxes[i * 4 + 2] = cSz;  boxes[i * 4 + 3] = m;
            }
            cursor += m + 2.0f * items[i].margin + contGap;
        }

        brotensor::Tensor* outPtr = nullptr;
        Value outJs = st->allocArenaOutput(dev, N, 4, brotensor::Dtype::FP32, outPtr);
        outPtr->copy_from_host_raw(boxes.data(), boxes.size() * sizeof(float));
        const int sOut = st->ensureSlot(outJs, outPtr, anyReq);

        if (anyReq && st->recording) {
            auto savedItems = std::make_shared<std::vector<FlexItemRec>>(std::move(items));
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = sOut;
            op.customBackward = [savedItems, dev, N, isCol, beta, sW, sH, sPad, sGap,
                                 freeSpace, posFree, negFree, sumGrow, sumShrinkW](
                                    DiffTapeState& tape, const TapeOp& o, std::string*) -> bool {
                if (!tape.slots[o.outSlot].hasGrad) return true;
                const auto dBox = tape.slots[o.outSlot].grad.to_host_vector();
                std::vector<float> dM(static_cast<size_t>(N), 0.0f);
                std::vector<float> dMargin(static_cast<size_t>(N), 0.0f);
                std::vector<float> dCross(static_cast<size_t>(N), 0.0f);
                float dContPad = 0.0f, dContGap = 0.0f, dCrossAvail = 0.0f;

                float dCursor = 0.0f;
                for (int i = N - 1; i >= 0; --i) {
                    const float dmPos = isCol ? dBox[i * 4 + 1] : dBox[i * 4 + 0];
                    const float dcPos = isCol ? dBox[i * 4 + 0] : dBox[i * 4 + 1];
                    const float dmSz = isCol ? dBox[i * 4 + 3] : dBox[i * 4 + 2];
                    const float dcSz = isCol ? dBox[i * 4 + 2] : dBox[i * 4 + 3];

                    dM[i] += dmSz + dCursor;
                    dMargin[i] += dmPos + dcPos + 2.0f * dCursor;
                    dContPad += dcPos;
                    dContGap += dCursor;
                    dCursor += dmPos;

                    if ((*savedItems)[i].cross > 0.0f) dCross[i] += dcSz;
                    else { dCrossAvail += dcSz; dMargin[i] -= 2.0f * dcSz; }
                }
                dContPad += dCursor;

                float dPosFree = 0.0f, dNegFree = 0.0f, dSumGrow = 0.0f, dSumShrinkW = 0.0f;
                std::vector<float> dBasis(static_cast<size_t>(N), 0.0f);
                std::vector<float> dGrow(static_cast<size_t>(N), 0.0f);
                std::vector<float> dShrink(static_cast<size_t>(N), 0.0f);
                for (int i = 0; i < N; ++i) {
                    const auto& it = (*savedItems)[i];
                    const float dm = dM[i];
                    dBasis[i] += dm;
                    const float gFrac = it.grow / sumGrow;
                    dPosFree += dm * gFrac;
                    dGrow[i] += dm * posFree / sumGrow;
                    dSumGrow -= dm * posFree * gFrac / sumGrow;
                    const float sNum = it.shrink * it.basis;
                    const float sFrac = sNum / sumShrinkW;
                    dNegFree -= dm * sFrac;
                    const float dsNum = -dm * negFree / sumShrinkW;
                    dShrink[i] += dsNum * it.basis;
                    dBasis[i] += dsNum * it.shrink;
                    dSumShrinkW += dm * negFree * sFrac / sumShrinkW;
                }
                const float dFree = dPosFree * sigmoidL(beta * freeSpace) - dNegFree * sigmoidL(-beta * freeSpace);
                float dMainAvail = dFree;
                for (int i = 0; i < N; ++i) {
                    const auto& it = (*savedItems)[i];
                    dBasis[i] -= dFree;
                    dMargin[i] -= 2.0f * dFree;
                    dGrow[i] += dSumGrow;
                    dShrink[i] += dSumShrinkW * it.basis;
                    dBasis[i] += dSumShrinkW * it.shrink;
                }
                dContPad += -2.0f * dMainAvail - 2.0f * dCrossAvail;
                dContGap += -static_cast<float>(std::max(0, N - 1)) * dMainAvail;
                const float dContW = isCol ? dCrossAvail : dMainAvail;
                const float dContH = isCol ? dMainAvail : dCrossAvail;

                auto acc = [&](int sl, float v) {
                    if (sl >= 0 && tape.slots[sl].requiresGrad) {
                        tape.accumulateGrad(sl, brotensor::Tensor::from_host_on(dev, &v, 1, 1));
                    }
                };
                acc(sW, dContW); acc(sH, dContH); acc(sPad, dContPad); acc(sGap, dContGap);
                for (int i = 0; i < N; ++i) {
                    const auto& it = (*savedItems)[i];
                    acc(it.sBasis, dBasis[i]);
                    acc(it.sGrow, dGrow[i]);
                    acc(it.sShrink, dShrink[i]);
                    acc(it.sCross, dCross[i]);
                    acc(it.sMargin, dMargin[i]);
                }
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        ev::ObjectBuilder res;
        res.set("boxes", outJs);
        res.set("mode", ev::fromUtf8("flex"));
        return res.get();
    }

    // ---- Differentiable CSS Grid Layout (`display: grid`, `fr` tracks + gap + padding) ----
    std::vector<float> colW = parseGridFrTracks(container->style().getProperty("grid-template-columns"), N);
    const int nCols = std::max(1, static_cast<int>(colW.size()));
    const int nRows = (N + nCols - 1) / nCols;
    std::vector<float> rowW = parseGridFrTracks(container->style().getProperty("grid-template-rows"), nRows);
    while (static_cast<int>(rowW.size()) < nRows) rowW.push_back(1.0f);

    // Allow child `flex-grow` (if bound) to modulate its column's track weight cleanly!
    std::vector<int> colWeightSlot(static_cast<size_t>(nCols), -1);
    std::vector<GridItemRec> gItems(static_cast<size_t>(N));
    bool anyReq = (sW >= 0 && st->slots[sW].requiresGrad) || (sH >= 0 && st->slots[sH].requiresGrad) ||
                  (sPad >= 0 && st->slots[sPad].requiresGrad) || (sGap >= 0 && st->slots[sGap].requiresGrad);
    for (int i = 0; i < N; ++i) {
        auto* ch = kids[static_cast<size_t>(i)];
        gItems[i].col = i % nCols;
        gItems[i].row = i / nCols;
        gItems[i].margin = readBoundOrStyle(*st, ch, "margin", 0.0f, gItems[i].sMargin);
        if (i < nCols && findDomBinding(*st, ch, "flex-grow")) {
            colW[i] = std::max(0.05f, readBoundOrStyle(*st, ch, "flex-grow", colW[i], colWeightSlot[i]));
            anyReq = anyReq || (colWeightSlot[i] >= 0 && st->slots[colWeightSlot[i]].requiresGrad);
        }
        if (gItems[i].sMargin >= 0 && st->slots[gItems[i].sMargin].requiresGrad) anyReq = true;
    }

    float sumColW = 1e-6f, sumRowW = 1e-6f;
    for (int c = 0; c < nCols; ++c) sumColW += colW[c];
    for (int r = 0; r < nRows; ++r) sumRowW += rowW[r];
    const float availW = std::max(1.0f, contW - 2.0f * contPad - contGap * static_cast<float>(nCols - 1));
    const float availH = std::max(1.0f, contH - 2.0f * contPad - contGap * static_cast<float>(nRows - 1));

    std::vector<float> colX(static_cast<size_t>(nCols)), colSz(static_cast<size_t>(nCols));
    std::vector<float> rowY(static_cast<size_t>(nRows)), rowSz(static_cast<size_t>(nRows));
    float cx = contPad;
    for (int c = 0; c < nCols; ++c) { colX[c] = cx; colSz[c] = availW * (colW[c] / sumColW); cx += colSz[c] + contGap; }
    float cy = contPad;
    for (int r = 0; r < nRows; ++r) { rowY[r] = cy; rowSz[r] = availH * (rowW[r] / sumRowW); cy += rowSz[r] + contGap; }

    std::vector<float> boxes(static_cast<size_t>(N * 4), 0.0f);
    for (int i = 0; i < N; ++i) {
        const int c = gItems[i].col, r = gItems[i].row;
        const float m = gItems[i].margin;
        boxes[i * 4 + 0] = colX[c] + m;
        boxes[i * 4 + 1] = rowY[r] + m;
        boxes[i * 4 + 2] = std::max(1.0f, colSz[c] - 2.0f * m);
        boxes[i * 4 + 3] = std::max(1.0f, rowSz[r] - 2.0f * m);
    }

    brotensor::Tensor* outPtr = nullptr;
    Value outJs = st->allocArenaOutput(dev, N, 4, brotensor::Dtype::FP32, outPtr);
    outPtr->copy_from_host_raw(boxes.data(), boxes.size() * sizeof(float));
    const int sOut = st->ensureSlot(outJs, outPtr, anyReq);

    if (anyReq && st->recording) {
        auto savedG = std::make_shared<std::vector<GridItemRec>>(std::move(gItems));
        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = sOut;
        op.customBackward = [savedG, colW, colWeightSlot, rowW, dev, N, nCols, nRows,
                             availW, availH, sumColW, sumRowW, sW, sH, sPad, sGap](
                                DiffTapeState& tape, const TapeOp& o, std::string*) -> bool {
            if (!tape.slots[o.outSlot].hasGrad) return true;
            const auto dBox = tape.slots[o.outSlot].grad.to_host_vector();
            std::vector<float> dColX(static_cast<size_t>(nCols), 0.0f), dColSz(static_cast<size_t>(nCols), 0.0f);
            std::vector<float> dRowY(static_cast<size_t>(nRows), 0.0f), dRowSz(static_cast<size_t>(nRows), 0.0f);
            std::vector<float> dMargin(static_cast<size_t>(N), 0.0f);
            for (int i = 0; i < N; ++i) {
                const int c = (*savedG)[i].col, r = (*savedG)[i].row;
                dColX[c] += dBox[i * 4 + 0];
                dRowY[r] += dBox[i * 4 + 1];
                dColSz[c] += dBox[i * 4 + 2];
                dRowSz[r] += dBox[i * 4 + 3];
                dMargin[i] += dBox[i * 4 + 0] + dBox[i * 4 + 1] - 2.0f * (dBox[i * 4 + 2] + dBox[i * 4 + 3]);
            }
            float dContPad = 0.0f, dContGap = 0.0f;
            float dCx = 0.0f;
            for (int c = nCols - 1; c >= 0; --c) {
                dColSz[c] += dCx;
                if (c < nCols - 1) dContGap += dCx;
                dCx += dColX[c];
            }
            dContPad += dCx;
            float dCy = 0.0f;
            for (int r = nRows - 1; r >= 0; --r) {
                dRowSz[r] += dCy;
                if (r < nRows - 1) dContGap += dCy;
                dCy += dRowY[r];
            }
            dContPad += dCy;

            float dAvailW = 0.0f, dAvailH = 0.0f, dSumColW = 0.0f;
            std::vector<float> dColW(static_cast<size_t>(nCols), 0.0f);
            for (int c = 0; c < nCols; ++c) {
                const float frac = colW[c] / sumColW;
                dAvailW += dColSz[c] * frac;
                dColW[c] += dColSz[c] * (availW / sumColW);
                dSumColW -= dColSz[c] * availW * frac / sumColW;
            }
            for (int c = 0; c < nCols; ++c) dColW[c] += dSumColW;
            for (int r = 0; r < nRows; ++r) dAvailH += dRowSz[r] * (rowW[r] / sumRowW);

            const float dContW = dAvailW;
            const float dContH = dAvailH;
            dContPad += -2.0f * (dAvailW + dAvailH);
            dContGap += -static_cast<float>(nCols - 1) * dAvailW - static_cast<float>(nRows - 1) * dAvailH;

            auto acc = [&](int sl, float v) {
                if (sl >= 0 && tape.slots[sl].requiresGrad) {
                    tape.accumulateGrad(sl, brotensor::Tensor::from_host_on(dev, &v, 1, 1));
                }
            };
            acc(sW, dContW); acc(sH, dContH); acc(sPad, dContPad); acc(sGap, dContGap);
            for (int c = 0; c < nCols; ++c) acc(colWeightSlot[c], dColW[c]);
            for (int i = 0; i < N; ++i) acc((*savedG)[i].sMargin, dMargin[i]);
            return true;
        };
        st->ops.push_back(std::move(op));
    }

    ev::ObjectBuilder res;
    res.set("boxes", outJs);
    res.set("mode", ev::fromUtf8("grid"));
    return res.get();
}

}  // namespace

void registerDiffTapeDomMethods(ev::ObjectBuilder& b) {
    b.def("bindDomStyle", 2, js_tapeBindDomStyle);
    b.def("solveDomLayout", 1, js_tapeSolveDomLayout);
}

}  // namespace bro::bronze_host::diff_tape_detail
