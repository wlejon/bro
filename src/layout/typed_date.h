#pragma once

// A date or time as people type it, read into the value string HTML has for
// it: "2/7/2026", "20260702", "2 July 2026", "2:30 pm", "1430".

#include "layout/date_value.h"

#include <string>

namespace bro::layout {

/// The kind's value string for `text`; "" when it is not one, or not yet.
std::string typedDateValue(ValueKind kind, const std::string& text);

/// Whether 2/7 is February the 7th (the viewer's locale), where the numbers
/// themselves do not tell. Any thread.
void setTypedMonthFirst(bool monthFirst);

}  // namespace bro::layout
