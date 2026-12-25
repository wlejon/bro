#pragma once

// The 2D context's pixels as numbers: getImageData, createImageData and
// putImageData; and getContextAttributes, whose colour space they go by.

#include "bronze_host/host_canvas2d.h"

namespace bro::bronze_host {

void installCanvas2DPixels(bronze::embed::ClassBinding<HostCanvas2DCell>& cls);

}  // namespace bro::bronze_host
