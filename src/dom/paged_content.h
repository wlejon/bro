#pragma once

// Generated content that only pages can give (CSS GCPM 3 and Generated Content
// 3): the page a link's target is on, leaders, footnotes and running elements.
// While a document is printed it holds a PagedContent, which the printing fills
// in and lays out again with until nothing in it changes.

#include "css/cascade.h"

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::dom {

class Document;
class Element;

struct PagedContent {
    // The number of the page each id is on, and how many pages there are.
    std::unordered_map<std::string, int> pages;
    int pageCount = 0;

    // A leader() by the element and pseudo-element it is in: what is repeated,
    // how often, and what is left over before it, in px.
    struct Leader {
        std::string text;
        int count = 1;
        float indent = 0;
    };
    std::map<std::pair<const Element*, std::string>, Leader> leaders;

    // The counters where each element with an id begins, outermost first.
    using Counters = std::map<std::string, std::vector<long>>;
    std::map<std::string, Counters> targets;

    // By the name of a running element, how much narrower than the page's
    // content the margin box is that it stands in, px.
    std::map<std::string, float, std::less<>> insets;

    // Set once the numbers have been given out a few times and still move what
    // they count: from then on what says one takes the room of the widest it
    // has said, so that another number moves nothing. How far a text goes.
    std::function<float(const std::string& text, const htmlayout::css::ComputedStyle& style)> advance;
    std::map<std::pair<const Element*, std::string>, float> widest;

    // Whether some content is made from the above.
    bool used = false;
};

// The role an element has on paper apart from the flow: "footnote", "running"
// and its name, or nothing. Set while printing only.
inline constexpr const char* kPagedRole = "-bro-paged";
std::string_view pagedRole(const Element* el);
inline bool isFootnote(const Element* el) { return pagedRole(el) == "footnote"; }

// Of a figure that may stand at an edge of a page, `float: top`, `bottom` or
// `snap-block` as it was said. To the layout it is a block in its place.
inline constexpr const char* kPageFloat = "-bro-page-float";

// `float: footnote` and `position: running(name)` as computed: printed, a box
// out of the flow as wide as the page's content (or its margin box), with its
// role noted; on the screen (`paged` null), neither is anything. Also notes
// kPageFloat.
void computePagedRole(htmlayout::css::ComputedStyle& style, const PagedContent* paged);

// What target-counter(), target-counters() and target-text() in the content of
// `el` say; `args` is what is between the parentheses.
std::string targetContent(Document& doc, const Element* el, std::string_view function, std::string_view args,
                          const PagedContent& paged);

// The room `text` of the pseudo-element `which` leaves of the widest it has
// been (PagedContent::advance), as a margin after it.
void holdWidth(PagedContent& paged, const Element* el, const std::string& which, const std::string& text,
               htmlayout::css::ComputedStyle& style);

// The string a leader() repeats, its spaces made ones no line is broken at.
std::string leaderText(std::string_view args);

} // namespace bro::dom
