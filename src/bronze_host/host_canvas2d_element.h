#pragma once

// The 2D context's drawElementImage: an element of the page, drawn on the canvas.

#include "bronze_host/host_canvas2d.h"

namespace bro::bronze_host {

void installCanvas2DElement(bronze::embed::ClassBinding<HostCanvas2DCell>& cls);

}  // namespace bro::bronze_host
