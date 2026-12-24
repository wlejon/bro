// The engine's fonts, lent to the title bar the platform layer draws where
// the compositor draws none (platform/title_text.h).
#include "engine/title_text_painter.h"

#include "platform/title_text.h"
#include "render/raster_renderer.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bro::engine {

namespace {

platform::TitleText paint(const std::string& text, float fontPx, int maxWidth) {
    static render::RasterRenderer renderer;
    const render::FontRef font{.family = "system-ui, sans-serif", .size = fontPx, .weight = 600};
    std::string shown = text;
    if (shown.size() > 400) {  // no bar shows as much, and each try below shapes it
        size_t end = 400;
        while ((static_cast<unsigned char>(shown[end]) & 0xC0) == 0x80) --end;
        shown.resize(end);
    }
    bool cut = false;
    render::TextMetrics m = renderer.measureText(shown, font);
    while (m.width > static_cast<float>(maxWidth)) {
        // Drop the ellipsis and one character, whole: UTF-8's continuation
        // bytes go with the byte that starts them.
        size_t end = std::exchange(cut, true) ? shown.size() - 3 : shown.size();
        while (end > 0 && (static_cast<unsigned char>(shown[end - 1]) & 0xC0) == 0x80) --end;
        if (end <= 1) return {};
        shown = shown.substr(0, end - 1) + "\xE2\x80\xA6";
        m = renderer.measureText(shown, font);
    }

    platform::TitleText out;
    out.width = static_cast<int>(std::ceil(m.width));
    out.height = static_cast<int>(std::ceil(m.ascent + m.descent));
    if (out.width <= 0 || out.height <= 0) return {};
    renderer.beginFrame(out.width, out.height);
    renderer.clear({0.0f, 0.0f, 0.0f, 0.0f});
    renderer.drawText(shown, 0.0f, std::round(m.ascent), font, {1.0f, 1.0f, 1.0f, 1.0f});
    renderer.endFrame();
    const std::vector<uint8_t> rgba = renderer.capturePixels();
    out.coverage.resize(static_cast<size_t>(out.width) * out.height);
    if (rgba.size() != out.coverage.size() * 4) return {};
    for (size_t i = 0; i < out.coverage.size(); ++i) out.coverage[i] = rgba[i * 4 + 3];
    return out;
}

}  // namespace

void installTitleTextPainter() { platform::setTitleTextPainter(&paint); }

}  // namespace bro::engine
