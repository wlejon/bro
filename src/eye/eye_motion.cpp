#include "eye/eye_motion.h"
#include "eye/eye_color.h"
#include "eye/eye_draw_internal.h"
#include "eye/eye_measure.h"
#include "eye/eye_motion_visual.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <vector>

namespace bro::eye {
namespace {

std::vector<EyeImage> normalizeFrames(const std::vector<EyeImageView>& frames, int& outW, int& outH,
                                      std::vector<size_t>& outOrigIndices) {
    outW = 0;
    outH = 0;
    outOrigIndices.clear();
    for (const auto& f : frames) {
        if (f.valid()) {
            outW = f.width;
            outH = f.height;
            break;
        }
    }
    if (outW <= 0 || outH <= 0) return {};
    const int longSide = std::max(outW, outH);
    if (longSide > 320) {
        const double s = 320.0 / longSide;
        outW = std::max(16, static_cast<int>(std::lround(outW * s)));
        outH = std::max(16, static_cast<int>(std::lround(outH * s)));
    }
    std::vector<EyeImage> scaled;
    scaled.reserve(frames.size());
    outOrigIndices.reserve(frames.size());
    for (size_t i = 0; i < frames.size(); ++i) {
        if (!frames[i].valid()) continue;
        scaled.push_back(resampleRgba(frames[i], outW, outH));
        outOrigIndices.push_back(i);
    }
    return scaled;
}

double frameMeanLuma(const EyeImage& img) {
    const size_t n = static_cast<size_t>(img.width) * img.height;
    if (n == 0) return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* p = &img.rgba[i * 4];
        sum += color::srgbToOklab(p[0], p[1], p[2]).L;
    }
    return sum / n;
}

// Compute full-resolution 16x16 tile-grid luminance reversal flicker BEFORE
// downsampling to 320 px so small localized flickering surfaces (e.g. specular
// aliasing, shadow acne, blinking decals) are never averaged away.
void computeFullResTileFlicker(const std::vector<EyeImageView>& frames,
                               const std::vector<size_t>& origIndices,
                               EyeMotionResult& res) {
    if (origIndices.size() < 3) return;
    const int fw = frames[origIndices[0]].width;
    const int fh = frames[origIndices[0]].height;
    if (fw <= 0 || fh <= 0) return;

    constexpr int kTile = 16;
    const int cols = std::max(1, (fw + kTile - 1) / kTile);
    const int rows = std::max(1, (fh + kTile - 1) / kTile);
    const size_t numTiles = static_cast<size_t>(cols) * rows;
    const size_t nf = origIndices.size();

    std::vector<float> tileLuma(nf * numTiles, 0.0f);
    for (size_t k = 0; k < nf; ++k) {
        const EyeImageView& v = frames[origIndices[k]];
        if (!v.valid() || v.width != fw || v.height != fh) return;
        for (int ty = 0; ty < rows; ++ty) {
            const int y0 = ty * kTile;
            const int y1 = std::min(fh, y0 + kTile);
            for (int tx = 0; tx < cols; ++tx) {
                const int x0 = tx * kTile;
                const int x1 = std::min(fw, x0 + kTile);
                double sumL = 0.0;
                int cnt = 0;
                for (int y = y0; y < y1; ++y) {
                    const uint8_t* rowPtr = v.rgba + static_cast<size_t>(y) * v.effectiveStride();
                    for (int x = x0; x < x1; ++x) {
                        const uint8_t* p = rowPtr + static_cast<size_t>(x) * 4;
                        sumL += color::srgbToOklab(p[0], p[1], p[2]).L;
                        ++cnt;
                    }
                }
                const size_t ti = static_cast<size_t>(ty) * cols + tx;
                tileLuma[k * numTiles + ti] = cnt > 0 ? static_cast<float>(sumL / cnt) : 0.0f;
            }
        }
    }

    const size_t nSteps = nf - 1;
    std::vector<double> scores(numTiles, 0.0);
    double maxScore = 0.0;
    size_t worstTile = 0;
    int hotCount = 0;
    for (size_t ti = 0; ti < numTiles; ++ti) {
        double revSum = 0.0;
        for (size_t k = 1; k < nSteps; ++k) {
            const double d0 = static_cast<double>(tileLuma[k * numTiles + ti]) -
                              static_cast<double>(tileLuma[(k - 1) * numTiles + ti]);
            const double d1 = static_cast<double>(tileLuma[(k + 1) * numTiles + ti]) -
                              static_cast<double>(tileLuma[k * numTiles + ti]);
            if (d0 * d1 < 0.0) revSum += std::sqrt(std::abs(d0 * d1));
        }
        const double sc = std::clamp((revSum / static_cast<double>(nSteps - 1)) * 18.0, 0.0, 1.0);
        scores[ti] = sc;
        if (sc > 0.25) ++hotCount;
        if (sc > maxScore) {
            maxScore = sc;
            worstTile = ti;
        }
    }

    res.tileFlickerMax = maxScore;
    res.hotTileCount = hotCount;
    if (!scores.empty()) {
        const size_t p95Idx = static_cast<size_t>(0.95 * (scores.size() - 1));
        std::nth_element(scores.begin(), scores.begin() + p95Idx, scores.end());
        res.tileFlickerP95 = scores[p95Idx];
    }
    if (maxScore > 0.0) {
        const int tx = static_cast<int>(worstTile % static_cast<size_t>(cols));
        const int ty = static_cast<int>(worstTile / static_cast<size_t>(cols));
        const int x0 = tx * kTile;
        const int y0 = ty * kTile;
        res.worstTileRect = {
            static_cast<double>(x0),
            static_cast<double>(y0),
            static_cast<double>(std::min(kTile, fw - x0)),
            static_cast<double>(std::min(kTile, fh - y0)),
        };
    }
}

}  // namespace

