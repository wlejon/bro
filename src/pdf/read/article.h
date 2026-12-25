#pragma once

// A document as what it is made of: sections under their headings, paragraphs
// (whole across columns and pages), lists, tables and figures with their
// captions. Told by its tags where it has good ones (tags.cpp), and by how it
// is set where not.

#include "pdf/read/document.h"
#include "pdf/read/structure.h"
#include "pdf/read/text.h"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace bro::pdf::read {

struct Place {
    int page = 0;    // from 0
    gfx::Rect box;
};

struct Node {
    enum class Kind : uint8_t { Document, Section, Paragraph, List, Item, Table, Figure, Note, Quote, Code, Formula };
    struct Cell {
        std::string text;
        int across = 1, down = 1;   // 0 for one that another covers
        bool header = false;
    };
    Kind kind = Kind::Paragraph;
    std::string text;      // of a section, its heading; of a figure, the words in it
    std::string caption;   // of a table or a figure
    std::string alt;       // what the file says a figure or a formula shows
    std::string mark;      // of an item: its number, or nothing for a bullet
    int level = 0;         // of a section from 1; of an item, how deep from 0
    std::vector<Place> places;                // its parts, in order; the first is where it begins
    std::vector<std::vector<Cell>> rows;      // each as long as the others
    std::vector<Node> children;
};
const char* nameOf(Node::Kind k);

/// The text of a page, worked out or kept. Null when there is no time left.
using TextOfPage = std::function<std::shared_ptr<const PageText>(int page)>;

struct Article {
    Node root;
    bool tagged = false;   // told by the file's tags
};
Article readArticle(Document& doc, const std::vector<int>& pages, const TextOfPage& textOf, const Styles& styles, bool useTags);

/// One page by how it is set, whether or not it is a document's.
Node articleOfPage(const PageOf& page, float width, const Styles& styles);

/// `link` gives what a figure's picture is linked as.
std::string markdown(const Node& root, const std::function<std::string(const Node& figure)>& link);

// ---- What the two ways share -------------------------------------------------

/// `more` behind `text`, as the next line of one paragraph: a word divided
/// between them is made whole.
void joinLine(std::string& text, std::string_view more);

/// The document by its tags, as a list in which sections are not yet nested.
/// False when it has none, or they leave out much of what is on the pages.
bool readTags(Document& doc, const std::vector<int>& pages, const TextOfPage& textOf, std::vector<Node>& out);

/// Pictures and drawings of a page, each whole, apart from its tables and its frames.
std::vector<gfx::Rect> figuresOf(const PageText& page, float width, float height);

/// The boxes around the cells of a grid that are not 0, those within `reach` of
/// one another in one.
std::vector<gfx::IRect> clusters(std::vector<uint8_t> grid, int w, int h, int reach);

} // namespace bro::pdf::read
