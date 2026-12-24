#pragma once

namespace bro::bronze_host {

/// From here on, an option a script passes to one of bro's functions that the
/// function never looks at is warned of, once, with the line that passed it
/// (docs/headless.md "An option nothing reads"), and so is a property it sets
/// on one of bro's objects that has none of that name but one near to it,
/// and so is CSS that does nothing (dom/css_problems.h).
/// BRO_UNREAD_OPTIONS=0 turns them all off.
void warnOfUnreadOptions();

}  // namespace bro::bronze_host
