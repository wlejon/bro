#pragma once
// What a page's markup loads: its base, stylesheets and scripts, as the HTML
// parser reads them (so unquoted attributes, comments and templates mean what
// they mean in a browser).

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bro::engine {

struct PageItem {
    enum class Kind : uint8_t { StyleLink, Style, Script };
    Kind kind = Kind::Script;
    std::string url;       // <link href>, <script src>; empty for one written in the page
    std::string text;      // what is written in the page
    std::string type;      // a script's type: lower case, trimmed
    uint32_t line = 1;     // where `text` begins in the page
};

struct PageSource {
    std::string base;             // <base href>
    std::vector<PageItem> items;  // in document order
};

PageSource readPageSource(std::string_view html);

}  // namespace bro::engine
