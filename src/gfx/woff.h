#pragma once

// Web fonts: WOFF and WOFF2 files, which are TrueType and OpenType fonts (and
// WOFF2 collections of them) packed for the network.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace bro::gfx {

/// Whether these bytes begin as a WOFF or WOFF2 file does.
bool isWoff(std::span<const uint8_t> file);

/// The font inside one, as the system's font code reads it. Empty, with the
/// reason in `error`, for a file that is damaged.
std::vector<uint8_t> unpackWoff(std::span<const uint8_t> file, std::string& error);

/// A TrueType or OpenType font as a WOFF2 file, its outlines and side bearings
/// transformed where that loses nothing. `quality` is Brotli's, 0 to 11. Empty,
/// with the reason, for what is not one font.
std::vector<uint8_t> packWoff2(std::span<const uint8_t> font, int quality, std::string& error);

} // namespace bro::gfx
