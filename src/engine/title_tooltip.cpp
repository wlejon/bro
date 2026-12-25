#include "engine/title_tooltip.h"

#include <algorithm>
#include <cmath>

namespace bro::engine {

namespace {

constexpr float kFontSize = 12.0f;
constexpr float kPadX = 7.0f, kPadY = 4.0f;
constexpr float kMaxTextW = 380.0f;
constexpr float kOffsetX = 12.0f, kOffsetY = 20.0f;  // from the pointer, past its arrow

// The title's lines: its own line breaks, then words wrapped to kMaxTextW.
std::vector<std::string> wrapLines(render::Renderer* r, const std::string& text, const render::FontRef& font) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= text.size()) {
        size_t nl = text.find('\n', start);
        std::string para = text.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        std::string line;
        size_t i = 0;
        while (i < para.size()) {
            size_t sp = para.find(' ', i);
            std::string word = para.substr(i, sp == std::string::npos ? std::string::npos : sp - i);
            std::string tryLine = line.empty() ? word : line + " " + word;
            if (!line.empty() && r->measureText(tryLine, font).width > kMaxTextW) {
                out.push_back(line);
                line = word;
            } else {
                line = tryLine;
            }
            if (sp == std::string::npos) break;
            i = sp + 1;
        }
        out.push_back(line);
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return out;
}

}  // namespace

bool TitleTooltip::update(const std::string& title, uint32_t owner, float x, float y, double nowMs) {
    const bool pressed = pressed_;
    pressed_ = false;
    if (title.empty() || owner != owner_ || title != text_) {
        // Another element (or none, or its title changed): start over.
        const bool was = shown_;
        text_ = title;
        owner_ = title.empty() ? 0 : owner;
        since_ = nowMs;
        shown_ = false;
        suppressed_ = pressed && !title.empty();
        x_ = x;
        y_ = y;
        return was;
    }
    suppressed_ = suppressed_ || pressed;
    if (shown_ || suppressed_) return false;
    // It shows where the pointer is once the delay is up.
    x_ = x;
    y_ = y;
    if (nowMs - since_ < kDelayMs) return false;
    shown_ = true;
    return true;
}

bool TitleTooltip::dismiss() {
    const bool was = shown_;
    shown_ = false;
    suppressed_ = !text_.empty();
    return was;
}

bool TitleTooltip::press() {
    pressed_ = true;
    return dismiss();
}

void TitleTooltip::draw(render::Renderer* r, float viewW, float viewH) const {
    if (!r || !shown_ || text_.empty()) return;
    const render::FontRef font{"system-ui", kFontSize, 400, false};
    const auto lines = wrapLines(r, text_, font);
    auto lm = render::LineMetrics::from(r->measureText("M", font));
    const float lineH = lm.lineHeight();
    float textW = 0.0f;
    for (const auto& l : lines) textW = std::max(textW, r->measureText(l, font).width);
    const float w = std::ceil(textW) + 2 * kPadX;
    const float h = lineH * static_cast<float>(lines.size()) + 2 * kPadY;
    // Below and right of the pointer; above it where it would run off the
    // bottom, and held inside the view's sides.
    float x = x_ + kOffsetX, y = y_ + kOffsetY;
    if (y + h > viewH - 2.0f) y = y_ - h - 6.0f;
    x = std::clamp(x, 2.0f, std::max(2.0f, viewW - w - 2.0f));
    y = std::max(2.0f, y);
    r->save();
    r->resetClip();
    r->fillRoundRect(x, y, w, h, 4.0f, 4.0f, bromath::cfromColor8({24, 27, 32, 245}));
    r->drawRoundRect(x + 0.5f, y + 0.5f, w - 1.0f, h - 1.0f, 4.0f, 4.0f, bromath::cfromColor8({92, 100, 112, 255}));
    const auto ink = bromath::cfromColor8({232, 236, 241, 255});
    for (size_t i = 0; i < lines.size(); ++i)
        r->drawText(lines[i], x + kPadX, y + kPadY + lm.ascent + lineH * static_cast<float>(i), font, ink);
    r->restore();
}

}  // namespace bro::engine
