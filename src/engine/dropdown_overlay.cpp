#include "engine/dropdown_overlay.h"

#include "platform/keys.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>

namespace bro::engine {

namespace {

constexpr float kPadX = 6.0f, kPadY = 4.0f, kIndent = 12.0f, kBarW = 4.0f;

}  // namespace

DropdownOverlay::DropdownOverlay(float anchorX, float anchorY, float anchorW, float anchorH,
                                 float viewportW, float viewportH,
                                 std::vector<Option> options,
                                 int selectedIndex,
                                 std::string fontFamily, float fontSize,
                                 SelectCallback onSelect)
    : anchorX_(anchorX), anchorY_(anchorY), anchorW_(anchorW), anchorH_(anchorH),
      viewportW_(viewportW), viewportH_(viewportH),
      options_(std::move(options)),
      highlighted_(selectedIndex),
      fontFamily_(std::move(fontFamily)),
      fontSize_(fontSize),
      onSelect_(std::move(onSelect)) {
    for (int i = 0; i < static_cast<int>(options_.size()); ++i) {
        if (!options_[i].group.empty()) rows_.push_back({-1, i});
        rows_.push_back({i, -1});
    }
    if (highlighted_ < 0 || highlighted_ >= static_cast<int>(options_.size())) {
        highlighted_ = -1;
        highlighted_ = enabledFrom(0, 1);
    }
}

void DropdownOverlay::measure(render::Renderer* r) const {
    if (measured_) return;
    if (!r) r = measureRenderer_;
    if (!r) return;
    const render::FontRef font{fontFamily_, fontSize_, 400, false}, bold{fontFamily_, fontSize_, 700, false};
    const auto lm = render::LineMetrics::from(r->measureText("M", font));
    rowH_ = lm.lineHeight() + 2.0f * kPadY * scale_;
    ascent_ = lm.ascent;
    widest_ = 0.0f;
    for (const Option& o : options_) {
        widest_ = std::max(widest_, r->measureText(o.text, font).width + (o.grouped ? kIndent * scale_ : 0.0f));
        if (!o.group.empty()) widest_ = std::max(widest_, r->measureText(o.group, bold).width);
    }
    measured_ = true;
    reveal(rowOf(highlighted_));   // the list opens at what is chosen
}

// Below the select where all of it fits, else on the side with more room, and
// no taller than that: the rest is scrolled to.
DropdownOverlay::Rect DropdownOverlay::listRect() const {
    measure(nullptr);
    const float rows = static_cast<float>(rows_.size());
    const float below = viewportH_ - (anchorY_ + anchorH_), above = anchorY_;
    const bool up = viewportH_ > 0.0f && rows * rowH_ + 2.0f > below && above > below;
    const float room = viewportH_ > 0.0f ? std::max(up ? above : below, rowH_ + 2.0f) : 1e9f;
    const float shown = std::clamp(std::floor((room - 2.0f) / rowH_), 1.0f, std::max(rows, 1.0f));
    const float h = shown * rowH_ + 2.0f;
    const float bar = shown < rows ? kBarW * scale_ : 0.0f;
    float w = std::max(anchorW_, std::ceil(widest_ + 2.0f * kPadX * scale_ + bar) + 2.0f);
    float x = anchorX_;
    if (viewportW_ > 0.0f && w > anchorW_ && x + w > viewportW_) {
        w = std::max(anchorW_, std::min(w, viewportW_));
        x = std::min(x, std::max(0.0f, viewportW_ - w));
    }
    return {x, up ? anchorY_ - h : anchorY_ + anchorH_, w, h};
}

int DropdownOverlay::visibleRows() const {
    return std::max(1, static_cast<int>(std::lround((listRect().h - 2.0f) / rowH_)));
}

int DropdownOverlay::rowOf(int option) const {
    for (int r = 0; r < static_cast<int>(rows_.size()); ++r)
        if (rows_[r].option == option) return r;
    return 0;
}

int DropdownOverlay::indexAt(float x, float y) const {
    if (rows_.empty()) return -1;
    const Rect at = listRect();
    if (x < at.x || x >= at.x + at.w || y < at.y + 1.0f || y >= at.y + at.h - 1.0f) return -1;
    const int row = top_ + static_cast<int>((y - at.y - 1.0f) / rowH_);
    return row < static_cast<int>(rows_.size()) ? rows_[row].option : -1;
}

int DropdownOverlay::enabledFrom(int from, int step) const {
    for (int i = from; i >= 0 && i < static_cast<int>(options_.size()); i += step)
        if (!options_[i].disabled) return i;
    return highlighted_;
}

void DropdownOverlay::reveal(int row) const {
    const int shown = visibleRows();
    // A group's first option brings its heading along.
    const int first = row > 0 && rows_[row - 1].option < 0 && shown > 1 ? row - 1 : row;
    if (first < top_) top_ = first;
    if (row >= top_ + shown) top_ = row - shown + 1;
    top_ = std::clamp(top_, 0, std::max(0, static_cast<int>(rows_.size()) - shown));
}

void DropdownOverlay::highlight(int option) {
    if (option < 0 || option >= static_cast<int>(options_.size())) return;
    highlighted_ = option;
    reveal(rowOf(option));
}

void DropdownOverlay::choose(int option) {
    if (option < 0 || option >= static_cast<int>(options_.size())) return;
    requestDismiss();
    if (onSelect_ && !options_[option].disabled) onSelect_(option);
}

// The bounds hold the select too, so that a press on it closes the list rather
// than opening it again.
void DropdownOverlay::getBounds(float& x, float& y, float& w, float& h) const {
    const Rect at = listRect();
    x = std::min(at.x, anchorX_);
    y = std::min(at.y, anchorY_);
    w = std::max(at.x + at.w, anchorX_ + anchorW_) - x;
    h = std::max(at.y + at.h, anchorY_ + anchorH_) - y;
}

void DropdownOverlay::draw(render::Renderer* r) {
    if (!r || rows_.empty()) return;
    measure(r);
    const render::FontRef font{fontFamily_, fontSize_, 400, false}, bold{fontFamily_, fontSize_, 700, false};
    const ListPalette& p = palette_;
    const Rect at = listRect();
    const int shown = visibleRows(), count = static_cast<int>(rows_.size());
    const bool scrolls = shown < count;
    const float bar = scrolls ? kBarW * scale_ : 0.0f, rowW = at.w - 2.0f - bar;

    r->fillRect(at.x, at.y, at.w, at.h, p.background);
    r->drawRect(at.x, at.y, at.w, at.h, p.border);
    r->save();
    r->setClip(at.x + 1.0f, at.y + 1.0f, rowW, at.h - 2.0f);
    for (int i = 0; i < shown && top_ + i < count; ++i) {
        const Row& row = rows_[top_ + i];
        const float y = at.y + 1.0f + static_cast<float>(i) * rowH_, base = y + kPadY * scale_ + ascent_;
        const float x = at.x + kPadX * scale_;
        if (row.option < 0) {
            r->drawText(options_[row.heading].group, x, base, bold, p.text);
            continue;
        }
        const Option& o = options_[row.option];
        const bool on = row.option == highlighted_;
        if (on) r->fillRect(at.x + 1.0f, y, rowW, rowH_, p.highlight);
        const bromath::Color color = on ? p.highlightText : p.text;
        r->drawText(o.text, x + (o.grouped ? kIndent * scale_ : 0.0f), base, font, o.disabled ? faded(color, 0.45f) : color);
    }
    r->restore();
    if (scrolls) {
        const float track = at.h - 2.0f;
        const float thumb = std::max(12.0f, track * static_cast<float>(shown) / static_cast<float>(count));
        const float down = (track - thumb) * static_cast<float>(top_) / static_cast<float>(count - shown);
        r->fillRect(at.x + at.w - 1.0f - bar, at.y + 1.0f + down, bar, thumb, faded(p.text, 0.4f));
    }
}

bool DropdownOverlay::onMouseDown(float x, float y, int /*button*/) {
    const Rect at = listRect();
    const bool inList = x >= at.x && x < at.x + at.w && y >= at.y && y < at.y + at.h;
    if (!inList) {   // the select itself, or beside it
        requestDismiss();
        return true;
    }
    // A heading and an option that cannot be chosen leave the list open.
    const int option = indexAt(x, y);
    if (option >= 0 && !options_[option].disabled) choose(option);
    return true;
}

bool DropdownOverlay::onMouseMove(float x, float y) {
    const int option = indexAt(x, y);
    if (option < 0 || option == highlighted_ || options_[option].disabled) return false;
    highlighted_ = option;
    return true;
}

bool DropdownOverlay::onWheel(float x, float y, float /*dx*/, float dy) {
    if (dy == 0.0f) return true;
    const int by = std::max(1, static_cast<int>(std::lround(std::abs(dy) * 3.0f)));
    top_ = std::clamp(top_ + (dy > 0.0f ? -by : by), 0, std::max(0, static_cast<int>(rows_.size()) - visibleRows()));
    onMouseMove(x, y);
    return true;
}

// Letters typed one after another find the option that begins with them; one
// letter again and again goes through those that begin with it.
bool DropdownOverlay::typed(int keycode) {
    const auto now = std::chrono::steady_clock::now();
    if (now - typedAt_ > std::chrono::seconds(1)) typed_.clear();
    if (keycode == platform::kc::Space && typed_.empty()) return false;
    typedAt_ = now;
    const std::string letter = util::toLower(std::string(1, static_cast<char>(keycode)));
    if (typed_ != letter) typed_ += letter;
    const int count = static_cast<int>(options_.size());
    const int from = std::max(0, highlighted_) + (typed_.size() == 1 ? 1 : 0);
    for (int i = 0; i < count; ++i) {
        const int at = (from + i) % count;
        if (options_[at].disabled || !util::toLower(options_[at].text).starts_with(typed_)) continue;
        highlight(at);
        break;
    }
    return true;
}

bool DropdownOverlay::onKeyDown(int keycode, int mod) {
    namespace kc = platform::kc;
    if (options_.empty()) return false;
    const int last = static_cast<int>(options_.size()) - 1, page = std::max(1, visibleRows() - 1);
    switch (keycode) {
        case kc::Down: highlight(enabledFrom(highlighted_ + 1, 1)); return true;
        case kc::Up: highlight(enabledFrom(highlighted_ - 1, -1)); return true;
        case kc::Home: highlight(enabledFrom(0, 1)); return true;
        case kc::End: highlight(enabledFrom(last, -1)); return true;
        case kc::PageDown: highlight(enabledFrom(std::min(last, highlighted_ + page), -1)); return true;
        case kc::PageUp: highlight(enabledFrom(std::max(0, highlighted_ - page), 1)); return true;
        case kc::Return:
        case kc::KpEnter:
            requestDismiss();
            choose(highlighted_);
            return true;
        case kc::Tab:
            requestDismiss();
            return false;   // and the focus goes on
        default: break;
    }
    if (platform::hasPrimaryMod(mod) || (mod & platform::kmod::Alt) != 0 || keycode < ' ' || keycode > '~') return false;
    if (!typed(keycode)) choose(highlighted_);   // Space
    return true;
}

} // namespace bro::engine
