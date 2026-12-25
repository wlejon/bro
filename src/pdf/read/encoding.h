#pragma once

// Which character a byte or a glyph's name stands for.

#include <string>
#include <string_view>

namespace bro::pdf::read {

enum class Encoding { Standard, WinAnsi, MacRoman, MacExpert, Symbol, Dingbats };

/// The character of a code, or 0.
char32_t encodedChar(Encoding e, int code);
/// The byte of MacRoman that is `c`, or -1.
int macRomanCode(char32_t c);

/// What a glyph's name says: the Adobe Glyph List's names, "uni0041", "u1F600",
/// "f_i", "A.alt". Empty when it says nothing.
std::u32string charsOfName(std::string_view name);
/// The usual name of a character's glyph, or "".
std::string_view nameOfChar(char32_t c);

} // namespace bro::pdf::read
