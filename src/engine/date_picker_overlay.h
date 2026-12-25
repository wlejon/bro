#pragma once

#include "engine/overlay.h"
#include "layout/date_value.h"
#include "util/locale_data.h"

#include <functional>
#include <string>
#include <vector>

namespace bro::engine {

/// The picker of <input type=date|month|week|time|datetime-local>: a month of
/// days (weeks, for a week), the months of a year, or columns of hours and
/// minutes, in the viewer's locale. What min, max and step leave out is shown
/// dimmed and cannot be picked.
///
/// Arrows, Page Up and Page Down move about, Tab goes between the days and the
/// time's columns, Enter picks. A day, week or month closes the picker; a time
/// is picked a column at a time.
class DatePickerOverlay : public Overlay {
public:
    struct Options {
        float anchorX = 0, anchorY = 0, anchorW = 0, anchorH = 0;  // the control
        float viewportW = 0, viewportH = 0;
        layout::ValueKind kind = layout::ValueKind::Date;
        layout::ValueRange range;
        double value = 0;        // in the kind's number; NaN for none
        double now = 0;          // the viewer's local time, as a datetime-local's number
        bool clearable = true;   // the control may be empty
        util::LocaleData locale;
        /// Each change, with the control's new value: its "input" event.
        std::function<void(const std::string& value)> onChange;
        /// Once as the picker closes, had the value changed: its "change" event.
        std::function<void()> onCommit;
    };
    explicit DatePickerOverlay(Options options);

    void getBounds(float& x, float& y, float& w, float& h) const override;
    void draw(render::Renderer* r) override;
    bool onMouseDown(float x, float y, int button) override;
    bool onMouseMove(float x, float y) override;
    bool onWheel(float x, float y, float dx, float dy) override;
    bool onKeyDown(int keycode, int mod) override;
    void onDismiss() override;

private:
    struct Rect {
        float x = 0, y = 0, w = 0, h = 0;
        bool has(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    };
    // A day or a month to pick; a week's days all pick its Monday.
    struct Cell {
        Rect at;
        double value = 0;
        std::string label;
        bool enabled = true;
        bool dim = false;  // of the month before or after
    };
    struct Column {
        Rect at;
        double unit = 0;       // ms one of its values counts
        int count = 0;         // of values, from `first` in steps of `step`
        int first = 0, step = 1;
    };

    bool hasDays() const { return kind_ != layout::ValueKind::Time; }
    bool hasTime() const { return kind_ == layout::ValueKind::Time || kind_ == layout::ValueKind::Local; }
    double shown() const;                       // the value, or now's
    double valueOfNow() const;
    bool pickable(double cell) const;
    void placeCells();
    void showCursor();
    void moveCursor(double by);
    void turnPage(int by);
    void pick(double cell);
    void set(double value);
    void clear();
    int rowOf(const Column& c) const;           // the value the column stands at
    int valueAt(const Column& c, int row) const;
    void turnColumn(const Column& c, int by);
    std::string columnLabel(const Column& c, int value) const;
    std::string title() const;

    layout::ValueKind kind_;
    layout::ValueRange range_;
    double value_, now_;
    bool clearable_;
    util::LocaleData locale_;
    std::function<void(const std::string&)> onChange_;
    std::function<void()> onCommit_;
    bool changed_ = false;

    Rect box_, prev_, next_, title_, clear_, today_;
    std::vector<Cell> cells_;
    std::vector<Column> columns_;
    int page_ = 0;          // the month shown, counted from January 1970; a year for months
    double cursor_ = 0;     // the cell the arrows are at
    int focus_ = -1;        // the column the keys turn; -1 the cells
    float mouseX_ = -1, mouseY_ = -1;
    float ascent_ = 0, smallAscent_ = 0;
};

}  // namespace bro::engine
