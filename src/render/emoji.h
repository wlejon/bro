#pragma once

// Which characters are shown as emoji, and the marks that say otherwise.

#include <cstdint>

namespace bro::render {

inline constexpr int32_t kTextSelector = 0xFE0E, kEmojiSelector = 0xFE0F;
inline constexpr int32_t kZeroWidthJoiner = 0x200D;

/// Unicode's Emoji_Presentation: an emoji unless the text says otherwise.
bool isEmojiByDefault(int32_t c);

/// Emoji_Modifier: a skin tone, for the character before it.
constexpr bool isEmojiModifier(int32_t c) { return c >= 0x1F3FB && c <= 0x1F3FF; }

} // namespace bro::render
