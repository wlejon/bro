#pragma once
// The text of a title bar bro draws itself (Wayland, where the compositor
// draws none). The platform layer has no fonts: the engine lends it its own.

#include <cstdint>
#include <string>
#include <vector>

namespace bro::platform {

/// A line of text as coverage, 0..255 a pixel, `width` a row.
struct TitleText {
    int width = 0, height = 0;
    std::vector<uint8_t> coverage;
};

/// `text` at `fontPx`, cut short with an ellipsis to fit `maxWidth` pixels.
/// Called on the main thread.
using TitleTextPainter = TitleText (*)(const std::string& text, float fontPx, int maxWidth);

/// Without one a title bar shows its buttons alone.
void setTitleTextPainter(TitleTextPainter painter);
TitleText paintTitleText(const std::string& text, float fontPx, int maxWidth);

}  // namespace bro::platform
