#pragma once

// A document laid out in one long column, cut into pages. The cuts fall where
// CSS Fragmentation 3 lets them: between lines, never through one or through a
// picture; where break-before, -after and -inside, orphans and widows say; and
// a table's head is put again at the top of each page the table goes on to. A
// footnote is at the foot of the page that calls it.

#include "pdf/write/page_css.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::dom { class Element; }

namespace bro::pdf::write {

enum class Side : uint8_t { Any, Left, Right };

/// What a laid out document has, by where it is down the column (document px).
struct Flow {
    struct Span {
        float top = 0, bottom = 0;
    };
    struct Table {
        float top = 0, bottom = 0;
        Span head, foot;     // empty: none
    };
    struct Break {
        float cut = 0;       // the page before ends here at the latest,
        float start = 0;     // the one after begins here
        Side side = Side::Any;
    };
    struct Set {             // what the margin boxes can say, from here on
        enum class Kind : uint8_t { String, Counter, Element };
        Kind kind = Kind::String;
        float top = 0;
        std::string name;
        std::string text;                      // a string's (string-set)
        int value = 0;                         // a counter's
        const dom::Element* element = nullptr; // a running one
    };
    struct Note {            // a footnote, by where the text calls it
        float top = 0, bottom = 0;
        const dom::Element* element = nullptr;
        float height = 0;    // with its margins
        // Where the paragraph begins that goes to the next page whole when the
        // note does (footnote-policy: block); below 0: only the line does.
        float paragraph = -1;
    };
    struct Name {            // from here on, pages of this name
        float top = 0;
        std::string name;
    };

    struct Float {           // a figure that may stand at an edge of a page (page_floats.h)
        enum class Edge : uint8_t {
            Place,           // where it stands, and at the top of the next page if there is no room
            Top,             // of the page it stands on, if it is mentioned before that, or of the next
            Bottom,
        };
        Edge edge = Edge::Place;
        Span box;            // the border box
        Span gone;           // what the column is without when it is elsewhere: the box, and the space there for it alone
        float mention = 0;   // where the first link to it is, or it itself
        const dom::Element* element = nullptr;
    };
    struct Mention {         // a link to something in the document
        std::string id;
        float top = 0;
    };

    std::vector<Span> lines;      // of text, and pictures: not to be cut
    std::vector<Span> pictures;   // of those, the ones that can be made smaller
    std::vector<Span> kept;       // better not cut
    std::vector<Span> boxes;      // that show without anything in them
    std::vector<Table> tables;    // outermost first
    std::vector<Break> breaks;
    std::vector<Name> names;      // at least one, the first from the top
    std::vector<Set> sets;        // in document order
    std::vector<Note> notes;      // likewise
    std::vector<Float> floats;    // likewise
    std::vector<Mention> mentions;
    std::map<const dom::Element*, std::string> labels;   // what bookmark-label says, where it is set
    float bottom = 0;             // where the last thing shown ends
    bool leftFirst = false;       // read from the right: the first page is a left one
    std::vector<Span> gaps;       // on the screen: left out of all the above, by where they are there

    /// Where on the screen what is at `y` begins: below the gaps before it.
    float onScreen(float y) const;
    /// And back: `y` of the screen without the gaps above it.
    float withoutGaps(float y) const;

    std::vector<float> lineReach, boxReach;   // how far down each of them and all before it go

    /// Whether anything begins and ends in [from, to].
    bool hasContent(float from, float to) const;
};

/// Of `root` and what is in it, whose parent's content box begins at `originY`.
Flow flowOf(dom::Element* root, float originY = 0);

/// What is known of the blocks right in an element, so that only those that
/// have changed are gone through again.
struct FlowCache {
    struct Block {
        uint64_t epoch = 0;       // of dom::Element::paintStamp: what is stamped later is another
        uint32_t turn = 0;        // when it was last there
        float top = 0;
        Flow part;                // unsorted
        std::vector<Flow::Span> glued;
        std::vector<float> gluedBefore;
    };
    std::map<const dom::Element*, Block> blocks;
    uint32_t turn = 0;
};

/// How a document laid out on the screen is taken.
struct FlowView {
    std::unordered_set<const dom::Element*> gaps;          // not counted, as if they had no height
    std::unordered_map<const dom::Element*, float> notes;  // footnotes' calls, and how high each note is
    FlowCache* cache = nullptr;
};

/// Of `root` as it is on the screen, its border box's top being 0 and whatever
/// it is scrolled by left out.
Flow screenFlowOf(dom::Element* root, const FlowView& view);

/// Whether `el` is taken whole: a picture, a control, a frame.
bool isWhole(const dom::Element* el);

/// The side the break at `from`, where a run of pages begins, asks for.
Side sideAt(const Flow& flow, float from);

/// A part of the column on a page: [from, to] of it, put at `at` below the top
/// of the page's content box.
struct Piece {
    float from = 0, to = 0, at = 0;
    float scale = 1;         // of a picture too tall for any page
    bool repeated = false;   // a table's head or foot again, on a page the table goes on over
    const dom::Element* figure = nullptr;   // a figure away from its place in the text
};

/// What a name stands for on a page: as the page begins, first and last set on it.
template <typename T>
struct Assigned {
    T entry{}, first{}, last{};
    bool set = false, atTop = false;   // set on it; and before anything else

    /// By the second word of string() and element().
    T as(std::string_view which) const {
        if (!set) return entry;
        if (which == "first-except") return T{};
        if (which == "last") return last;
        return which == "start" && !atTop ? entry : first;
    }
};

struct Sheet {
    int number = 1;          // of all sheets, from 1
    int counter = 1;         // what counter(page) says
    PageKind kind;
    PageStyle style;
    float scale = 1;         // from the column's px to the page's
    std::vector<Piece> pieces;     // the text's in order, then the figures away from their places
    float above = 0;               // how high the figures above the text are
    float from = 0, to = -1e30f;   // of the column, but for repeated parts and those figures; none on a blank one

    struct Note {
        const dom::Element* element = nullptr;
        float at = 0;        // as a piece's
        float scale = 1;     // of notes too tall together
    };
    std::vector<Note> notes;
    float notesAt = 0;       // where their area begins

    std::map<std::string, Assigned<std::string>> strings;
    std::map<std::string, Assigned<const dom::Element*>> running;
    std::map<std::string, int, std::less<>> counters;
};

/// Cuts [from, to] of `flow`, laid out `width` wide, into pages called `name`,
/// put after those in `sheets`.
void paginate(const Flow& flow, float from, float to, float width, const std::string& name, Side side,
              const std::function<PageStyle(const PageKind&)>& styleOf, std::vector<Sheet>& sheets);

} // namespace bro::pdf::write
