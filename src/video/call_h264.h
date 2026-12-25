#pragma once
// H.264 for calls, by the system's encoder: constrained baseline, one layer,
// the parameter sets before each key picture.

#include "video/call_encoder.h"

#include <memory>

namespace bro::video {

/// Whether this machine has an encoder. The first call tries it, which takes
/// a while; any thread.
bool callSendsH264();

std::unique_ptr<CallEncoder> makeCallH264();

} // namespace bro::video
