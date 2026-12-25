#include "layout/image_map.h"

#include "dom/control_state.h"
#include "dom/element.h"

#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <utility>

namespace bro::layout {

namespace {

std::string lowered(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

const dom::Element* elementOf(const dom::Node* n) {
    return n && n->nodeType() == dom::NodeType::Element ? static_cast<const dom::Element*>(n) : nullptr;
}

// The first <map> of that id or name under `n`, in tree order.
const dom::Element* findMap(const dom::Node* n, const std::string& name) {
    if (const dom::Element* el = elementOf(n)) {
        const std::string& tag = el->tagName();
        if ((tag == "MAP" || tag == "map") && (el->getAttribute("name") == name || el->getAttribute("id") == name))
            return el;
    }
    for (const dom::Node* c : n->childNodes())
        if (const dom::Element* found = findMap(c, name)) return found;
    return nullptr;
}

bool contains(const dom::Element* area, double x, double y, double width, double height) {
    const std::string shape = lowered(area->getAttribute("shape"));
    if (shape == "default") return x >= 0 && y >= 0 && x < width && y < height;
    std::vector<double> c = parseAreaCoords(area->getAttribute("coords"));
    if (shape == "circle" || shape == "circ") {
        if (c.size() < 3 || !(c[2] > 0)) return false;
        const double dx = x - c[0], dy = y - c[1];
        return dx * dx + dy * dy <= c[2] * c[2];
    }
    if (shape == "poly" || shape == "polygon") {
        const size_t points = c.size() / 2;
        if (points < 3) return false;
        bool inside = false;
        for (size_t i = 0, j = points - 1; i < points; j = i++) {
            const double xi = c[2 * i], yi = c[2 * i + 1], xj = c[2 * j], yj = c[2 * j + 1];
            if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi) inside = !inside;
        }
        return inside;
    }
    // A rectangle, which is what a missing or unknown shape is too.
    if (c.size() < 4) return false;
    if (c[0] > c[2]) std::swap(c[0], c[2]);
    if (c[1] > c[3]) std::swap(c[1], c[3]);
    return x >= c[0] && y >= c[1] && x < c[2] && y < c[3];
}

const dom::Element* findArea(const dom::Node* n, double x, double y, double width, double height) {
    for (const dom::Node* c : n->childNodes()) {
        const dom::Element* el = elementOf(c);
        if (!el) continue;
        if ((el->tagName() == "AREA" || el->tagName() == "area") && contains(el, x, y, width, height)) return el;
        if (const dom::Element* found = findArea(c, x, y, width, height)) return found;
    }
    return nullptr;
}

}  // namespace

std::vector<double> parseAreaCoords(std::string_view s) {
    const auto separates = [](char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == ',' || c == ';';
    };
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    std::vector<double> out;
    size_t i = 0;
    while (i < s.size() && separates(s[i])) ++i;
    while (i < s.size()) {
        // What comes before a number is passed over.
        while (i < s.size() && !separates(s[i]) && !digit(s[i]) && s[i] != '.' && s[i] != '-') ++i;
        const size_t from = i;
        while (i < s.size() && !separates(s[i])) ++i;
        // The number at its start; 0 when there is none.
        const std::string_view word = s.substr(from, i - from);
        size_t n = !word.empty() && word[0] == '-' ? 1 : 0;
        while (n < word.size() && digit(word[n])) ++n;
        if (n + 1 < word.size() && word[n] == '.' && digit(word[n + 1]))
            for (++n; n < word.size() && digit(word[n]);) ++n;
        if (n > 0 && n < word.size() && (word[n] == 'e' || word[n] == 'E')) {
            size_t e = n + 1;
            if (e < word.size() && (word[e] == '-' || word[e] == '+')) ++e;
            if (e < word.size() && digit(word[e])) {
                while (e < word.size() && digit(word[e])) ++e;
                n = e;
            }
        }
        const double v = std::strtod(std::string(word.substr(0, n)).c_str(), nullptr);
        out.push_back(std::isfinite(v) ? v : 0.0);
        while (i < s.size() && separates(s[i])) ++i;
    }
    return out;
}

dom::Element* imageMapArea(const dom::Element* img, double x, double y, double width, double height) {
    if (!img || !img->hasAttribute("usemap")) return nullptr;
    const std::string& use = img->getAttribute("usemap");
    const size_t hash = use.find('#');
    if (hash == std::string::npos || hash + 1 == use.size()) return nullptr;
    const dom::Node* root = dom::treeRootOf(img);
    const dom::Element* map = root ? findMap(root, use.substr(hash + 1)) : nullptr;
    return map ? const_cast<dom::Element*>(findArea(map, x, y, width, height)) : nullptr;
}

}  // namespace bro::layout
