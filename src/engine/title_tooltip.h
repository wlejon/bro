#pragma once
// The tooltip an element's `title` shows, as browsers draw it: once the
// pointer has rested over the element for kDelayMs, a small box by the
// pointer with the title's text (one line per `\n`). It goes when the pointer
// leaves the element; a press, a key or a wheel hides it until the pointer
// reaches another element with a title. The engine feeds it the title under
// the pointer each frame (Engine::tickTitleTooltip) and draws it over the app
// document, above its overlays; this class holds only its timing and look.

#include "render/renderer.h"

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace bro::engine {

class TitleTooltip {
public:
    static constexpr double kDelayMs = 500.0;

    /// Each frame: the title under the pointer ("" for none), its element's
    /// id (another id is another tooltip), the pointer in app content space,
    /// and the time (ms). True when what it shows changed (a redraw).
    bool update(const std::string& title, uint32_t owner, float x, float y, double nowMs);

    /// A key or wheel: hidden, and kept hidden over the same element. True if
    /// it was showing.
    bool dismiss();

    /// A press, and each frame it is held: hidden, and kept hidden over the
    /// element the pointer is on once it is let go, which the engine may not
    /// have named yet. True if it was showing.
    bool press();

    /// Ms until a pending tooltip shows (an idle loop's wait), else infinity.
    double msUntilShow(double nowMs) const {
        if (shown_ || suppressed_ || text_.empty()) return std::numeric_limits<double>::infinity();
        return since_ + kDelayMs - nowMs;
    }

    bool visible() const { return shown_; }
    const std::string& text() const { return text_; }

    /// Draws it (when shown) inside a `viewW` x `viewH` view.
    void draw(render::Renderer* r, float viewW, float viewH) const;

private:
    std::string text_;
    uint32_t owner_ = 0;
    double since_ = 0.0;      // when the pointer reached the owner
    float x_ = 0.0f, y_ = 0.0f;  // the pointer when it showed
    bool shown_ = false;
    bool suppressed_ = false;
    bool pressed_ = false;       // since the last update
};

}  // namespace bro::engine
