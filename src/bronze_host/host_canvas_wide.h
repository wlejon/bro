#pragma once

// A 2D context's pixels as floats: an ImageData's of either pixelFormat, and a
// canvas in a file that says what space it is in.

#include "bronze_host/host_canvas2d_settings.h"
#include "gfx/paint.h"

#include <memory>
#include <string>
#include <vector>

namespace bro::canvas { class CanvasScene; }
namespace bro::render { struct DecodedImage; }

namespace bro::bronze_host {

static_assert(static_cast<int>(CanvasColorSpace::DisplayP3) == static_cast<int>(gfx::Space::DisplayP3) &&
              static_cast<int>(CanvasColorSpace::SrgbLinear) == static_cast<int>(gfx::Space::SrgbLinear) &&
              static_cast<int>(CanvasColorSpace::DisplayP3Linear) == static_cast<int>(gfx::Space::DisplayP3Linear));
inline gfx::Space spaceOf(CanvasColorSpace s) { return static_cast<gfx::Space>(s); }
inline gfx::PixelFormat formatOf(const Canvas2DSettings& s) { return {spaceOf(s.colorSpace), s.float16}; }

/// An ImageData of `rgba` (width x height, not multiplied by alpha, in
/// `space`; null: transparent) with a Float16Array, or a Uint8ClampedArray.
bronze::Value makeImageDataOf(int width, int height, const float* rgba, CanvasColorSpace space, bool float16);

/// The numbers of a typed array of bytes (0..255 as 0..1) or half floats, the
/// first width * height * 4 of them. False for any other, or for fewer.
bool imageDataFloats(bronze::Value data, int width, int height, std::vector<float>& rgba);

/// The canvas as a PNG in its own space: 16 bits where the canvas has them, and
/// with what is brighter than white where its toneMapping is extended.
bool encodeCanvasPng(canvas::CanvasScene& scene, std::vector<uint8_t>& bytes);
/// Whether toBlob, toDataURL and convertToBlob take that for `type`: of a
/// canvas in another format than 8 bits of sRGB, all but JPEG, WebP and AVIF.
bool wantsCanvasPng(const canvas::CanvasScene* scene, const std::string& type);

/// `px` with `deep`, the same picture in another format, beside its bytes.
/// Without `deep`, or where the sizes are not the same, `px` itself.
std::shared_ptr<const render::DecodedImage> withDeep(std::shared_ptr<const render::DecodedImage> px, gfx::ImageRef deep);
/// The canvas as it is now in its own format; null for 8 bits of sRGB, and for null.
gfx::ImageRef deepSnapshot(canvas::CanvasScene* scene);

}  // namespace bro::bronze_host
