// Named access on the window (HTML §7.2.2.3): `<div id=subject>` is the global
// `subject`, and so is `<form name=subject>`; a frame's name is its window, and
// several elements of one name are a collection. bronze asks here only when a
// global is nowhere else, on the global object or its prototypes, so an
// ordinary global pays nothing; and a name no element has is remembered as
// absent until an element takes it.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_html_interfaces.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"

#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host {

namespace {

// Worker threads run scripts too, and have no document.
thread_local bool t_pageThread = false;

// Names bronze was told are absent for good. Past the bound every new id is
// taken for one of them.
constexpr size_t kMaxMissed = 4096;
thread_local std::unordered_set<std::string> t_missed;

// The document's elements called `name`, in tree order: by id any, by name
// those HTML lets a name put on the window.
std::vector<dom::Element*> namedObjects(dom::Document* doc, const std::string& name) {
    std::vector<dom::Element*> out;
    std::vector<dom::Node*> stack;
    if (doc->documentElement()) stack.push_back(doc->documentElement());
    while (!stack.empty()) {
        dom::Node* n = stack.back();
        stack.pop_back();
        if (n->nodeType() != dom::NodeType::Element) continue;
        auto* el = static_cast<dom::Element*>(n);
        const bool named = el->getAttribute("name") == name &&
                           (dom::isHtmlTag(el, "EMBED") || dom::isHtmlTag(el, "FORM") || dom::isHtmlTag(el, "IMG") ||
                            dom::isHtmlTag(el, "OBJECT") || dom::isHtmlTag(el, "IFRAME"));
        if (named || el->id() == name) out.push_back(el);
        const auto& kids = el->childNodes();
        for (size_t i = kids.size(); i-- > 0;) stack.push_back(kids[i]);
    }
    return out;
}

ev::NamedGlobal namedGlobal(std::string_view name) {
    ev::NamedGlobal out;
    out.value = ev::undefined();
    if (!t_pageThread || name.empty()) return out;
    dom::Document* doc = currentHostDocument();
    const std::string id(name);
    const bool byName = dom::nameEverGiven(id);
    if (!doc || (!byName && !doc->hasIdCandidate(id))) {
        if (t_missed.size() < kMaxMissed) t_missed.insert(id);
        return out;
    }
    // Detached elements keep their claim on an id and may be inserted at any
    // time without notice.
    out.settled = false;
    if (byName) {
        const std::vector<dom::Element*> found = namedObjects(doc, id);
        if (found.empty()) return out;
        out.found = true;
        // A frame is named by its window.
        for (dom::Element* el : found) {
            if (!dom::isHtmlTag(el, "IFRAME") || el->getAttribute("name") != id) continue;
            const ev::Persistent frame(hostElementValue(el));
            out.value = ev::getProperty(frame.get(), "contentWindow");
            if (ev::isObject(out.value)) return out;
        }
        if (found.size() == 1) {
            out.value = hostElementValue(found.front());
        } else {
            out.value = makeLiveCollection([doc, id] {
                return dom::Document::isLiveDocument(doc) ? namedObjects(doc, id) : std::vector<dom::Element*>();
            });
        }
        return out;
    }
    if (dom::Element* el = doc->getElementById(id)) {
        out.value = hostElementValue(el);
        out.found = true;
    }
    return out;
}

void onNewId(const std::string& id) {
    if (!t_pageThread || t_missed.empty()) return;
    if (t_missed.size() < kMaxMissed && t_missed.erase(id) == 0) return;
    if (t_missed.size() >= kMaxMissed) t_missed.clear();
    ev::forgetAbsentGlobals();
}

}  // namespace

void installNamedAccess() {
    t_pageThread = true;
    ev::setNamedGlobalHook(&namedGlobal);
    dom::Document::setNewIdHook(&onNewId);
}

}  // namespace bro::bronze_host
