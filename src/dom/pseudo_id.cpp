#include "dom/pseudo_id.h"

#include <deque>
#include <unordered_map>

namespace bro::dom {

namespace {

struct Names {
    std::deque<std::string> texts;  // by id, from FirstViewTransition; addresses never move
    std::unordered_map<std::string, uint32_t> ids;
};

Names& names() {
    static auto* n = new Names();
    return *n;
}

PseudoId idOf(std::string text) {
    Names& n = names();
    if (auto it = n.ids.find(text); it != n.ids.end()) return static_cast<PseudoId>(it->second);
    const uint32_t id = static_cast<uint32_t>(PseudoId::FirstViewTransition) + static_cast<uint32_t>(n.texts.size());
    n.texts.push_back(text);
    n.ids.emplace(std::move(text), id);
    return static_cast<PseudoId>(id);
}

}  // namespace

const char* pseudoName(PseudoId p) {
    if (p == PseudoId::Before) return "::before";
    if (p == PseudoId::After) return "::after";
    if (!isViewTransitionPseudo(p)) return "";
    const Names& n = names();
    const size_t i = static_cast<uint32_t>(p) - static_cast<uint32_t>(PseudoId::FirstViewTransition);
    return i < n.texts.size() ? n.texts[i].c_str() : "";
}

PseudoId viewTransitionPseudo(std::string_view part, std::string_view name) {
    std::string text = "::";
    text += part;
    if (!name.empty()) {
        text += '(';
        text += name;
        text += ')';
    }
    return idOf(std::move(text));
}

PseudoId viewTransitionPseudo(std::string_view text) {
    if (!text.starts_with("::view-transition")) return PseudoId::None;
    text.remove_prefix(2);
    if (text == "view-transition") return viewTransitionPseudo(text, {});
    const size_t open = text.find('(');
    if (open == std::string_view::npos || text.back() != ')') return PseudoId::None;
    const std::string_view part = text.substr(0, open);
    if (part != "view-transition-group" && part != "view-transition-image-pair" &&
        part != "view-transition-old" && part != "view-transition-new")
        return PseudoId::None;
    std::string_view name = text.substr(open + 1, text.size() - open - 2);
    while (!name.empty() && name.front() == ' ') name.remove_prefix(1);
    while (!name.empty() && name.back() == ' ') name.remove_suffix(1);
    // A name alone: `*` and classes select, they do not name one.
    if (name.empty() || name == "*" || name.find_first_of(" .()") != std::string_view::npos) return PseudoId::None;
    return viewTransitionPseudo(part, name);
}

} // namespace bro::dom
