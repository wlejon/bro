#pragma once

// What of a document is to be found in its PDF besides the drawing: where its
// links go, where the elements they name are, and its headings, as bookmarks.

#include "gfx/geometry.h"
#include "pdf/write/doc.h"
#include "pdf/write/paginate.h"
#include "pdf/write/tags.h"

#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::dom { class Element; }
namespace htmlayout::layout { struct TextMetrics; }

namespace bro::pdf::write {

/// Calls `visit` with `root` and all that is laid out in it, in document order;
/// what `visit` answers false for is not entered.
template <typename F>
void walkElements(dom::Element* root, F&& visit);

/// How a document's px are put on its sheets.
struct Placing {
    const std::vector<Sheet>& sheets;
    size_t first = 0;             // the sheets laid out as the document now is: from here on
    float left = 0;               // the document's x that is at the content box's left
    float from = 0, to = 0;       // the part of it they show
    const std::map<const dom::Element*, std::string>* labels = nullptr;   // Flow::labels
};

class Marks {
public:
    /// Notes what `root` has in it that is on those sheets. The elements of
    /// `fixed` are on every one; those of `apart` are footnotes, which are where their sheet has them,
    /// and running elements, which are left out.
    void collect(dom::Element* root, htmlayout::layout::TextMetrics& metrics, const Placing& placing,
                 const std::unordered_set<dom::Element*>& fixed, const std::unordered_set<dom::Element*>& apart);

    /// The number of the page each id is on, as counter(page) says it.
    void numbers(const std::vector<Sheet>& sheets, std::unordered_map<std::string, int>& out) const;

    /// The annotations of a sheet, as an array's inside; `pages` are the page
    /// objects. With `tags`, each is made part of the structure.
    std::string annotations(Doc& doc, size_t sheet, const std::vector<Sheet>& sheets, const std::vector<int>& pages,
                            Tags* tags) const;
    /// The bookmarks' object; 0: no headings.
    int outline(Doc& doc, const std::vector<Sheet>& sheets, const std::vector<int>& pages) const;

private:
    struct Place {
        size_t sheet = 0;
        float x = 0, y = 0;       // px from the sheet's top left
    };
    struct Link {
        size_t sheet = 0;
        gfx::Rect box;
        std::string uri, id;      // one of them, or
        const dom::Element* note = nullptr;   // the footnote called
        const dom::Element* of = nullptr;     // the element that is the link
        std::string says;
    };
    struct Heading {
        int level = 1;
        std::string text;
        Place at;
        bool closed = false;      // what is below it is not shown at first
    };

    static std::string destination(const Place& at, const std::vector<Sheet>& sheets, const std::vector<int>& pages);

    std::vector<Link> links_;
    std::map<std::string, Place> places_;
    std::map<const dom::Element*, Place> notes_;
    std::vector<Heading> headings_;
};

} // namespace bro::pdf::write

#include "dom/element.h"

namespace bro::pdf::write {

template <typename F>
void walkElements(dom::Element* root, F&& visit) {
    if (!root) return;
    const auto& style = root->computedStyle();
    const auto display = style.find("display");
    if (display != style.end() && display->second == "none") return;
    if (!visit(root)) return;
    for (dom::Node* child : root->composedChildNodes())
        if (child->nodeType() == dom::NodeType::Element) walkElements(static_cast<dom::Element*>(child), visit);
}

} // namespace bro::pdf::write
