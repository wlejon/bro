#pragma once

// What `content` values say on paper: read into parts, for the margin boxes,
// string-set and bookmark-label (CSS GCPM 3); and what is carried from page to
// page: named strings, running elements, counters.

#include "pdf/write/paginate.h"

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace bro::pdf::write {

struct ContentPart {
    std::string function;            // in lower case; empty: a string,
    std::string text;                // which says this
    std::vector<std::string> args;   // trimmed, and without quotes
    /// The argument at `i`, or `otherwise`.
    std::string arg(size_t i, std::string_view otherwise = {}) const {
        return i < args.size() && !args[i].empty() ? args[i] : std::string(otherwise);
    }
};
/// The strings and functions of a value; plain words are left out.
std::vector<ContentPart> contentParts(std::string_view value);

/// `text` parted at the commas in no string and no parentheses, trimmed.
std::vector<std::string_view> partsOf(std::string_view text);

/// Words with one space between them.
std::string oneLine(std::string_view text);

/// What a content list says of `el`, whose counters are at `counters`.
std::string contentOf(const dom::Element* el, std::string_view value, const std::map<std::string, int, std::less<>>& counters);

/// Goes along the sheets, giving each what holds on it.
class Carried {
public:
    /// The sheets from `first` on, which show `flow` from `from` to `to`.
    void give(const Flow& flow, float from, float to, std::vector<Sheet>& sheets, size_t first);

private:
    std::map<std::string, std::string> strings_;
    std::map<std::string, const dom::Element*> running_;
    std::map<std::string, int, std::less<>> counters_;
    int page_ = 0;
};

} // namespace bro::pdf::write
