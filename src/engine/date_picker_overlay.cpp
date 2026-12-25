#include "engine/date_picker_overlay.h"

#include "platform/keys.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <span>
#include <utility>

namespace bro::engine {

using bromath::cfromColor8;
using layout::kDayMs;
using layout::ValueKind;

namespace {

constexpr float kPad = 10, kCellW = 32, kCellH = 26, kHeadH = 28, kNamesH = 20, kFootH = 28, kColumnW = 58;
constexpr double kHourMs = 3600000.0, kMinuteMs = 60000.0, kSecondMs = 1000.0;

double dayOf(double ms) { return std::floor(ms / kDayMs) * kDayMs; }
double mondayOf(double ms) {
    const int weekday = layout::calendarDay(ms).weekday;
    return dayOf(ms) - ((weekday + 6) % 7) * kDayMs;
}
int monthOf(double ms) {
    const layout::CalendarDay d = layout::calendarDay(ms);
    return (d.year - 1970) * 12 + d.month - 1;
}
double firstOf(int month) {
    const int year = static_cast<int>(std::floor(month / 12.0));
    return layout::dateMs(1970 + year, month - year * 12 + 1, 1);
}

}  // namespace

DatePickerOverlay::DatePickerOverlay(Options o)
    : kind_(o.kind), range_(o.range), value_(o.value), now_(o.now), clearable_(o.clearable), locale_(o.locale),
      onChange_(std::move(o.onChange)), onCommit_(std::move(o.onCommit)) {
    float w = 2 * kPad, h = 2 * kPad + kFootH;
    if (kind_ == ValueKind::Month) {
        w += 7 * kCellW;
        h += kHeadH + 3 * kCellH * 1.4f;
    } else if (hasDays()) {
        w += (kind_ == ValueKind::Week ? 8 : 7) * kCellW;
        h += kHeadH + kNamesH + 6 * kCellH;
    } else {
        h += 5 * kCellH;
    }
    const float daysW = w - 2 * kPad;

    if (hasTime()) {
        // The minutes and seconds the step can come to.
        const double step = range_.step;
        auto column = [&](double unit, int whole, double above) {
            Column c;
            c.unit = unit;
            c.count = whole;
            if (step > unit && std::fmod(step, unit) == 0) {
                if (std::fmod(above, step) == 0) {
                    c.step = static_cast<int>(step / unit);
                } else if (std::fmod(step, above) == 0) {
                    c.step = whole;
                }
                c.count = whole / c.step;
                const int base = static_cast<int>(std::floor((range_.base - dayOf(range_.base)) / unit)) % whole;
                c.first = base % c.step;
            }
            return c;
        };
        columns_.push_back(column(kHourMs, 24, kDayMs));
        columns_.push_back(column(kMinuteMs, 60, kHourMs));
        const bool seconds = (step > 0 && std::fmod(step, kMinuteMs) != 0) ||
                             (std::isfinite(value_) && std::fmod(value_, kMinuteMs) != 0);
        if (seconds) columns_.push_back(column(kSecondMs, 60, kMinuteMs));
        w += static_cast<float>(columns_.size()) * kColumnW + (hasDays() ? kPad : 0);
    }

    box_ = {o.anchorX, o.anchorY + o.anchorH + 4, w, h};
    if (o.viewportW > 0) box_.x = std::max(4.0f, std::min(box_.x, o.viewportW - w - 4));
    if (o.viewportH > 0 && box_.y + h > o.viewportH - 4) {
        const float above = o.anchorY - h - 4;
        box_.y = above >= 4 ? above : std::max(4.0f, o.viewportH - h - 4);
    }

    const float x = box_.x + kPad, y = box_.y + kPad;
    if (hasDays()) {
        prev_ = {x, y, 28, kHeadH - 4};
        next_ = {x + daysW - 28, y, 28, kHeadH - 4};
        title_ = {x + 28, y, daysW - 56, kHeadH - 4};
    }
    float columnX = x + (hasDays() ? daysW + kPad : 0);
    const float columnY = hasDays() ? y + kHeadH + kNamesH + kCellH / 2 : y;
    for (Column& c : columns_) {
        c.at = {columnX, columnY, kColumnW - 4, 5 * kCellH};
        columnX += kColumnW;
    }
    const float footY = box_.y + h - kPad - kFootH + 6;
    today_ = {box_.x + w - kPad - 60, footY, 60, kFootH - 6};
    if (clearable_) clear_ = {x, footY, 60, kFootH - 6};

    const double at = shown();
    cursor_ = kind_ == ValueKind::Month ? at : kind_ == ValueKind::Week ? mondayOf(at) : dayOf(at);
    if (!hasDays()) focus_ = 0;
    showCursor();
}

// ---- the value ------------------------------------------------------------------

double DatePickerOverlay::valueOfNow() const {
    switch (kind_) {
    case ValueKind::Month: return monthOf(now_);
    case ValueKind::Week: return mondayOf(now_);
    case ValueKind::Time: return std::floor((now_ - dayOf(now_)) / kMinuteMs) * kMinuteMs;
    case ValueKind::Local: return std::floor(now_ / kMinuteMs) * kMinuteMs;
    default: return dayOf(now_);
    }
}

double DatePickerOverlay::shown() const { return std::isfinite(value_) ? value_ : valueOfNow(); }

bool DatePickerOverlay::pickable(double cell) const {
    // Any time of the day will do.
    if (kind_ == ValueKind::Local) return !(cell + kDayMs <= range_.min) && !(cell > range_.max);
    return range_.contains(cell) && range_.onStep(cell);
}

void DatePickerOverlay::set(double v) {
    if (hasTime()) {
        if (range_.step > 0) v = range_.base + std::round((v - range_.base) / range_.step) * range_.step;
        if (kind_ == ValueKind::Time) v -= dayOf(v);
        if (!range_.contains(v)) v = v < range_.min ? range_.min : range_.max;
    }
    if (v == value_) return;
    value_ = v;
    changed_ = true;
    if (onChange_) onChange_(layout::dateValueText(kind_, v));
}

void DatePickerOverlay::clear() {
    if (std::isfinite(value_)) {
        value_ = std::nan("");
        changed_ = true;
        if (onChange_) onChange_(std::string());
    }
    requestDismiss();
}

void DatePickerOverlay::pick(double cell) {
    if (!pickable(cell)) return;
    cursor_ = cell;
    if (kind_ == ValueKind::Local) {
        const double at = shown();
        set(cell + (at - dayOf(at)));
        showCursor();
        return;
    }
    set(cell);
    requestDismiss();
}

void DatePickerOverlay::onDismiss() {
    if (changed_ && onCommit_) onCommit_();
}

// ---- the cells ------------------------------------------------------------------

void DatePickerOverlay::showCursor() {
    if (!hasDays()) return;
    page_ = kind_ == ValueKind::Month ? static_cast<int>(std::floor(cursor_ / 12.0)) : monthOf(cursor_);
    placeCells();
}

void DatePickerOverlay::placeCells() {
    cells_.clear();
    const float x = box_.x + kPad, y = box_.y + kPad + kHeadH;
    if (kind_ == ValueKind::Month) {
        const float w = 7 * kCellW / 4, h = kCellH * 1.4f;
        for (int i = 0; i < 12; ++i) {
            const double v = page_ * 12.0 + i;
            cells_.push_back({{x + (i % 4) * w, y + (i / 4) * h, w, h}, v, locale_.names->monthsShort[i], pickable(v), false});
        }
        return;
    }
    const bool weeks = kind_ == ValueKind::Week;
    const int firstWeekday = weeks ? 1 : locale_.firstDay % 7;
    const double first = firstOf(page_);
    if (std::isnan(first)) return;
    const int lead = (layout::calendarDay(first).weekday - firstWeekday + 7) % 7;
    const float left = weeks ? x + kCellW : x, top = y + kNamesH;
    for (int i = 0; i < 42; ++i) {
        const double day = first + (i - lead) * kDayMs;
        const double v = weeks ? mondayOf(day) : day;
        const Rect at{left + (i % 7) * kCellW, top + (i / 7) * kCellH, kCellW, kCellH};
        if (weeks && i % 7 == 0) {
            // "2026-W09": the number is its end.
            const std::string text = layout::dateValueText(ValueKind::Week, v);
            cells_.push_back({{x, at.y, kCellW, kCellH}, v, text.substr(text.find('W')), pickable(v), true});
        }
        cells_.push_back({at, v, std::to_string(layout::calendarDay(day).day), pickable(v), monthOf(day) != page_});
    }
}

void DatePickerOverlay::moveCursor(double by) {
    cursor_ += by;
    showCursor();
}

void DatePickerOverlay::turnPage(int by) {
    if (kind_ == ValueKind::Month) {
        moveCursor(12.0 * by);
        return;
    }
    // The same day of the other month, or its last.
    const layout::CalendarDay d = layout::calendarDay(cursor_);
    const double first = firstOf(page_ + by), after = firstOf(page_ + by + 1);
    if (std::isnan(first) || std::isnan(after)) return;
    const double to = std::min(first + (d.day - 1) * kDayMs, after - kDayMs);
    cursor_ = kind_ == ValueKind::Week ? mondayOf(to) : to;
    page_ += by;
    placeCells();
}

std::string DatePickerOverlay::title() const {
    if (kind_ == ValueKind::Month) return std::to_string(1970 + page_);
    const int year = static_cast<int>(std::floor(page_ / 12.0));
    const std::string month = locale_.names->months[page_ - year * 12], number = std::to_string(1970 + year);
    return locale_.dateOrder == 'Y' ? number + " " + month : month + " " + number;
}

// ---- the time's columns ---------------------------------------------------------

int DatePickerOverlay::rowOf(const Column& c) const {
    const double at = shown(), inDay = at - dayOf(at);
    const int whole = c.unit == kHourMs ? 24 : 60;
    const int v = static_cast<int>(std::floor(inDay / c.unit)) % whole;
    return std::clamp((v - c.first) / c.step, 0, std::max(0, c.count - 1));
}

int DatePickerOverlay::valueAt(const Column& c, int row) const {
    return c.first + ((row % c.count + c.count) % c.count) * c.step;
}

void DatePickerOverlay::turnColumn(const Column& c, int by) {
    const double at = shown(), day = dayOf(at), inDay = at - day;
    const int whole = c.unit == kHourMs ? 24 : 60;
    const double was = static_cast<int>(std::floor(inDay / c.unit)) % whole;
    set(day + inDay + (valueAt(c, rowOf(c) + by) - was) * c.unit);
}

std::string DatePickerOverlay::columnLabel(const Column& c, int v) const {
    char text[16];
    if (c.unit == kHourMs && locale_.h12) {
        const std::string number = std::to_string(v % 12 == 0 ? 12 : v % 12);
        const std::string half = v < 12 ? locale_.names->am : locale_.names->pm;
        return locale_.names->periodFirst ? half + " " + number : number + " " + half;
    }
    std::snprintf(text, sizeof text, "%02d", v);
    return text;
}

// ---- drawing ----------------------------------------------------------------------

void DatePickerOverlay::getBounds(float& x, float& y, float& w, float& h) const {
    x = box_.x;
    y = box_.y;
    w = box_.w;
    h = box_.h;
}

void DatePickerOverlay::draw(render::Renderer* r) {
    if (!r) return;
    const render::FontRef font{std::string_view{"Arial"}, 12.0f, 400, false};
    const render::FontRef bold{std::string_view{"Arial"}, 12.0f, 700, false};
    const render::FontRef small{std::string_view{"Arial"}, 10.0f, 400, false};
    if (ascent_ == 0) {
        ascent_ = render::LineMetrics::from(r->measureText("M", font)).ascent;
        smallAscent_ = render::LineMetrics::from(r->measureText("M", small)).ascent;
    }
    const bromath::Color ink = cfromColor8({235, 235, 240, 255}), faint = cfromColor8({150, 150, 160, 255});
    const bromath::Color off = cfromColor8({95, 95, 105, 255}), accent = cfromColor8({0, 120, 215, 255});
    const bromath::Color hover = cfromColor8({70, 70, 78, 255}), line = cfromColor8({120, 120, 130, 255});

    auto centred = [&](const std::string& text, const Rect& at, const render::FontRef& f, bromath::Color color) {
        const float ascent = f.size < 12.0f ? smallAscent_ : ascent_;
        const float x = at.x + (at.w - r->measureText(text, f).width) / 2;
        r->drawText(text, x, at.y + (at.h - ascent * 1.25f) / 2 + ascent, f, color);
    };
    auto pointed = [&](const Rect& at) { return at.has(mouseX_, mouseY_); };

    r->fillRect(box_.x, box_.y, box_.w, box_.h, cfromColor8({40, 40, 44, 245}));
    r->drawRect(box_.x, box_.y, box_.w, box_.h, line);

    if (hasDays()) {
        for (const auto& [at, way] : {std::pair{prev_, -1.0f}, std::pair{next_, 1.0f}}) {
            if (pointed(at)) r->fillRoundRect(at.x, at.y, at.w, at.h, 4, 4, hover);
            const float cx = at.x + at.w / 2, cy = at.y + at.h / 2;
            const std::array<render::PointF, 3> arrow = {{{cx - way * 3, cy - 5}, {cx + way * 4, cy}, {cx - way * 3, cy + 5}}};
            r->drawPolygon(arrow, ink, ink, 0.0f);
        }
        centred(title(), title_, bold, ink);
    }
    if (hasDays() && kind_ != ValueKind::Month) {
        const bool weeks = kind_ == ValueKind::Week;
        const int firstWeekday = weeks ? 1 : locale_.firstDay % 7;
        const float x = box_.x + kPad + (weeks ? kCellW : 0), y = box_.y + kPad + kHeadH;
        for (int i = 0; i < 7; ++i)
            centred(locale_.names->daysShort[(firstWeekday + i) % 7], {x + i * kCellW, y, kCellW, kNamesH}, small, faint);
    }

    const double current = std::isfinite(value_) ? (kind_ == ValueKind::Local ? dayOf(value_) : value_) : std::nan("");
    const double today = kind_ == ValueKind::Local ? dayOf(now_) : valueOfNow();
    double pointedValue = std::nan("");
    for (const Cell& c : cells_)
        if (c.enabled && pointed(c.at)) pointedValue = c.value;
    for (const Cell& c : cells_) {
        const Rect in{c.at.x + 1, c.at.y + 1, c.at.w - 2, c.at.h - 2};
        if (c.value == current) r->fillRoundRect(in.x, in.y, in.w, in.h, 4, 4, accent);
        else if (c.value == pointedValue) r->fillRoundRect(in.x, in.y, in.w, in.h, 4, 4, hover);
        if (c.value == today) r->drawRoundRect(in.x, in.y, in.w, in.h, 4, 4, faint);
        if (c.value == cursor_ && focus_ < 0) r->drawRoundRect(in.x, in.y, in.w, in.h, 4, 4, ink);
        centred(c.label, c.at, font, !c.enabled ? off : c.dim && c.value != current ? faint : ink);
    }

    for (size_t i = 0; i < columns_.size(); ++i) {
        const Column& c = columns_[i];
        const int at = rowOf(c);
        for (int k = -2; k <= 2; ++k) {
            if (k != 0 && std::abs(k) >= c.count) continue;
            const Rect row{c.at.x, c.at.y + (k + 2) * kCellH, c.at.w, kCellH};
            if (k == 0) {
                if (std::isfinite(value_)) r->fillRoundRect(row.x, row.y, row.w, row.h, 4, 4, accent);
                if (focus_ == static_cast<int>(i)) r->drawRoundRect(row.x, row.y, row.w, row.h, 4, 4, ink);
            } else if (pointed(row)) {
                r->fillRoundRect(row.x, row.y, row.w, row.h, 4, 4, hover);
            }
            centred(columnLabel(c, valueAt(c, at + k)), row, font, k == 0 ? ink : faint);
        }
    }

    auto button = [&](const Rect& at, const char* text) {
        if (at.w <= 0) return;
        if (pointed(at)) r->fillRoundRect(at.x, at.y, at.w, at.h, 4, 4, hover);
        centred(text, at, font, ink);
    };
    button(clear_, "Clear");
    button(today_, kind_ == ValueKind::Date ? "Today" : "Now");
}

// ---- input --------------------------------------------------------------------------

bool DatePickerOverlay::onMouseDown(float x, float y, int) {
    if (prev_.has(x, y) || next_.has(x, y)) {
        focus_ = -1;
        turnPage(prev_.has(x, y) ? -1 : 1);
        return true;
    }
    if (clear_.has(x, y)) {
        clear();
        return true;
    }
    if (today_.has(x, y)) {
        const double now = valueOfNow();
        if (kind_ == ValueKind::Local ? pickable(dayOf(now)) : hasTime() || pickable(now)) {
            set(now);
            requestDismiss();
        }
        return true;
    }
    for (const Cell& c : cells_) {
        if (!c.at.has(x, y)) continue;
        focus_ = -1;
        pick(c.value);  // may place the cells anew
        return true;
    }
    for (size_t i = 0; i < columns_.size(); ++i) {
        const Column c = columns_[i];
        if (!c.at.has(x, y)) continue;
        focus_ = static_cast<int>(i);
        const int row = std::clamp(static_cast<int>((y - c.at.y) / kCellH), 0, 4) - 2;
        if (row == 0 || std::abs(row) < c.count) turnColumn(c, row);
        return true;
    }
    return true;
}

bool DatePickerOverlay::onMouseMove(float x, float y) {
    mouseX_ = x;
    mouseY_ = y;
    return box_.has(x, y);
}

bool DatePickerOverlay::onWheel(float x, float y, float, float dy) {
    if (!box_.has(x, y)) return false;
    if (dy == 0) return true;
    const int by = dy > 0 ? -1 : 1;
    for (const Column& c : columns_) {
        if (!c.at.has(x, y)) continue;
        turnColumn(c, by);
        return true;
    }
    if (hasDays()) turnPage(by);
    return true;
}

bool DatePickerOverlay::onKeyDown(int key, int) {
    namespace kc = platform::kc;
    if (key == kc::Return || key == kc::KpEnter) {
        if (focus_ < 0) {
            if (!pickable(cursor_)) return true;
            pick(cursor_);
        } else if (!std::isfinite(value_)) {
            set(shown());
        }
        requestDismiss();
        return true;
    }
    if (key == kc::Tab) {
        const int first = hasDays() ? -1 : 0;
        focus_ = focus_ + 1 < static_cast<int>(columns_.size()) ? focus_ + 1 : first;
        return true;
    }
    if (focus_ >= 0) {
        if (key == kc::Up || key == kc::Down) turnColumn(columns_[static_cast<size_t>(focus_)], key == kc::Up ? -1 : 1);
        else if (key == kc::Left) focus_ = std::max(focus_ - 1, hasDays() ? -1 : 0);
        else if (key == kc::Right) focus_ = std::min(focus_ + 1, static_cast<int>(columns_.size()) - 1);
        else return false;
        return true;
    }
    const bool months = kind_ == ValueKind::Month, weeks = kind_ == ValueKind::Week;
    const double across = months ? 1 : weeks ? 7 * kDayMs : kDayMs, down = months ? 4 : 7 * kDayMs;
    if (key == kc::Left) moveCursor(-across);
    else if (key == kc::Right) moveCursor(across);
    else if (key == kc::Up) moveCursor(-down);
    else if (key == kc::Down) moveCursor(down);
    else if (key == kc::PageUp) turnPage(-1);
    else if (key == kc::PageDown) turnPage(1);
    else return false;
    return true;
}

}  // namespace bro::engine
