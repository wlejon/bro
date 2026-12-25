// What an element's generated boxes hold: ::before and ::after, and a
// footnote's ::footnote-call.

#include "dom/element.h"

#include <memory>
#include <string>
#include <utility>

namespace bro::dom {

htmlayout::layout::LayoutBox& Element::pseudoBoxMut(const std::string& which) {
    static htmlayout::layout::LayoutBox empty;
    if (which == "footnote-call" && hasFootnoteCall()) return rare_->pseudo->call->box;
    if (which != "before" && which != "after") return empty;
    auto& p = ensurePseudo();
    return which == "before" ? p.beforeBox : p.afterBox;
}

void Element::setPseudo(const std::string& which, std::string content, htmlayout::css::ComputedStyle style) {
    if (which != "before" && which != "after" && which != "footnote-call") return;
    auto& p = ensurePseudo();
    notePaintChanged();
    if (which == "before") {
        p.beforeContent = std::move(content);
        p.beforeStyle = std::move(style);
        p.beforeActive = true;
    } else if (which == "after") {
        p.afterContent = std::move(content);
        p.afterStyle = std::move(style);
        p.afterActive = true;
    } else {
        if (!p.call) {
            p.call = std::make_unique<PseudoData::Call>();
            ++s_footnoteCallEpoch;
            ++s_footnoteCalls;
        }
        p.call->content = std::move(content);
        p.call->style = std::move(style);
    }
}

void Element::clearPseudo(const std::string& which) {
    if (!rare_ || !rare_->pseudo) return;
    notePaintChanged();
    auto& p = *rare_->pseudo;
    if (which == "before") {
        p.beforeContent.clear();
        p.beforeStyle.clear();
        p.beforeActive = false;
    } else if (which == "after") {
        p.afterContent.clear();
        p.afterStyle.clear();
        p.afterActive = false;
    } else if (which == "footnote-call" && p.call) {
        p.call.reset();
        ++s_footnoteCallEpoch;
        --s_footnoteCalls;
    }
    // Release the block once no pseudo is live, so a transient one does not
    // leave the heap footprint attached to the element forever.
    if (!p.beforeActive && !p.afterActive && !p.parts[0] && !p.parts[1] && !p.call) rare_->pseudo.reset();
}

} // namespace bro::dom