EyeMotionResult analyzeMotion(const std::vector<EyeImageView>& frames, const EyeMotionOptions& opts) {
    EyeMotionResult res;
    if (frames.size() < 2 || !frames[0].valid()) return res;

    int w = 0, h = 0;
    std::vector<size_t> origIndices;
    std::vector<EyeImage> work = normalizeFrames(frames, w, h, origIndices);
    if (work.size() < 2) return res;

    computeFullResTileFlicker(frames, origIndices, res);

    res.width = frames[0].width;
    res.height = frames[0].height;
    res.frameCount = static_cast<int>(work.size());

    const size_t pxCount = static_cast<size_t>(w) * h;
    std::vector<double> maxDeltaMap(pxCount, 0.0);
    std::vector<uint8_t> touchedMask(pxCount, 0);

    std::vector<double> lumaMeans(work.size(), 0.0);
    res.lumaMin = 1.0;
    res.lumaMax = 0.0;
    for (size_t k = 0; k < work.size(); ++k) {
        lumaMeans[k] = frameMeanLuma(work[k]);
        res.lumaMin = std::min(res.lumaMin, lumaMeans[k]);
        res.lumaMax = std::max(res.lumaMax, lumaMeans[k]);
    }
    res.lumaRange = std::max(0.0, res.lumaMax - res.lumaMin);

    std::vector<double> stepDes;
    stepDes.reserve(work.size() - 1);

    int minBx = w, minBy = h, maxBx = -1, maxBy = -1;
    double sumDeMean = 0.0;

    for (size_t k = 0; k + 1 < work.size(); ++k) {
        const EyeImage& a = work[k];
        const EyeImage& b = work[k + 1];

        EyeMotionStep step;
        step.fromIndex = static_cast<int>(k);
        step.toIndex = static_cast<int>(k + 1);
        step.lumaDiff = lumaMeans[k + 1] - lumaMeans[k];

        std::vector<double> des(pxCount);
        double deSum = 0.0;
        double wSum = 0.0, wxSum = 0.0, wySum = 0.0;
        size_t changed = 0;

        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = static_cast<size_t>(y) * w + x;
                const uint8_t* pa = &a.rgba[i * 4];
                const uint8_t* pb = &b.rgba[i * 4];
                const double de = color::oklabDeltaE(
                    color::srgbToOklab(pa[0], pa[1], pa[2]),
                    color::srgbToOklab(pb[0], pb[1], pb[2]));
                des[i] = de;
                deSum += de;
                maxDeltaMap[i] = std::max(maxDeltaMap[i], de);
                if (de >= opts.threshold) {
                    ++changed;
                    touchedMask[i] = 1;
                    minBx = std::min(minBx, x);
                    minBy = std::min(minBy, y);
                    maxBx = std::max(maxBx, x);
                    maxBy = std::max(maxBy, y);
                    const double wt = de - opts.threshold + 1.0;
                    wSum += wt;
                    wxSum += wt * (x + 0.5) / w;
                    wySum += wt * (y + 0.5) / h;
                }
            }
        }

        step.deltaEMean = deSum / std::max<size_t>(1, pxCount);
        step.changedRatio = static_cast<double>(changed) / std::max<size_t>(1, pxCount);
        if (wSum > 0.0) {
            step.centroidX = wxSum / wSum;
            step.centroidY = wySum / wSum;
        }
        if (!des.empty()) {
            const size_t p95Idx = static_cast<size_t>(0.95 * (des.size() - 1));
            std::nth_element(des.begin(), des.begin() + p95Idx, des.end());
            step.deltaEP95 = des[p95Idx];
        }

        const int thresh = std::isfinite(opts.threshold) ? static_cast<int>(std::lround(opts.threshold)) : 5;
        const EyeComparison cmp = compareImages(a.view(), b.view(), {4, 4, thresh});
        step.ssim = cmp.ssim;
        step.staticStep = (step.changedRatio < 0.001 && step.deltaEMean < 0.15);
        if (step.staticStep) ++res.staticPairCount;

        stepDes.push_back(step.deltaEMean);
        sumDeMean += step.deltaEMean;
        res.steps.push_back(step);
    }

    const size_t nSteps = res.steps.size();
    res.meanDeltaE = sumDeMean / std::max<size_t>(1, nSteps);

    double var = 0.0;
    for (double d : stepDes) {
        const double diff = d - res.meanDeltaE;
        var += diff * diff;
    }
    res.deltaEStd = std::sqrt(var / std::max<size_t>(1, nSteps));

    if (res.meanDeltaE > 0.05) {
        const double cv = res.deltaEStd / res.meanDeltaE;
        res.smoothness = 1.0 / (1.0 + cv);
    }

    std::vector<double> sortedDe = stepDes;
    std::sort(sortedDe.begin(), sortedDe.end());
    const double medianDe = sortedDe[sortedDe.size() / 2];

    for (auto& st : res.steps) {
        if (medianDe > 0.35) {
            if (st.deltaEMean < medianDe * 0.35) {
                st.stutter = true;
                ++res.stutterCount;
            } else if (st.deltaEMean > medianDe * 2.5) {
                st.pop = true;
                ++res.popCount;
            }
        }
    }

    // Timestamps / frame pacing hiccup analysis
    const bool hasTimestamps = (opts.timestampsMs.size() == frames.size());
    std::vector<double> dts;
    if (hasTimestamps && nSteps > 0) {
        dts.reserve(nSteps);
        double dtSum = 0.0;
        for (size_t k = 0; k < nSteps; ++k) {
            const double dt = std::max(0.0, opts.timestampsMs[origIndices[k + 1]] - opts.timestampsMs[origIndices[k]]);
            res.steps[k].dtMs = dt;
            dts.push_back(dt);
            dtSum += dt;
        }
        std::vector<double> sortedDt = dts;
        std::sort(sortedDt.begin(), sortedDt.end());
        res.dtMedianMs = sortedDt[sortedDt.size() / 2];
        res.dtP95Ms = sortedDt[static_cast<size_t>(0.95 * (sortedDt.size() - 1))];
        res.dtMaxMs = sortedDt.back();
        const double meanDt = dtSum / static_cast<double>(nSteps);
        if (meanDt > 1e-4) res.fpsMean = 1000.0 / meanDt;
        const double hiccupThresh = std::max(res.dtMedianMs * 1.75, res.dtMedianMs + 12.0);
        for (auto& st : res.steps) {
            if (res.dtMedianMs > 0.0 && st.dtMs > hiccupThresh) {
                st.hiccup = true;
                ++res.hiccupCount;
            }
        }
    }

    // Reversal energy across frame luma deltas captures exposure/SSR flicker.
    if (nSteps >= 2) {
        double revSum = 0.0;
        for (size_t k = 1; k < nSteps; ++k) {
            const double d0 = res.steps[k - 1].lumaDiff;
            const double d1 = res.steps[k].lumaDiff;
            if (d0 * d1 < 0.0) revSum += std::sqrt(std::abs(d0 * d1));
        }
        res.flickerScore = std::clamp((revSum / (nSteps - 1)) * 18.0, 0.0, 1.0);
    }

    size_t touchedCount = 0;
    for (uint8_t t : touchedMask) if (t) ++touchedCount;
    res.motionCoverage = static_cast<double>(touchedCount) / std::max<size_t>(1, pxCount);
    if (maxBx >= minBx && maxBy >= minBy) {
        const double sx = static_cast<double>(res.width) / w;
        const double sy = static_cast<double>(res.height) / h;
        res.motionBounds = {
            minBx * sx,
            minBy * sy,
            (maxBx - minBx + 1) * sx,
            (maxBy - minBy + 1) * sy,
        };
    }

    if (opts.buildVisual || !opts.path.empty()) {
        buildMotionVisual(frames, work, maxDeltaMap, w, h, minBx, minBy, maxBx, maxBy, opts, res);
    }

    return res;
}

}  // namespace bro::eye
