#pragma once

#include "eye/eye_types.h"

namespace bro::eye {

/// Deterministic visual & perceptual analysis of an RGBA8 image.
EyeMeasurement measureImage(EyeImageView img, const EyeMeasureOptions& opts = {});

struct EyeComposeResult;

/// Deterministic comparison between a candidate image `a` and reference `b`.
EyeComparison compareImages(EyeImageView a, EyeImageView b, const EyeCompareOptions& opts = {});

/// Same comparison, reusing precomputed measurement/composition results (used by
/// CMA-ES fitting to avoid re-measuring the fixed reference on every candidate).
EyeComparison compareImagesPrecomputed(EyeImageView a, EyeImageView b, const EyeCompareOptions& opts,
                                       const EyeMeasurement* preMa,
                                       const EyeMeasurement* preMb,
                                       const EyeComposeResult* preCb);

/// Computes the centered 2D log-power FFT spectrum (size x size floats in 0..1)
/// used by the tiling detector and visualizer.
void computeFftPowerMap(EyeImageView img, int fftSize, std::vector<float>& outLogNorm, EyeTiling* outTiling = nullptr);

/// Resamples an RGBA8 image bilinearly to dstW x dstH.
EyeImage resampleRgba(EyeImageView src, int dstW, int dstH);

}  // namespace bro::eye
