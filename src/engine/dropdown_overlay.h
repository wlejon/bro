#pragma once

#include "engine/overlay.h"
#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace bro::engine {

/// The open list of a `<select>`: beside it, inside the window, scrolling when
/// it has more rows than there is room for.
class DropdownOverlay : public Overlay {
public:
    struct Option {
        std::string text;
        bool disabled = false;
        /// Set on the first option of an optgroup: the heading over it.
        std::string group;
        /// In an optgroup, so set in from its heading.
        bool grouped = false;
    };

    /// onSelect: fired when an option is chosen (click, Enter or Space), with
    /// its index among the options.
    using SelectCallback = std::function<void(int index)>;

    DropdownOverlay(float anchorX, float anchorY, float anchorW, float anchorH,
                    float viewportW, float viewportH,
                    std::vector<Option> options,
                    int selectedIndex,
                    std::string fontFamily, float fontSize,
                    SelectCallback onSelect);

    /// How much larger than laid out the select shows (an ancestor's scale):
    /// the list's paddings grow by it, as its font (given already scaled) does.
    void setShownScale(float s) { scale_ = s; }

    void setPalette(const ListPalette& p) { palette_ = p; }

    void getBounds(float& x, float& y, float& w, float& h) const override;
    void draw(render::Renderer* r) override;
    bool onMouseDown(float x, float y, int button) override;
    bool onMouseMove(float x, float y) override;
    bool onWheel(float x, float y, float dx, float dy) override;
    bool onKeyDown(int keycode, int mod) override;

private:
    /// A line of the list: an option, or (option < 0) the heading over one.
    struct Row {
        int option = -1;
        int heading = -1;
    };
    struct Rect { float x, y, w, h; };

    void measure(render::Renderer* r) const;
    Rect listRect() const;
    int visibleRows() const;
    int rowOf(int option) const;
    int indexAt(float x, float y) const;
    /// The next option that can be chosen from `from` on, going by `step`; the
    /// highlighted one when there is none.
    int enabledFrom(int from, int step) const;
    void highlight(int option);
    void reveal(int row) const;
    void choose(int option);
    bool typed(int keycode);

    float anchorX_, anchorY_, anchorW_, anchorH_;
    float viewportW_, viewportH_;
    std::vector<Option> options_;
    std::vector<Row> rows_;
    int highlighted_;
    mutable int top_ = 0;   // the first row shown
    std::string fontFamily_;
    float fontSize_;
    float scale_ = 1.0f;
    ListPalette palette_;
    SelectCallback onSelect_;

    std::string typed_;
    std::chrono::steady_clock::time_point typedAt_;

    mutable bool measured_ = false;
    mutable float rowH_ = 20.0f;
    mutable float ascent_ = 16.0f;
    mutable float widest_ = 0.0f;
};

} // namespace bro::engine
