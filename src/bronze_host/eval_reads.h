#pragma once

#include "embed/embed.h"

#include <optional>
#include <string_view>

namespace bro::bronze_host {

/// The value of eval() text that only reads: a literal, a global, a path of
/// members from one (`paras[0].firstChild`, `Node.TEXT_NODE`), or an array
/// literal of these. A compile costs milliseconds and such text comes by the
/// thousand, so it is read directly. nullopt when the text is anything else,
/// or starts at a name that is no global: nothing has been run then, and the
/// caller compiles it. Throws into JS what the reads throw.
std::optional<bronze::Value> evalReads(std::string_view code);

}  // namespace bro::bronze_host
