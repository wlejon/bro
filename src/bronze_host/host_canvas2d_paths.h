#pragma once

#include "bronze_host/host_canvas2d.h"
#include "bronze_host/host_builder.h"
#include <include/core/SkRRect.h>
#include <string>

namespace bro::bronze_host {

bool parseRoundRectRadii(Value v, SkVector radii[4], std::string& err);
void installCanvas2DPaths(ev::ClassBinding<HostCanvas2DCell>& cls);

}  // namespace bro::bronze_host
