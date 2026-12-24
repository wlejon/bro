#pragma once
// The languages the user's OS is set to, most preferred first, as BCP 47
// tags ("en-US", "de"). Empty when the OS says nothing.

#include <string>
#include <vector>

namespace bro::platform {

std::vector<std::string> preferredLocales();

/// The same from a POSIX environment: `language` is $LANGUAGE's
/// colon-separated list, `locale` the messages locale ("de_AT.UTF-8@euro").
/// The C locale names no language, and turns `language` off, as gettext has it.
std::vector<std::string> localesFromEnvironment(const std::string& language, const std::string& locale);

} // namespace bro::platform
