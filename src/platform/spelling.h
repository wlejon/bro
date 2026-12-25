#pragma once
// The system's own spell checker: Windows' ISpellChecker, macOS'
// NSSpellChecker. Linux has none to ask (its programs read Hunspell
// dictionaries themselves), so there `languages` is empty.
//
// Called on the page's thread. Nothing is learnt and nothing is kept: what
// the user added to the system's dictionary is right, and that is all.

#include <string>
#include <string_view>
#include <vector>

namespace bro::platform::spelling {

/// The languages it can check, as BCP 47 tags ("en-US", "de").
std::vector<std::string> languages();

/// Those of `words` (UTF-8, one word each) that `language` has not. None when
/// the language is not one of `languages()`.
std::vector<std::string> wrong(const std::vector<std::string>& words, const std::string& language);

/// What `word` may have been meant to be, the likeliest first.
std::vector<std::string> suggest(const std::string& word, const std::string& language);

/// Of `have`, the language for one who reads `wanted` (most wanted first): the
/// same tag, else the same language in another region; "" for none.
std::string choose(const std::vector<std::string>& have, const std::vector<std::string>& wanted);

}  // namespace bro::platform::spelling
