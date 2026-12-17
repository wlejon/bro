#pragma once
// The languages the user's OS is set to, most preferred first, as BCP 47
// tags ("en-US", "de"). Empty when the OS says nothing.

#include <string>
#include <vector>

namespace bro::platform {

std::vector<std::string> preferredLocales();

} // namespace bro::platform
