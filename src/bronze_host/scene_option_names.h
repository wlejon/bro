#pragma once

#include <string_view>

namespace bro::bronze_host {

/// Whether a mesh takes an option of this name for how its surface is drawn
/// (native_scene_option_names.cpp).
bool isSurfaceOptionName(std::string_view name);

}  // namespace bro::bronze_host
