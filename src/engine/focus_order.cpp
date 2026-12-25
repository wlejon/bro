#include "engine/focus_order.h"

#include "dom/document.h"
#include "dom/element.h"
#include "layout/form_control.h"
#include "layout/svg_common.h"
#include "util/string_utils.h"

#include <algorithm>
#include <limits>

namespace bro::engine {

namespace {

std::string styleOf(const dom::Element* el, const char* property) {
    const auto it = el->computedStyle().find(property);
    return it == el->computedStyle().end() ? std::string() : it->second;
}

bool inTabOrder(dom::Document& document, dom::Element* el, dom::Element* from) {
    if (el->hasAttribute("disabled") || styleOf(el, "visibility") == "hidden" || document.isInert(el)) return false;
    const std::string tag = util::toLower(el->tagName());
    // Focus does not go into a frame; a player is one stop, if it has controls.
    const bool player = (tag == "audio" || tag == "video") && !el->hasAttribute("controls");
    if (tag == "iframe" || tag == "appview" || player) return el->hasAttribute("tabindex") && layout::tabIndex(el) >= 0;
    if (tag == "input" && util::toLower(el->getAttribute("type")) == "hidden") return false;
    if (tag == "remoteview") return true;
    if (el->hasAttribute("contenteditable") && !el->hasAttribute("tabindex")) return util::toLower(el->getAttribute("contenteditable")) != "false";
    if (layout::tabIndex(el) < 0) return false;
    if (!layout::isRadioInput(el)) return true;
    // A group is one stop: where focus is in it, else its picked radio, else its first.
    const std::vector<dom::Element*> group = layout::radioGroup(el);
    if (std::find(group.begin(), group.end(), from) != group.end()) return el == from;
    if (dom::Element* picked = layout::checkedRadioInGroup(el); picked && !picked->hasAttribute("disabled")) return el == picked;
    const auto first = std::find_if(group.begin(), group.end(), [](dom::Element* r) { return !r->hasAttribute("disabled"); });
    return first != group.end() && *first == el;
}

struct Walked {
    std::vector<dom::Element*> stops;  // in document order
    size_t before = 0;                 // of them, how many come before `from`
    bool found = false;
};

void walk(dom::Document& document, dom::Element* el, dom::Element* from, Walked& out) {
    if (el == from) {
        out.before = out.stops.size();
        out.found = true;
    }
    if (el->hasAttribute("inert") || styleOf(el, "display") == "none" || styleOf(el, "-x-flow-collapse") == "collapse") return;
    // Gradients, <defs> and their like are not drawn, nor what is in them.
    if (el->ns() == dom::Element::Namespace::SVG && layout::svgcommon::isNonRendered(util::toLower(el->tagName()))) return;
    if (inTabOrder(document, el, from)) out.stops.push_back(el);
    el->forEachComposedChild([&](dom::Element* child) { walk(document, child, from, out); });
}

int rank(const dom::Element* el) {
    const int t = layout::tabIndex(el);
    return t > 0 ? t : std::numeric_limits<int>::max();
}

}  // namespace

std::vector<dom::Element*> tabStops(dom::Document& document) {
    Walked w;
    if (dom::Element* root = document.documentElement()) walk(document, root, document.activeElement(), w);
    std::stable_sort(w.stops.begin(), w.stops.end(), [](dom::Element* a, dom::Element* b) { return rank(a) < rank(b); });
    return std::move(w.stops);
}

dom::Element* nextTabStop(dom::Document& document, dom::Element* from, bool reverse) {
    Walked w;
    if (dom::Element* root = document.documentElement()) walk(document, root, from, w);
    if (w.stops.empty()) return nullptr;
    const bool isStop = w.found && w.before < w.stops.size() && w.stops[w.before] == from;
    // From something focused that is no stop itself, on from its place in the document.
    if (w.found && !isStop && from != document.body() && from != document.documentElement()) {
        if (!reverse) return w.before < w.stops.size() ? w.stops[w.before] : w.stops.front();
        return w.before > 0 ? w.stops[w.before - 1] : w.stops.back();
    }
    std::vector<dom::Element*>& s = w.stops;
    std::stable_sort(s.begin(), s.end(), [](dom::Element* a, dom::Element* b) { return rank(a) < rank(b); });
    const auto at = isStop ? std::find(s.begin(), s.end(), from) : s.end();
    if (at == s.end()) return reverse ? s.back() : s.front();
    if (reverse) return at == s.begin() ? s.back() : *(at - 1);
    return at + 1 == s.end() ? s.front() : *(at + 1);
}

dom::Element* neighbourRadio(dom::Element* radio, bool forward) {
    if (!layout::isRadioInput(radio)) return nullptr;
    const std::vector<dom::Element*> group = layout::radioGroup(radio);
    const size_t n = group.size();
    const size_t at = static_cast<size_t>(std::find(group.begin(), group.end(), radio) - group.begin());
    if (at == n) return nullptr;
    for (size_t k = 1; k < n; ++k) {
        dom::Element* r = group[forward ? (at + k) % n : (at + n - k) % n];
        if (!r->hasAttribute("disabled") && styleOf(r, "display") != "none") return r;
    }
    return nullptr;
}

}  // namespace bro::engine
