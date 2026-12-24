#pragma once

// The Unicode Bidirectional Algorithm (UAX #9) on code points, rules P1 to L1
// for text that is one line: bidi.h is what the rest of bro uses.

#include "render/bidi_data.h"

#include <cstdint>
#include <span>
#include <vector>

namespace bro::render::bidi {

Class classOf(uint32_t codePoint);

/// What a paragraph asked to find its own direction starts as.
constexpr int kAutoLevel = -1;

/// The level of every character. `text` may hold several paragraphs, each
/// ending with its separator; `base` is 0, 1 or kAutoLevel, which each settles
/// for itself. Returns the first one's level. What rule X9 removes gets the
/// level of what comes before it.
int resolveLevels(std::span<const uint32_t> text, int base, std::vector<uint8_t>& levels);
/// The same where only the classes are known: no paired brackets.
int resolveLevels(std::span<const Class> classes, int base, std::vector<uint8_t>& levels);

} // namespace bro::render::bidi
