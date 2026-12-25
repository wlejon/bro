#pragma once

// The pages of a document that is laid out on the screen, as print() would cut
// it: by the same flow and the same rules (paginate.h). After a change only the
// blocks that are other ones are measured again.

#include "dom/node_handle.h"
#include "pdf/write/page_css.h"
#include "pdf/write/paginate.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bro::dom {
class Element;
class Node;
}  // namespace bro::dom

namespace bro::pdf::write {

class ScreenPages {
public:
    using Elements = std::unordered_set<const dom::Element*>;
    using Notes = std::unordered_map<const dom::Element*, float>;

    /// Which pages an update made other ones: [from, to) of those there are
    /// now. Those before are as they were and begin at the same places in the
    /// text, and so are and do those after, `moved` px further down.
    struct Change {
        size_t from = 0, to = 0;
        float moved = 0;
    };

    /// What the pages are like from now on; everything is measured anew.
    void setRules(PageRules rules, const PageDefaults& defaults);

    /// Cuts `root`, whose layout is up to date, into pages. `gaps` are the
    /// elements that hold the pages apart, and `notes` the calls of footnotes
    /// with how high each note is.
    Change update(dom::Element* root, Elements gaps, Notes notes);

    const std::vector<Sheet>& sheets() const { return sheets_; }
    const Flow& flow() const { return flow_; }

    /// A place in the text: before the byte `offset` of a text node; an element
    /// that is taken whole or has nothing in it, `offset` being 0; or the end
    /// of one, after its last child.
    struct Place {
        const dom::Node* node = nullptr;
        int offset = 0;
    };
    /// Where sheet `i` began at the last update; none on a blank one, or when
    /// that node is no more.
    std::optional<Place> beginning(size_t i) const;

    /// The sheet that a place in `root` is on; none where there are no sheets
    /// or `node` is not shown in it.
    std::optional<size_t> sheetOf(const dom::Element* root, Place place) const;

private:
    struct Beginning {
        dom::NodeHandle<dom::Node> node;
        const dom::Node* is = nullptr;   // the same one, only to be compared
        uint32_t id = 0;
        int offset = 0;
    };
    const PageStyle& styleOf(const PageKind& kind);

    std::optional<PageRules> rules_;
    PageDefaults defaults_;
    std::map<std::tuple<std::string, bool, bool, bool>, PageStyle> styles_;
    FlowCache cache_;
    Elements gaps_;
    Flow flow_;
    std::vector<Sheet> sheets_;
    std::vector<Beginning> beginnings_;              // of each sheet
    std::vector<std::pair<float, size_t>> starts_;   // of the sheets that are not blank, in order
};

}  // namespace bro::pdf::write
