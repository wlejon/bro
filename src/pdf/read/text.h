#pragma once

// What a page says, put back together from where its glyphs lie: words, lines
// in reading order (columns one after another), paragraphs, and tables as rows
// of cells, by their ruled lines or by how their columns stand.
//
// Boxes are in points from the upright page's top left.

#include "pdf/read/interp.h"

#include <string>
#include <vector>

namespace bro::pdf::read {

struct Word {
    std::string text;
    gfx::Rect box;
    float size = 0;
    float angle = 0;         // degrees clockwise that its line is turned by
    int font = -1;
    bool hidden = false;     // drawn invisibly, as behind a scan
    int line = -1;
    std::vector<float> ends; // where each character ends, along the word from 0 to 1
    bool leftward = false;   // its characters run from right to left
    int mark = -1;           // of its first glyph: see Glyph::mark
};

struct Line {
    std::vector<int> words;  // in reading order
    std::string text;
    gfx::Rect box;
    int paragraph = -1;
};

struct Paragraph {
    std::vector<int> lines;
    std::string text;        // its lines joined, words divided at their ends made whole
    gfx::Rect box;
    float size = 0;
    int font = -1;
    int column = 0;          // from 1, of the columns the page is set in here; 0 where it is in none
    int table = -1;          // it is this table's rows
    bool bold = false;       // all of it
    bool item = false;       // begins with a bullet or a number
};

struct Table {
    gfx::Rect box;
    bool ruled = false;
    struct Cell {
        std::string text;
        gfx::Rect box;
        int across = 1, down = 1;   // columns and rows it takes; 0 for one that another covers
    };
    std::vector<std::vector<Cell>> rows;   // each as long as the others
};

struct PageText {
    std::vector<Word> words;
    std::vector<Line> lines;
    std::vector<Paragraph> paragraphs;
    std::vector<Table> tables;
    std::vector<Collected::FontUse> fonts;
    std::vector<Collected::Picture> pictures;
    std::vector<gfx::Rect> drawings;
    std::vector<Mark> marks;
    std::string text;       // the lines, with an empty one between paragraphs
};

PageText layOut(Collected&& page, Budget& budget);

struct Match {
    std::string text;               // as it stands on the page
    std::string context;            // the line or lines around it
    std::vector<gfx::Rect> boxes;   // one for each line it runs over
    int line = 0;
};
/// `query` anywhere in the page's lines, one running over a line's end included.
std::vector<Match> search(const PageText& page, const std::string& query, bool matchCase, bool wholeWords, size_t most);

// tables.cpp
/// The words of `page` that lie in ruled tables, by table; the tables are added to it.
std::vector<std::vector<int>> ruledTables(PageText& page, const std::vector<gfx::Rect>& rules);
/// The words as the lines they stand in, joined by `between`.
std::string textOf(const PageText& page, std::vector<int> words, const char* between);
/// A table of the rows of `rows`, each of whose items is the words of one stretch
/// without a wide gap. False when they do not stand in columns.
bool alignedTable(const PageText& page, const std::vector<std::vector<std::vector<int>>>& rows, Table& out);

} // namespace bro::pdf::read
