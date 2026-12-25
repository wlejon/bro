#pragma once

// What an <input>'s type makes of a string (HTML 4.10.5.1): the value
// sanitization algorithm of each type, and what counts as an address or a URL.

#include "dom/control_state.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bro::layout {

/// The value an input of that kind takes when given `value`: line breaks
/// stripped, a malformed date or number emptied, a range's number brought into
/// its range and onto its steps.
std::string sanitizeValue(const dom::Element* el, dom::InputKind kind, std::string value);

/// An email input's addresses: its value, or with `multiple` each of its
/// comma-separated parts.
std::vector<std::string> emailAddresses(const dom::Element* el, const std::string& value);
/// How an address's domain in other than ASCII becomes punycode, which the
/// host has; nothing for one that cannot. Without it such a domain stays.
using DomainToAscii = std::optional<std::string> (*)(std::string_view domain);
void setDomainToAscii(DomainToAscii fn);
bool isEmailAddress(std::string_view address);
bool isAbsoluteUrl(std::string_view url);

/// The shortest text that reads back as the number, as String(v) has it.
std::string numberText(double v);
/// Without the binary rounding a step leaves (0.30000000000000004).
double tidyNumber(double v);

/// maxlength's and minlength's number, or -1 for none.
int lengthLimit(const dom::Element* el, const char* attribute);

}  // namespace bro::layout
