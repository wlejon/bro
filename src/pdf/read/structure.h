#pragma once

// What a page's paragraphs are to the document: headings and of which level,
// items of lists, tables, and the lines that stand at the head or foot of page
// after page. Told by how the document is set: its files seldom say.

#include "pdf/read/text.h"

#include <memory>
#include <string>
#include <vector>

namespace bro::pdf::read {

/// How a document is set, from a number of its pages.
struct Styles {
    float body = 0;                      // the size most of it is in
    bool boldBody = false;
    std::vector<float> headings;         // the sizes above it, the largest first
    std::vector<std::string> running;    // what recurs at the edges of its pages, digits as '#'
};

struct PageOf {
    std::shared_ptr<const PageText> text;
    float height = 0;
};
Styles stylesOf(const std::vector<PageOf>& pages);

enum class Role : uint8_t { Text, Heading, Item, Table, Header, Footer };
const char* nameOf(Role r);

struct Block {
    Role role = Role::Text;
    int level = 0;   // of a heading, from 1 to 6
};
Block blockOf(const PageOf& page, const Paragraph& p, const Styles& styles);

} // namespace bro::pdf::read
