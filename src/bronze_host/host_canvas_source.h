#pragma once

// A canvas another context draws from (drawImage, createPattern,
// createImageBitmap) whose picture is not its 2D bitmap: WebGL's, WebGPU's or
// a 3D scene's. Such an element may have a 2D scene as well, which is what
// lies over its picture, so these are asked first.

#include "gfx/paint.h"

#include <cstdint>
#include <vector>

namespace bro::dom { class Element; }

namespace bro::bronze_host {

// Whether `el`'s picture is one of those.
bool isGpuCanvas(const dom::Element* el);

// Its picture now, read back from the GPU; null when there is none. A scene's
// is the last frame drawn of it (one is drawn if there is none yet).
gfx::ImageRef gpuCanvasPicture(dom::Element* el);

// A scene canvas's pixels: RGBA8, alpha not multiplied in, top-down.
bool readSceneCanvas(dom::Element* el, std::vector<uint8_t>& rgba, int& width, int& height);

}  // namespace bro::bronze_host
