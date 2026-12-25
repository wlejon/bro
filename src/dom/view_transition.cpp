#include "dom/view_transition.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/web_animations.h"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <utility>

namespace bro::dom {

namespace {

struct Active {
    const Document* doc;
    std::vector<std::string> types;
};

std::mutex& activeMutex() {
    static auto* m = new std::mutex();
    return *m;
}

// (One page animates at a time, so the list is empty or one long. Under
// activeMutex.)
std::vector<Active>& active() {
    static auto* list = new std::vector<Active>();
    return *list;
}

void rematch(Document* doc) {
    if (Element* root = doc->documentElement()) root->markPaintDirty();
}

// An id as the inside of ::view-transition-group(): one identifier.
std::string nameFromId(const std::string& id) {
    std::string out = "-ua-auto-";
    for (const char c : id) {
        const auto u = static_cast<unsigned char>(c);
        out += std::isalnum(u) || u >= 0x80 || c == '-' || c == '_' ? c : '_';
    }
    return out;
}

const std::string& valueOf(const Element* el, std::string_view prop) {
    static const std::string none;
    const auto& style = el->computedStyle();
    const auto it = style.find(prop);
    return it == style.end() ? none : it->second;
}

}  // namespace

void setActiveViewTransition(Document* doc, std::vector<std::string> types) {
    if (!doc) return;
    {
        std::lock_guard<std::mutex> lock(activeMutex());
        auto& list = active();
        const auto it = std::find_if(list.begin(), list.end(), [doc](const Active& a) { return a.doc == doc; });
        if (it == list.end()) list.push_back({doc, std::move(types)});
        else if (it->types == types) return;
        else it->types = std::move(types);
    }
    rematch(doc);
}

void clearActiveViewTransition(Document* doc) {
    if (!hasActiveViewTransition(doc)) return;
    forgetActiveViewTransition(doc);
    rematch(doc);
}

void forgetActiveViewTransition(const Document* doc) {
    std::lock_guard<std::mutex> lock(activeMutex());
    std::erase_if(active(), [doc](const Active& a) { return a.doc == doc; });
}

bool hasActiveViewTransition(const Document* doc) {
    std::lock_guard<std::mutex> lock(activeMutex());
    for (const Active& a : active())
        if (a.doc == doc) return true;
    return false;
}

bool activeViewTransitionHasType(const Document* doc, std::string_view type) {
    std::lock_guard<std::mutex> lock(activeMutex());
    for (const Active& a : active())
        if (a.doc == doc) return std::find(a.types.begin(), a.types.end(), type) != a.types.end();
    return false;
}

std::string viewTransitionNameOf(const Element* el) {
    const std::string& v = valueOf(el, "view-transition-name");
    if (v.empty() || v == "none") return {};
    if (v == "auto" || v == "match-element") {
        if (v == "auto" && !el->id().empty()) return nameFromId(el->id());
        return "-ua-match-" + std::to_string(el->nodeId());
    }
    return v;
}

std::vector<std::string> viewTransitionClassesOf(const Element* el) {
    std::vector<std::string> out;
    const std::string& v = valueOf(el, "view-transition-class");
    if (v == "none") return out;
    for (size_t i = 0; i < v.size();) {
        const size_t from = v.find_first_not_of(" \t\n", i);
        if (from == std::string::npos) break;
        const size_t to = std::min(v.find_first_of(" \t\n", from), v.size());
        out.push_back(v.substr(from, to - from));
        i = to;
    }
    return out;
}

std::string viewTransitionOuterOf(const Element* el, const std::unordered_map<const Element*, std::string>& taking) {
    const std::string& chosen = valueOf(el, "view-transition-group");
    const bool byName = !chosen.empty() && chosen != "normal" && chosen != "contain" && chosen != "nearest";
    std::string containing;
    for (const Element* up = el->layoutParent(); up; up = up->layoutParent()) {
        const auto it = taking.find(up);
        if (it == taking.end()) continue;
        if (chosen == "nearest" || (byName && it->second == chosen)) return it->second;
        if (containing.empty() && valueOf(up, "view-transition-group") == "contain") containing = it->second;
    }
    return containing;
}

// --- The animations of the ::view-transition pseudo-elements ---------------

std::vector<uint64_t> WebAnimationManager::viewTransitionAnimations(const Element* root) const {
    std::vector<uint64_t> out;
    const auto range = byElem_.equal_range(root);
    for (auto it = range.first; it != range.second; ++it) {
        const WebAnimation* a = find(it->second);
        if (a && a->elem == root && isViewTransitionPseudo(a->pseudo)) out.push_back(a->id);
    }
    return out;
}

void WebAnimationManager::dropViewTransition(const Element* root) {
    for (const uint64_t id : viewTransitionAnimations(root)) {
        WebAnimation* a = find(id);
        if (!a) continue;
        // One cut short is cancelled. One that ended keeps its end, but its
        // fill is not for the next transition's pseudo-element of that name.
        if (a->state == WebAnimState::Running || a->state == WebAnimState::Paused) {
            cancelFromMarkup(id);
        } else {
            a->replaceState = WebAnimReplaceState::Removed;
            disownFromMarkup(id);
        }
    }
}

} // namespace bro::dom
