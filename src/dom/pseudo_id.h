#pragma once

#include <cstdint>

namespace bro::dom {

// What of an element is animated: itself, or its ::before or ::after.
enum class PseudoId : uint8_t { None, Before, After };
inline const char* pseudoName(PseudoId p) { return p == PseudoId::Before ? "::before" : p == PseudoId::After ? "::after" : ""; }

} // namespace bro::dom
