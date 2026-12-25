#pragma once

// The value strings of <input type=date|month|week|time|datetime-local> and
// of the number types (HTML 4.10.5.1), as the numbers HTML counts them in:
// ms since 1970 for a date, a week and a datetime-local, ms since midnight for
// a time, months since January 1970 for a month. valueAsNumber, stepUp,
// constraint validation and the date picker all read them here.

#include <string>

namespace bro::dom { class Element; }

namespace bro::layout {

enum class ValueKind { None, Number, Date, Month, Week, Time, Local };

constexpr double kDayMs = 86400000.0;

/// What an <input>'s type counts in; None for one without a number, and for
/// any other element.
ValueKind valueKindOf(const dom::Element* el);
/// date, month, week, time or datetime-local: what has a picker.
inline bool isDateKind(ValueKind k) { return k != ValueKind::None && k != ValueKind::Number; }

/// The value string's number; NaN when it is not one of the kind.
double parseControlValue(ValueKind kind, const std::string& text);
/// The date and time kinds' value string; "" for a number out of range.
std::string dateValueText(ValueKind kind, double value);

/// A day's ms since 1970; NaN when there is no such day.
double dateMs(int year, int month, int day);
struct CalendarDay {
    int year = 1970, month = 1, day = 1;
    int weekday = 4;  // 0 Sunday
};
CalendarDay calendarDay(double ms);

/// min, max and step, in the kind's numbers.
struct ValueRange {
    double min;         // NaN without one
    double max;
    double step = 0.0;  // 0 for step=any
    double base = 0.0;  // the steps are counted from it
    bool contains(double v) const;
    bool onStep(double v) const;
};
ValueRange valueRangeOf(const dom::Element* el, ValueKind kind);

}  // namespace bro::layout
