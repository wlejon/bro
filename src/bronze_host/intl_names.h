#pragma once
// The names Intl.DisplayNames gives, as CLDR has them: English ones, and each
// language's name for itself.

#include <string>

namespace bro::bronze_host {

/// The English name of a region ("GB", "419"), or "" for one unknown.
std::string regionName(const std::string& code);

/// The English name of a script ("Latn"), or "".
std::string scriptName(const std::string& code);

/// The English name of a currency ("USD"), or "".
std::string currencyName(const std::string& code);

/// The name of a language tag, read in `reader` (a bare language): its own
/// name when it is the reader's, else the English one. With a region or a
/// script, "American English" where there is such a name and `dialect` asks for
/// it, else "English (United States)". "" for a language unknown.
std::string languageTagName(const std::string& tag, const std::string& reader, bool dialect);

}  // namespace bro::bronze_host
