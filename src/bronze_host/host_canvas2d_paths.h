#pragma once

#include "bronze_host/host_canvas2d.h"
#include "bronze_host/host_builder.h"
#include "gfx/geometry.h"
#include <string>

namespace bro::bronze_host {

bool parseRoundRectRadii(Value v, gfx::Point (&radii)[4], std::string& err);
void installCanvas2DPaths(ev::ClassBinding<HostCanvas2DCell>& cls);

}  // namespace bro::bronze_host
