// Differentiable 2D Vector Graphics Rasterizer (`DiffTape.rasterizeVector`, DiffVG-style
// rounded-box / circle / quadratic-Bezier SDFs with analytic antialiasing) and
// Differentiable Smooth CSS Flex/Box Layout Solver (`DiffTape.layoutSolve`).
#include "bronze_host/host_diff_tape_internal.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

inline float clampF(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float sigmoidF(float z) {
    if (z >= 0.0f) { float e = std::exp(-z); return 1.0f / (1.0f + e); }
    float e = std::exp(z); return e / (1.0f + e);
}
inline float softplusF(float x, float beta) {
    float bx = beta * x;
    if (bx > 20.0f) return x;
    if (bx < -20.0f) return std::exp(bx) / beta;
    return std::log1p(std::exp(bx)) / beta;
}

// ---- 1. Differentiable 2D Vector SDF Rasterizer -----------------------------
// Shape row [8]: [type, x0, y0, x1, y1, x2, y2, radiusOrWidth]
//   type 0: rounded rect centered at (x0,y0), half-extents (x1,y1), corner radius r
//   type 1: circle centered at (x0,y0), radius r
//   type 2: quadratic Bezier stroke (x0,y0)-(x1,y1)-(x2,y2), stroke half-width r

struct ShapeSdfGrad {
    float sdf = 0.0f;
    float d[8] = {0, 0, 0, 0, 0, 0, 0, 0};
};

ShapeSdfGrad evalShapeSdf(float px, float py, const float* s) {
    ShapeSdfGrad out;
    const int kind = static_cast<int>(std::lround(s[0]));
    if (kind == 1) {
        // Circle: sqrt((px-cx)^2 + (py-cy)^2) - r
        float dx = px - s[1], dy = py - s[2];
        float dist = std::sqrt(dx * dx + dy * dy + 1e-10f);
        out.sdf = dist - s[7];
        out.d[1] = -dx / dist;
        out.d[2] = -dy / dist;
        out.d[7] = -1.0f;
        return out;
    }
    if (kind == 0) {
        // Rounded rect: q = abs(p - c) - (half - r), sdf = length(max(q,0)) + min(max(qx,qy),0) - r
        float dx = px - s[1], dy = py - s[2];
        float sx = (dx >= 0.0f) ? 1.0f : -1.0f;
        float sy = (dy >= 0.0f) ? 1.0f : -1.0f;
        float ax = std::abs(dx), ay = std::abs(dy);
        float r = std::max(0.0f, s[7]);
        float bx = std::max(1e-4f, s[3] - r);
        float by = std::max(1e-4f, s[4] - r);
        float qx = ax - bx, qy = ay - by;
        float mx = std::max(qx, 0.0f), my = std::max(qy, 0.0f);
        float ext = std::sqrt(mx * mx + my * my + 1e-10f);
        float inMax = std::max(qx, qy);
        float inside = std::min(inMax, 0.0f);
        out.sdf = ext + inside - r;

        float dQx = (qx > 0.0f) ? (mx / ext) : 0.0f;
        float dQy = (qy > 0.0f) ? (my / ext) : 0.0f;
        if (inMax < 0.0f) {
            if (qx >= qy) dQx += 1.0f;
            else dQy += 1.0f;
        }
        // qx = |px - s1| - (s3 - r) => dqx/ds1 = -sx, dqx/ds3 = -1, dqx/dr = +1
        out.d[1] = -dQx * sx;
        out.d[2] = -dQy * sy;
        out.d[3] = (s[3] - r > 1e-4f) ? -dQx : 0.0f;
        out.d[4] = (s[4] - r > 1e-4f) ? -dQy : 0.0f;
        if (s[7] > 0.0f) {
            out.d[7] = -1.0f + ((s[3] - r > 1e-4f) ? dQx : 0.0f) + ((s[4] - r > 1e-4f) ? dQy : 0.0f);
        }
        return out;
    }

    // Kind 2: Quadratic Bezier stroke B(t) = (1-t)^2 P0 + 2(1-t)t P1 + t^2 P2
    // Sample 12 segments and take minimum segment distance (envelope theorem gives exact partials!).
    constexpr int kSegs = 12;
    float bestD2 = 1e18f;
    float bestT = 0.0f;
    float bestQx = 0.0f, bestQy = 0.0f;
    for (int k = 0; k < kSegs; ++k) {
        float t0 = static_cast<float>(k) / kSegs;
        float t1 = static_cast<float>(k + 1) / kSegs;
        auto evalB = [&](float t, float& bx, float& by) {
            float u = 1.0f - t;
            bx = u * u * s[1] + 2.0f * u * t * s[3] + t * t * s[5];
            by = u * u * s[2] + 2.0f * u * t * s[4] + t * t * s[6];
        };
        float ax, ay, bx, by;
        evalB(t0, ax, ay);
        evalB(t1, bx, by);
        float abx = bx - ax, aby = by - ay;
        float len2 = abx * abx + aby * aby + 1e-10f;
        float uSeg = clampF(((px - ax) * abx + (py - ay) * aby) / len2, 0.0f, 1.0f);
        float qx = ax + uSeg * abx, qy = ay + uSeg * aby;
        float d2 = (px - qx) * (px - qx) + (py - qy) * (py - qy);
        if (d2 < bestD2) {
            bestD2 = d2;
            bestT = t0 + uSeg * (t1 - t0);
            bestQx = qx;
            bestQy = qy;
        }
    }
    float dist = std::sqrt(bestD2 + 1e-10f);
    out.sdf = dist - s[7];
    // Envelope theorem at optimal curve parameter t*: d(dist)/dQ = -(p - Q)/dist
    float dQx = -(px - bestQx) / dist;
    float dQy = -(py - bestQy) / dist;
    float u = 1.0f - bestT;
    float w0 = u * u, w1 = 2.0f * u * bestT, w2 = bestT * bestT;
    out.d[1] = dQx * w0; out.d[2] = dQy * w0;
    out.d[3] = dQx * w1; out.d[4] = dQy * w1;
    out.d[5] = dQx * w2; out.d[6] = dQy * w2;
    out.d[7] = -1.0f;
    return out;
}

struct VectorOpData {
    int width = 32;
    int height = 32;
    float aaWidth = 0.02f;
    float bg[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    int shapesSlot = -1;
    int colorsSlot = -1;
};

void vectorForward(const VectorOpData& d, const std::vector<float>& shapes, const std::vector<float>& colors,
                   std::vector<float>& outRGBA) {
    const int S = static_cast<int>(shapes.size() / 8);
    outRGBA.assign(static_cast<size_t>(d.width * d.height) * 4, 0.0f);
    for (int y = 0; y < d.height; ++y) {
        float py = (static_cast<float>(y) + 0.5f) / static_cast<float>(d.height);
        for (int x = 0; x < d.width; ++x) {
            float px = (static_cast<float>(x) + 0.5f) / static_cast<float>(d.width);
            float cr = d.bg[0], cg = d.bg[1], cb = d.bg[2], ca = d.bg[3];
            for (int s = 0; s < S; ++s) {
                ShapeSdfGrad sg = evalShapeSdf(px, py, &shapes[s * 8]);
                float cov = sigmoidF(-sg.sdf / d.aaWidth);
                float a = clampF(colors[s * 4 + 3], 0.0f, 1.0f) * cov;
                cr = cr * (1.0f - a) + colors[s * 4 + 0] * a;
                cg = cg * (1.0f - a) + colors[s * 4 + 1] * a;
                cb = cb * (1.0f - a) + colors[s * 4 + 2] * a;
                ca = ca * (1.0f - a) + a;
            }
            size_t idx = static_cast<size_t>(y * d.width + x) * 4;
            outRGBA[idx + 0] = cr; outRGBA[idx + 1] = cg; outRGBA[idx + 2] = cb; outRGBA[idx + 3] = ca;
        }
    }
}

void vectorBackward(const VectorOpData& d, const std::vector<float>& shapes, const std::vector<float>& colors,
                    const std::vector<float>& dOutRGBA, std::vector<float>& dShapes, std::vector<float>& dColors) {
    const int S = static_cast<int>(shapes.size() / 8);
    dShapes.assign(shapes.size(), 0.0f);
    dColors.assign(colors.size(), 0.0f);

    std::vector<ShapeSdfGrad> sgs(S);
    std::vector<float> covs(S), alphas(S);
    std::vector<float> preR(S), preG(S), preB(S), preA(S);

    for (int y = 0; y < d.height; ++y) {
        float py = (static_cast<float>(y) + 0.5f) / static_cast<float>(d.height);
        for (int x = 0; x < d.width; ++x) {
            float px = (static_cast<float>(x) + 0.5f) / static_cast<float>(d.width);
            size_t idx = static_cast<size_t>(y * d.width + x) * 4;
            float dR = dOutRGBA[idx + 0], dG = dOutRGBA[idx + 1], dB = dOutRGBA[idx + 2], dA = dOutRGBA[idx + 3];
            if (std::abs(dR) + std::abs(dG) + std::abs(dB) + std::abs(dA) < 1e-12f) continue;

            float cr = d.bg[0], cg = d.bg[1], cb = d.bg[2], ca = d.bg[3];
            for (int s = 0; s < S; ++s) {
                preR[s] = cr; preG[s] = cg; preB[s] = cb; preA[s] = ca;
                sgs[s] = evalShapeSdf(px, py, &shapes[s * 8]);
                covs[s] = sigmoidF(-sgs[s].sdf / d.aaWidth);
                float a = clampF(colors[s * 4 + 3], 0.0f, 1.0f) * covs[s];
                alphas[s] = a;
                cr = cr * (1.0f - a) + colors[s * 4 + 0] * a;
                cg = cg * (1.0f - a) + colors[s * 4 + 1] * a;
                cb = cb * (1.0f - a) + colors[s * 4 + 2] * a;
                ca = ca * (1.0f - a) + a;
            }
            for (int s = S - 1; s >= 0; --s) {
                float a = alphas[s];
                float colR = colors[s * 4 + 0], colG = colors[s * 4 + 1], colB = colors[s * 4 + 2];
                float colA = clampF(colors[s * 4 + 3], 0.0f, 1.0f);
                dColors[s * 4 + 0] += dR * a;
                dColors[s * 4 + 1] += dG * a;
                dColors[s * 4 + 2] += dB * a;
                float dAlpha = dR * (colR - preR[s]) + dG * (colG - preG[s]) +
                               dB * (colB - preB[s]) + dA * (1.0f - preA[s]);
                if (colors[s * 4 + 3] > 0.0f && colors[s * 4 + 3] < 1.0f) {
                    dColors[s * 4 + 3] += dAlpha * covs[s];
                }
                float dCov = dAlpha * colA;
                float dSdf = dCov * covs[s] * (1.0f - covs[s]) * (-1.0f / d.aaWidth);
                for (int k = 1; k < 8; ++k) dShapes[s * 8 + k] += dSdf * sgs[s].d[k];

                dR *= (1.0f - a);
                dG *= (1.0f - a);
                dB *= (1.0f - a);
                dA *= (1.0f - a);
            }
        }
    }
}

Value js_tapeRasterizeVector(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.rasterizeVector");
    if (args.size() < 3 || !ev::isObject(args[2])) {
        return ev::throwTypeError("DiffTape.rasterizeVector: expects (shapes[S,8], colors[S,4], { width, height, aaWidth?, background? })");
    }
    brotensor::Tensor* shapes = requireTapeTensor(args[0], "DiffTape.rasterizeVector");
    brotensor::Tensor* colors = requireTapeTensor(args[1], "DiffTape.rasterizeVector");
    if (shapes->cols != 8 || colors->cols != 4 || shapes->rows != colors->rows) {
        return ev::throwRangeError("DiffTape.rasterizeVector: shapes must be [S,8] and colors must be [S,4]");
    }
    auto data = std::make_shared<VectorOpData>();
    const ev::Options oP(args[2], "DiffTape.rasterizeVector", {"width", "height", "aaWidth", "background"});
    data->width = std::max(1, readOptInt(oP, "width", 32));
    data->height = std::max(1, readOptInt(oP, "height", 32));
    Value aaV = oP.get("aaWidth");
    if (ev::isNumber(aaV)) data->aaWidth = std::max(1e-4f, static_cast<float>(ev::toDouble(aaV)));
    Value bgV = oP.get("background");
    if (ev::isObject(bgV)) {
        ev::Persistent a(bgV);
        for (int c = 0; c < 4; ++c) {
            Value v = ev::getElement(a.get(), c);
            if (ev::isNumber(v)) data->bg[c] = static_cast<float>(ev::toDouble(v));
        }
    }
    try {
        data->shapesSlot = st->ensureSlot(args[0], shapes);
        data->colorsSlot = st->ensureSlot(args[1], colors);
        const bool reqGrad = st->slots[data->shapesSlot].requiresGrad || st->slots[data->colorsSlot].requiresGrad;
        std::vector<float> outRGBA;
        vectorForward(*data, shapes->to_host_vector(), colors->to_host_vector(), outRGBA);
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(shapes->device, data->width * data->height, 4, brotensor::Dtype::FP32, outPtr);
        outPtr->copy_from_host_raw(outRGBA.data(), outRGBA.size() * sizeof(float));
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.customBackward = [data](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& shT = *s.slots[data->shapesSlot].value;
                const auto& coT = *s.slots[data->colorsSlot].value;
                std::vector<float> dSh, dCo;
                vectorBackward(*data, shT.to_host_vector(), coT.to_host_vector(),
                               s.slots[op2.outSlot].grad.to_host_vector(), dSh, dCo);
                if (s.slots[data->shapesSlot].requiresGrad) {
                    auto gT = brotensor::Tensor::from_host_on(shT.device, dSh.data(), shT.rows, shT.cols);
                    s.accumulateGrad(data->shapesSlot, gT);
                }
                if (s.slots[data->colorsSlot].requiresGrad) {
                    auto gT = brotensor::Tensor::from_host_on(coT.device, dCo.data(), coT.rows, coT.cols);
                    s.accumulateGrad(data->colorsSlot, gT);
                }
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.rasterizeVector: ") + ex.what());
    }
}

// ---- 2. Differentiable Smooth CSS Flex/Box Layout Solver --------------------
// items: [N, 6] = [basisW, basisH, flexGrow, flexShrink, marginX, marginY]
// container: [1, 4] = [W, H, gap, padding]
// outputs: boxes [N, 4] = [cx, cy, halfW, halfH] (directly compatible with rasterizeVector!)
struct LayoutOpData {
    int N = 0;
    bool isColumn = false;
    int alignMode = 1;   // 0=start, 1=center, 2=stretch
    float beta = 20.0f;  // smooth softplus sharpness for grow/shrink split
    int itemsSlot = -1;
    int contSlot = -1;
};

void layoutForward(const LayoutOpData& d, const std::vector<float>& items, const std::vector<float>& cont,
                   std::vector<float>& boxes) {
    const int N = d.N;
    float cW = cont[0], cH = cont[1], gap = cont[2], pad = cont[3];
    float innerMain = (d.isColumn ? cH : cW) - 2.0f * pad - gap * static_cast<float>(std::max(N - 1, 0));
    float innerCross = (d.isColumn ? cW : cH) - 2.0f * pad;

    float basisSum = 0.0f, growSum = 1e-6f, shrinkSum = 1e-6f;
    for (int i = 0; i < N; ++i) {
        float bMain = d.isColumn ? items[i * 6 + 1] : items[i * 6 + 0];
        float mMain = d.isColumn ? items[i * 6 + 5] : items[i * 6 + 4];
        float grow = std::max(0.0f, items[i * 6 + 2]);
        float shrink = std::max(0.0f, items[i * 6 + 3]);
        basisSum += bMain + 2.0f * mMain;
        growSum += grow;
        shrinkSum += shrink * std::max(bMain, 1e-4f);
    }
    float freeSpace = innerMain - basisSum;
    float posFree = softplusF(freeSpace, d.beta);
    float negFree = softplusF(-freeSpace, d.beta);

    boxes.assign(static_cast<size_t>(N) * 4, 0.0f);
    float cursor = pad;
    for (int i = 0; i < N; ++i) {
        float bMain = d.isColumn ? items[i * 6 + 1] : items[i * 6 + 0];
        float bCross = d.isColumn ? items[i * 6 + 0] : items[i * 6 + 1];
        float grow = std::max(0.0f, items[i * 6 + 2]);
        float shrink = std::max(0.0f, items[i * 6 + 3]);
        float mMain = d.isColumn ? items[i * 6 + 5] : items[i * 6 + 4];
        float mCross = d.isColumn ? items[i * 6 + 4] : items[i * 6 + 5];

        float mainSz = bMain + posFree * (grow / growSum) - negFree * (shrink * std::max(bMain, 1e-4f) / shrinkSum);
        float crossSz = (d.alignMode == 2) ? (innerCross - 2.0f * mCross) : bCross;
        float mainCenter = cursor + mMain + 0.5f * mainSz;
        float crossCenter = (d.alignMode == 0) ? (pad + mCross + 0.5f * crossSz)
                          : (pad + 0.5f * innerCross);
        cursor += 2.0f * mMain + mainSz + gap;

        if (!d.isColumn) {
            boxes[i * 4 + 0] = mainCenter;  boxes[i * 4 + 1] = crossCenter;
            boxes[i * 4 + 2] = 0.5f * mainSz; boxes[i * 4 + 3] = 0.5f * crossSz;
        } else {
            boxes[i * 4 + 0] = crossCenter; boxes[i * 4 + 1] = mainCenter;
            boxes[i * 4 + 2] = 0.5f * crossSz; boxes[i * 4 + 3] = 0.5f * mainSz;
        }
    }
}

void layoutBackward(const LayoutOpData& d, const std::vector<float>& items, const std::vector<float>& cont,
                    const std::vector<float>& dBoxes, std::vector<float>& dItems, std::vector<float>& dCont) {
    // Exact reverse via compact analytic pullback of the smooth flex pass.
    const int N = d.N;
    dItems.assign(items.size(), 0.0f);
    dCont.assign(cont.size(), 0.0f);

    float cW = cont[0], cH = cont[1], gap = cont[2], pad = cont[3];
    float innerMain = (d.isColumn ? cH : cW) - 2.0f * pad - gap * static_cast<float>(std::max(N - 1, 0));
    float innerCross = (d.isColumn ? cW : cH) - 2.0f * pad;
    (void)innerCross;

    float basisSum = 0.0f, growSum = 1e-6f, shrinkSum = 1e-6f;
    for (int i = 0; i < N; ++i) {
        float bMain = d.isColumn ? items[i * 6 + 1] : items[i * 6 + 0];
        float mMain = d.isColumn ? items[i * 6 + 5] : items[i * 6 + 4];
        basisSum += bMain + 2.0f * mMain;
        growSum += std::max(0.0f, items[i * 6 + 2]);
        shrinkSum += std::max(0.0f, items[i * 6 + 3]) * std::max(bMain, 1e-4f);
    }
    float freeSpace = innerMain - basisSum;
    float posFree = softplusF(freeSpace, d.beta);
    float negFree = softplusF(-freeSpace, d.beta);
    float sigPos = sigmoidF(d.beta * freeSpace);
    float sigNeg = sigmoidF(-d.beta * freeSpace);

    float dCursor = 0.0f, dPosFree = 0.0f, dNegFree = 0.0f;
    float dGrowSum = 0.0f, dShrinkSum = 0.0f;
    float dInnerCross = 0.0f, dPad = 0.0f, dGap = 0.0f;

    for (int i = N - 1; i >= 0; --i) {
        float dMainCenter = d.isColumn ? dBoxes[i * 4 + 1] : dBoxes[i * 4 + 0];
        float dCrossCenter = d.isColumn ? dBoxes[i * 4 + 0] : dBoxes[i * 4 + 1];
        float dMainSz = 0.5f * (d.isColumn ? dBoxes[i * 4 + 3] : dBoxes[i * 4 + 2]);
        float dCrossSz = 0.5f * (d.isColumn ? dBoxes[i * 4 + 2] : dBoxes[i * 4 + 3]);

        // cursor_next = cursor + 2*mMain + mainSz + gap
        dMainSz += dCursor;
        dGap += dCursor;
        float dMMain = 2.0f * dCursor + dMainCenter;
        dMainSz += 0.5f * dMainCenter;
        dCursor += dMainCenter;

        // crossCenter / crossSz
        float dMCross = 0.0f;
        if (d.alignMode == 0) {
            dPad += dCrossCenter;
            dMCross += dCrossCenter;
            dCrossSz += 0.5f * dCrossCenter;
        } else {
            dPad += dCrossCenter;
            dInnerCross += 0.5f * dCrossCenter;
        }
        float dBCross = 0.0f;
        if (d.alignMode == 2) {
            dInnerCross += dCrossSz;
            dMCross -= 2.0f * dCrossSz;
        } else {
            dBCross += dCrossSz;
        }

        // mainSz = bMain + posFree*(grow/growSum) - negFree*(shrink*bMainClamped/shrinkSum)
        float bMain = d.isColumn ? items[i * 6 + 1] : items[i * 6 + 0];
        float bClamp = std::max(bMain, 1e-4f);
        float grow = std::max(0.0f, items[i * 6 + 2]);
        float shrink = std::max(0.0f, items[i * 6 + 3]);

        float dBMain = dMainSz;
        dPosFree += dMainSz * (grow / growSum);
        float dGrow = dMainSz * (posFree / growSum);
        dGrowSum -= dMainSz * (posFree * grow / (growSum * growSum));

        dNegFree -= dMainSz * (shrink * bClamp / shrinkSum);
        float dShrink = -dMainSz * (negFree * bClamp / shrinkSum);
        if (bMain > 1e-4f) dBMain -= dMainSz * (negFree * shrink / shrinkSum);
        dShrinkSum += dMainSz * (negFree * shrink * bClamp / (shrinkSum * shrinkSum));

        if (!d.isColumn) {
            dItems[i * 6 + 0] += dBMain;  dItems[i * 6 + 1] += dBCross;
            dItems[i * 6 + 4] += dMMain;  dItems[i * 6 + 5] += dMCross;
        } else {
            dItems[i * 6 + 1] += dBMain;  dItems[i * 6 + 0] += dBCross;
            dItems[i * 6 + 5] += dMMain;  dItems[i * 6 + 4] += dMCross;
        }
        if (items[i * 6 + 2] > 0.0f) dItems[i * 6 + 2] += dGrow;
        if (items[i * 6 + 3] > 0.0f) dItems[i * 6 + 3] += dShrink;
    }
    dPad += dCursor;

    float dFree = dPosFree * sigPos - dNegFree * sigNeg;
    float dInnerMain = dFree;
    float dBasisSum = -dFree;
    for (int i = 0; i < N; ++i) {
        float bMain = d.isColumn ? items[i * 6 + 1] : items[i * 6 + 0];
        float bClamp = std::max(bMain, 1e-4f);
        float shrink = std::max(0.0f, items[i * 6 + 3]);
        float dBM = dBasisSum + ((bMain > 1e-4f) ? (dShrinkSum * shrink) : 0.0f);
        float dMM = 2.0f * dBasisSum;
        if (!d.isColumn) { dItems[i * 6 + 0] += dBM; dItems[i * 6 + 4] += dMM; }
        else { dItems[i * 6 + 1] += dBM; dItems[i * 6 + 5] += dMM; }
        if (items[i * 6 + 2] > 0.0f) dItems[i * 6 + 2] += dGrowSum;
        if (items[i * 6 + 3] > 0.0f) dItems[i * 6 + 3] += dShrinkSum * bClamp;
    }

    if (!d.isColumn) { dCont[0] += dInnerMain; dCont[1] += dInnerCross; }
    else { dCont[1] += dInnerMain; dCont[0] += dInnerCross; }
    dCont[2] += dGap - dInnerMain * static_cast<float>(std::max(N - 1, 0));
    dCont[3] += dPad - 2.0f * dInnerMain - 2.0f * dInnerCross;
}

Value js_tapeLayoutSolve(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.layoutSolve");
    if (args.size() < 2) {
        return ev::throwTypeError("DiffTape.layoutSolve: expects (items[N,6], container[1,4], opts?)");
    }
    brotensor::Tensor* items = requireTapeTensor(args[0], "DiffTape.layoutSolve");
    brotensor::Tensor* cont = requireTapeTensor(args[1], "DiffTape.layoutSolve");
    if (items->cols != 6 || cont->size() < 4) {
        return ev::throwRangeError("DiffTape.layoutSolve: items must be [N,6] and container needs 4 floats");
    }
    auto data = std::make_shared<LayoutOpData>();
    data->N = items->rows;
    if (args.size() >= 3 && ev::isObject(args[2])) {
        const ev::Options oP(args[2], "DiffTape.layoutSolve", {"direction", "align", "beta"});
        Value dir = oP.get("direction");
        if (ev::isString(dir) && ev::toUtf8(dir) == "column") data->isColumn = true;
        Value al = oP.get("align");
        if (ev::isString(al)) {
            std::string s = ev::toUtf8(al);
            if (s == "start") data->alignMode = 0;
            else if (s == "stretch") data->alignMode = 2;
            else data->alignMode = 1;
        }
        Value bv = oP.get("beta");
        if (ev::isNumber(bv)) data->beta = std::max(1.0f, static_cast<float>(ev::toDouble(bv)));
    }
    try {
        data->itemsSlot = st->ensureSlot(args[0], items);
        data->contSlot = st->ensureSlot(args[1], cont);
        const bool reqGrad = st->slots[data->itemsSlot].requiresGrad || st->slots[data->contSlot].requiresGrad;
        std::vector<float> boxes;
        layoutForward(*data, items->to_host_vector(), cont->to_host_vector(), boxes);
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(items->device, data->N, 4, brotensor::Dtype::FP32, outPtr);
        outPtr->copy_from_host_raw(boxes.data(), boxes.size() * sizeof(float));
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.customBackward = [data](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& itT = *s.slots[data->itemsSlot].value;
                const auto& cT = *s.slots[data->contSlot].value;
                std::vector<float> dIt, dC;
                layoutBackward(*data, itT.to_host_vector(), cT.to_host_vector(),
                               s.slots[op2.outSlot].grad.to_host_vector(), dIt, dC);
                if (s.slots[data->itemsSlot].requiresGrad) {
                    auto gT = brotensor::Tensor::from_host_on(itT.device, dIt.data(), itT.rows, itT.cols);
                    s.accumulateGrad(data->itemsSlot, gT);
                }
                if (s.slots[data->contSlot].requiresGrad) {
                    auto gT = brotensor::Tensor::from_host_on(cT.device, dC.data(), cT.rows, cT.cols);
                    s.accumulateGrad(data->contSlot, gT);
                }
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.layoutSolve: ") + ex.what());
    }
}

}  // namespace

void registerDiffTapeVectorLayoutMethods(ev::ObjectBuilder& b) {
    b.def("rasterizeVector", 3, js_tapeRasterizeVector);
    b.def("layoutSolve", 2, js_tapeLayoutSolve);
}

}  // namespace bro::bronze_host::diff_tape_detail
