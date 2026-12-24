#pragma once
// What the Intl files share: host_intl.cpp (numbers, collation, lists) and
// host_intl_date.cpp (dates, times, relative time).

#include "bronze_host/host_builder.h"
#include "bronze_host/host_values.h"
#include "util/locale_data.h"

#include <span>
#include <string>

namespace bro::bronze_host {

util::LocaleData localeDataFor(const std::string& locale);
std::string pickLocale(std::span<const Value> a, size_t idx = 0);

/// formatToParts for a formatter whose format is on the instance: its text as one literal part.
void defFormatToPartsViaFormat(ObjectBuilder& b, uint32_t arity);

Value makeDateTimeFormat(std::span<const Value> a);
Value makeRelativeTimeFormat(std::span<const Value> a);
/// Date.prototype.toLocaleString, toLocaleDateString, toLocaleTimeString.
void installDateLocaleMethods();

}  // namespace bro::bronze_host
