#pragma once

#include <string>
#include <string_view>

#include "bronze_host/host_class.h"

namespace bro::bronze_host {

Value makeBroMediaValue();

// Whether broaudio decodes `type` (MIME type with optional codecs=, or file
// extension). Returns "", "maybe", or "probably".
std::string mediaAudioDecodeSupport(std::string_view type);

}  // namespace bro::bronze_host
