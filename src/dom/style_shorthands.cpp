#include "dom/style_shorthands.h"

#include "dom/style_proxy.h"

#include "css/properties.h"
#include "css/value_functions.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <iterator>
#include <optional>
#include <unordered_map>
#include <vector>

namespace bro::dom {

namespace {

// (expandShorthand also answers for older names and logical ones, each of
// which is a declaration of its own here.)
constexpr std::string_view kShorthands[] = {
    "all",
    "margin", "padding", "inset", "border", "border-top", "border-right", "border-bottom", "border-left",
    "border-width", "border-style", "border-color", "border-radius", "border-image", "outline", "background", "mask",
    "font", "list-style", "text-decoration", "text-emphasis", "overflow", "gap", "flex", "flex-flow", "columns",
    "column-rule", "place-content", "place-items", "place-self", "grid", "grid-area", "grid-column", "grid-row",
    "grid-template", "transition", "animation"};

const std::vector<std::string>& longhandsOf(const std::string& name) {
    static const std::vector<std::string> kNone;
    if (std::find(std::begin(kShorthands), std::end(kShorthands), name) == std::end(kShorthands)) return kNone;
    thread_local std::unordered_map<std::string, std::vector<std::string>> known;
    const auto [it, isNew] = known.try_emplace(name);
    if (isNew)
        for (const auto& e : htmlayout::css::expandShorthand(name, "unset"))
            if (e.property != name) it->second.push_back(e.property);
    return it->second;
}

bool holds(const std::vector<std::string>& list, const std::string& name) {
    return std::find(list.begin(), list.end(), name) != list.end();
}

std::string withPriority(std::string value, bool important) {
    return important ? value + " !important" : value;
}

bool isWideKeyword(const std::string& v) {
    return v == "inherit" || v == "initial" || v == "unset" || v == "revert" || v == "revert-layer" || v == "revert-rule";
}

// The longhands of the shorthands written as one to four sides (top, right,
// bottom, left) or as one or two values.
std::vector<std::string> partsOf(const std::string& name) {
    static constexpr std::array<const char*, 4> kSides = {"top", "right", "bottom", "left"};
    std::vector<std::string> out;
    if (name == "margin" || name == "padding")
        for (const char* side : kSides) out.push_back(name + "-" + side);
    else if (name == "inset")
        for (const char* side : kSides) out.push_back(side);
    else if (name == "border-width" || name == "border-style" || name == "border-color")
        for (const char* side : kSides) out.push_back("border-" + std::string(side) + name.substr(6));
    else if (name == "overflow")
        out = {"overflow-x", "overflow-y"};
    else if (name == "gap")
        out = {"row-gap", "column-gap"};
    return out;
}

// What `name` is by its own declaration, or else by a shorthand's.
std::string valueOf(const StringFlatMap& declared, const std::string& name) {
    const auto it = declared.find(name);
    return it != declared.end() ? it->second : valueByShorthands(declared, name);
}

std::string assembled(const StringFlatMap& declared, const std::string& name) {
    std::vector<std::string> v;
    size_t important = 0;
    for (const std::string& part : partsOf(name)) {
        std::string value = valueOf(declared, part);
        important += StyleProxy::splitImportant(value) ? 1 : 0;
        if (value.empty() || htmlayout::css::hasValueFunctions(value)) return {};
        v.push_back(std::move(value));
    }
    if (v.empty() || (important != 0 && important != v.size())) return {};
    const bool same = std::all_of(v.begin(), v.end(), [&](const std::string& s) { return s == v[0]; });
    if (!same && std::any_of(v.begin(), v.end(), isWideKeyword)) return {};
    // A side left out is the one across from it, and right is top.
    if (v.size() == 4 && v[3] == v[1]) v.pop_back();
    if (v.size() == 3 && v[2] == v[0]) v.pop_back();
    if (v.size() == 2 && v[1] == v[0]) v.pop_back();
    std::string out = v[0];
    for (size_t i = 1; i < v.size(); ++i) out += " " + v[i];
    return withPriority(std::move(out), important != 0);
}

}  // namespace

bool shorthandCovers(const std::string& shorthand, const std::string& name) {
    if (shorthand == name) return false;
    const auto& wide = longhandsOf(shorthand);
    if (wide.empty()) return false;
    if (holds(wide, name)) return true;
    const auto& narrow = longhandsOf(name);
    return !narrow.empty() && std::all_of(narrow.begin(), narrow.end(), [&](const std::string& l) { return holds(wide, l); });
}

bool shorthandOverridden(const StringFlatMap& declared, const std::string& name) {
    if (longhandsOf(name).empty()) return false;
    return std::any_of(declared.begin(), declared.end(), [&](const auto& d) { return shorthandCovers(name, d.first); });
}

std::string valueByShorthands(const StringFlatMap& declared, const std::string& name) {
    if (!longhandsOf(name).empty()) return assembled(declared, name);
    std::string out;
    bool outImportant = false;
    for (const auto& [key, value] : declared) {
        if (!shorthandCovers(key, name)) continue;
        std::string bare = value;
        const bool important = StyleProxy::splitImportant(bare);
        if (outImportant && !important) continue;
        outImportant = important;
        out.clear();
        if (htmlayout::css::hasValueFunctions(bare)) continue;   // not known before the var() is
        for (auto& e : htmlayout::css::expandShorthand(key, bare))
            if (e.property == name) out = e.value;
    }
    return out.empty() ? out : withPriority(std::move(out), outImportant);
}

bool eraseCovered(StringFlatMap& declared, const std::string& name) {
    std::vector<std::string> gone;
    if (longhandsOf(name).empty()) return false;
    for (const auto& [key, value] : declared)
        if (shorthandCovers(name, key)) gone.push_back(key);
    for (const std::string& key : gone) declared.erase(key);
    return !gone.empty();
}

bool carveFromShorthands(StringFlatMap& declared, const std::string& name) {
    const auto opens = [&](const StringFlatMap::value_type& d) {
        return shorthandCovers(d.first, name) && !htmlayout::css::hasValueFunctions(d.second);
    };
    if (std::none_of(declared.begin(), declared.end(), opens)) return false;
    StringFlatMap left;
    // A later declaration of a name takes the place of an earlier one.
    const auto put = [&left](const std::string& key, std::string value) {
        left.erase(key);
        left[key] = std::move(value);
    };
    for (const auto& d : declared) {
        if (!opens(d)) {
            put(d.first, d.second);
            continue;
        }
        std::string bare = d.second;
        const bool important = StyleProxy::splitImportant(bare);
        for (auto& e : htmlayout::css::expandShorthand(d.first, bare))
            if (e.property != name && !shorthandCovers(name, e.property)) put(e.property, withPriority(e.value, important));
    }
    declared = std::move(left);
    return true;
}

std::string withoutComments(std::string_view css) {
    std::string out;
    out.reserve(css.size());
    char quote = 0;
    for (size_t i = 0; i < css.size(); ++i) {
        const char c = css[i];
        if (c == '\\' && i + 1 < css.size()) {
            out += c;
            out += css[++i];
            continue;
        }
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '/' && i + 1 < css.size() && css[i + 1] == '*') {
            const size_t end = css.find("*/", i + 2);
            if (end == std::string_view::npos) break;
            i = end + 1;
            continue;
        } else if (c == '(' && i >= 3 && std::tolower(static_cast<unsigned char>(css[i - 3])) == 'u' &&
                   std::tolower(static_cast<unsigned char>(css[i - 2])) == 'r' &&
                   std::tolower(static_cast<unsigned char>(css[i - 1])) == 'l') {
            // An address without quotes may have a slash and a star in it.
            const size_t at = css.find_first_not_of(" \t\r\n", i + 1);
            const size_t end = css.find(')', i);
            if (at != std::string_view::npos && end != std::string_view::npos && css[at] != '"' && css[at] != '\'') {
                out += css.substr(i, end - i);
                i = end;
                out += ')';
                continue;
            }
        }
        out += c;
    }
    return out;
}

}  // namespace bro::dom
