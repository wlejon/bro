#include "dom/paged_content.h"

#include "dom/document.h"
#include "dom/element.h"
#include "layout/counter_style.h"

#include <algorithm>
#include <cctype>

namespace bro::dom {

namespace {

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

// The arguments between the commas that are in no parentheses and no string.
std::vector<std::string_view> arguments(std::string_view s) {
    std::vector<std::string_view> out;
    size_t from = 0;
    int depth = 0;
    char quote = 0;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || (s[i] == ',' && depth == 0 && !quote)) {
            out.push_back(trim(s.substr(from, i - from)));
            from = i + 1;
        } else if (quote) {
            if (s[i] == '\\') ++i;
            else if (s[i] == quote) quote = 0;
        } else if (s[i] == '"' || s[i] == '\'') {
            quote = s[i];
        } else if (s[i] == '(') {
            ++depth;
        } else if (s[i] == ')') {
            --depth;
        }
    }
    return out;
}

std::string_view unquoted(std::string_view s) {
    if (s.size() >= 2 && (s.front() == '"' || s.front() == '\'') && s.back() == s.front()) return s.substr(1, s.size() - 2);
    return s;
}

// The inside of `name(...)`; false when `s` is not that.
bool called(std::string_view s, std::string_view name, std::string_view& inside) {
    if (s.size() < name.size() + 2 || s.substr(0, name.size()) != name || s[name.size()] != '(' || s.back() != ')') return false;
    inside = trim(s.substr(name.size() + 1, s.size() - name.size() - 2));
    return true;
}

// The id a target names: "#id", url(#id) or attr(href url).
std::string targetId(const Element* el, std::string_view target) {
    std::string held;
    std::string_view inside;
    if (called(target, "attr", inside)) {
        held = el->getAttribute(std::string(inside.substr(0, inside.find_first_of(" \t\n"))));
        target = trim(held);
    } else if (called(target, "url", inside)) {
        target = unquoted(inside);
    } else {
        target = unquoted(target);
    }
    const size_t hash = target.find('#');
    return hash == std::string_view::npos ? std::string() : std::string(target.substr(hash + 1));
}

std::string oneLine(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (!std::isspace(static_cast<unsigned char>(c))) out += c;
        else if (!out.empty() && out.back() != ' ') out += ' ';
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

} // namespace

std::string_view pagedRole(const Element* el) {
    const auto& style = el->computedStyle();
    const auto it = style.find(kPagedRole);
    return it == style.end() ? std::string_view() : std::string_view(it->second);
}

void computePagedRole(htmlayout::css::ComputedStyle& style, const PagedContent* paged) {
    const auto makeBlock = [&style] {
        const auto display = style.find("display");
        if (display == style.end() || display->second == "inline" || display->second == "inline-block" ||
            display->second == "contents")
            style["display"] = "block";
    };
    std::string role, right = "0px";
    if (const auto it = style.find("float"); it != style.end()) {
        if (it->second == "footnote") {
            it->second = "none";
            role = "footnote";
        } else if (it->second == "top" || it->second == "bottom" || it->second == "snap-block") {
            const std::string edge = std::exchange(it->second, "none");
            style[kPageFloat] = edge;
            makeBlock();
        }
    }
    if (const auto it = style.find("position"); it != style.end()) {
        std::string_view name;
        if (called(trim(it->second), "running", name)) {
            role = "running " + std::string(name);
            if (paged)
                if (const auto inset = paged->insets.find(name); inset != paged->insets.end())
                    right = std::to_string(inset->second) + "px";
            it->second = "static";
        }
    }
    if (role.empty() || !paged) return;
    style[kPagedRole] = role;
    style["position"] = "fixed";
    style["top"] = "0px";
    style["left"] = "0px";
    style["right"] = right;
    style["bottom"] = "auto";
    makeBlock();
}

std::string targetContent(Document& doc, const Element* el, std::string_view function, std::string_view args,
                          const PagedContent& paged) {
    const std::vector<std::string_view> a = arguments(args);
    const std::string id = targetId(el, a[0]);
    if (id.empty()) return {};
    const auto arg = [&](size_t i) { return i < a.size() ? a[i] : std::string_view(); };

    if (function == "target-text") {
        Element* target = doc.getElementById(id);
        if (!target) return {};
        const std::string_view what = arg(1);
        if (what == "before" || what == "after") return target->pseudoContent(std::string(what));
        std::string text = oneLine(target->textContent());
        if (what == "first-letter") {
            size_t end = text.empty() ? 0 : 1;
            while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) ++end;
            text.resize(end);
        }
        return text;
    }

    const std::string name(arg(1));
    const bool several = function == "target-counters";
    const std::string_view style = arg(several ? 3 : 2);
    if (name == "pages") return htmlayout::layout::counterText(paged.pageCount, style);
    if (name == "page") {
        const auto at = paged.pages.find(id);
        return at == paged.pages.end() ? std::string() : htmlayout::layout::counterText(at->second, style);
    }
    const auto at = paged.targets.find(id);
    if (at == paged.targets.end()) return {};
    const auto values = at->second.find(name);
    if (values == at->second.end() || values->second.empty()) return {};
    if (!several) return htmlayout::layout::counterText(static_cast<int>(values->second.back()), style);
    std::string out;
    for (const long v : values->second) {
        if (!out.empty()) out += unquoted(arg(2));
        out += htmlayout::layout::counterText(static_cast<int>(v), style);
    }
    return out;
}

void holdWidth(PagedContent& paged, const Element* el, const std::string& which, const std::string& text,
               htmlayout::css::ComputedStyle& style) {
    const auto valueOf = [](const htmlayout::css::ComputedStyle& s, const char* name) {
        const auto it = s.find(name);
        return it == s.end() ? std::string() : it->second;
    };
    const std::string display = valueOf(style, "display");
    if (!paged.advance || !(display.empty() || display.starts_with("inline"))) return;
    const float now = paged.advance(text, style);
    const auto [at, added] = paged.widest.try_emplace({el, which}, now);
    if (added && el->hasPseudo(which)) at->second = std::max(at->second, paged.advance(el->pseudoContent(which), style));
    at->second = std::max(at->second, now);
    if (at->second - now < 0.01f) return;
    const char* const after = valueOf(el->computedStyle(), "direction") == "rtl" ? "margin-left" : "margin-right";
    const std::string own = valueOf(style, after), room = std::to_string(at->second - now) + "px";
    style[after] = own.empty() || own == "0" || own == "0px" || own == "auto" ? room : "calc(" + own + " + " + room + ")";
}

std::string leaderText(std::string_view args) {
    const std::string_view what = trim(args);
    const std::string_view text = what == "dotted" ? std::string_view(". ")
                                  : what == "solid" ? std::string_view("_")
                                  : what == "space" ? std::string_view(" ")
                                                    : unquoted(what);
    std::string out;
    for (const char c : text) {
        if (c == ' ') out += "\xC2\xA0";
        else out += c;
    }
    return out;
}

} // namespace bro::dom
