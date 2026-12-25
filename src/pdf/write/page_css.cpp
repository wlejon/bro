#include "pdf/write/page_css.h"

#include "css/properties.h"
#include "layout/formatting_context.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <utility>

namespace bro::pdf::write {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

std::vector<std::string> words(std::string_view s) {
    std::vector<std::string> out;
    std::string word;
    int depth = 0;
    for (const char c : s) {
        if (c == '(') ++depth;
        if (c == ')') --depth;
        if (depth == 0 && std::isspace(static_cast<unsigned char>(c))) {
            if (!word.empty()) out.push_back(std::exchange(word, {}));
        } else {
            word += c;
        }
    }
    if (!word.empty()) out.push_back(word);
    return out;
}

// The text with its comments gone; what is in strings stays.
std::string withoutComments(std::string_view css) {
    std::string out;
    out.reserve(css.size());
    char quote = 0;
    for (size_t i = 0; i < css.size(); ++i) {
        const char c = css[i];
        if (quote) {
            out += c;
            if (c == '\\' && i + 1 < css.size()) out += css[++i];
            else if (c == quote || c == '\n') quote = 0;
        } else if (c == '/' && i + 1 < css.size() && css[i + 1] == '*') {
            const size_t end = css.find("*/", i + 2);
            if (end == std::string_view::npos) break;
            i = end + 1;
            out += ' ';
        } else {
            if (c == '"' || c == '\'') quote = c;
            out += c;
        }
    }
    return out;
}

// The next `prelude { block }` or `prelude ;` from `at` on (no comments in the
// text). `block` is null for the second. False at the end.
bool nextRule(std::string_view css, size_t& at, std::string_view& prelude, std::string_view& block, bool& hasBlock) {
    const size_t from = at;
    char quote = 0;
    int depth = 0, round = 0;
    size_t open = 0;
    for (size_t i = at; i < css.size(); ++i) {
        const char c = css[i];
        if (quote) {
            if (c == '\\') ++i;
            else if (c == quote || c == '\n') quote = 0;
            continue;
        }
        if (c == '\\') {
            ++i;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (depth == 0 && (c == '(' || c == ')')) {
            round = std::max(0, round + (c == '(' ? 1 : -1));
        } else if (c == '{' && round == 0) {
            if (depth++ == 0) open = i;
        } else if (c == '}' && round == 0) {
            if (depth == 0) {
                at = i + 1;   // one too many
                prelude = block = {};
                hasBlock = false;
                return true;
            }
            if (--depth == 0) {
                prelude = trim(css.substr(from, open - from));
                block = css.substr(open + 1, i - open - 1);
                hasBlock = true;
                at = i + 1;
                return true;
            }
        } else if (c == ';' && depth == 0 && round == 0) {
            prelude = trim(css.substr(from, i - from));
            block = {};
            hasBlock = false;
            at = i + 1;
            return true;
        }
    }
    at = css.size();
    if (depth > 0) {   // the end of the sheet closes it
        prelude = trim(css.substr(from, open - from));
        block = css.substr(open + 1);
        hasBlock = true;
        return true;
    }
    prelude = trim(css.substr(from));
    block = {};
    hasBlock = false;
    return !prelude.empty();
}

// "@media print and (...)" as "media" and the rest.
bool atRule(std::string_view prelude, std::string& name, std::string_view& rest) {
    if (prelude.empty() || prelude.front() != '@') return false;
    size_t end = 1;
    while (end < prelude.size() && (std::isalnum(static_cast<unsigned char>(prelude[end])) || prelude[end] == '-')) ++end;
    name = lower(prelude.substr(1, end - 1));
    rest = trim(prelude.substr(end));
    return true;
}

void lay(Declarations& on, const Declarations& over) {
    for (const auto& [name, value] : over) on.insert_or_assign(name, value);
}

} // namespace

std::string keyword(const Declarations& d, std::string_view name, std::string_view fallback) {
    const auto it = d.find(name);
    return it == d.end() ? std::string(fallback) : lower(trim(it->second));
}

bool lengthPx(std::string_view text, float whole, float fontSize, float& out) {
    text = trim(text);
    const std::string s(text);
    char* end = nullptr;
    const float v = std::strtof(s.c_str(), &end);
    if (end == s.c_str()) {
        if (s.find('(') == std::string::npos) return false;
        out = htmlayout::layout::resolveLength(s, whole, fontSize);
        return true;
    }
    const std::string unit = lower(end);
    if (unit.empty()) {
        out = 0;
        return v == 0;
    }
    if (unit == "%") out = v * whole / 100;
    else if (unit == "px") out = v;
    else if (unit == "pt") out = v * 96 / 72;
    else if (unit == "pc") out = v * 16;
    else if (unit == "in") out = v * 96;
    else if (unit == "cm") out = v * 96 / 2.54f;
    else if (unit == "mm") out = v * 96 / 25.4f;
    else if (unit == "q") out = v * 96 / 101.6f;
    else if (unit == "em" || unit == "rem") out = v * fontSize;
    else if (unit == "ex" || unit == "ch") out = v * fontSize / 2;
    else return false;
    return true;
}

bool paperSize(std::string_view name, float& width, float& height) {
    struct Size {
        const char* name;
        float w, h;   // mm
    };
    static constexpr Size kSizes[] = {
        {"a0", 841, 1189}, {"a1", 594, 841},      {"a2", 420, 594},       {"a3", 297, 420},           {"a4", 210, 297},
        {"a5", 148, 210},  {"a6", 105, 148},      {"b4", 250, 353},       {"b5", 176, 250},           {"jis-b4", 257, 364},
        {"jis-b5", 182, 257}, {"letter", 215.9f, 279.4f}, {"legal", 215.9f, 355.6f}, {"ledger", 279.4f, 431.8f},
        {"tabloid", 279.4f, 431.8f},
    };
    for (const Size& s : kSizes) {
        if (name != s.name) continue;
        width = s.w * 96 / 25.4f;
        height = s.h * 96 / 25.4f;
        return true;
    }
    return false;
}

NoteArea noteAreaOf(const PageStyle& page) {
    NoteArea out;
    const auto found = page.boxes.find("footnote");
    if (found == page.boxes.end()) return out;
    const Declarations& d = found->second;
    const auto length = [&](const char* name, float& to) {
        if (const auto it = d.find(name); it != d.end()) lengthPx(it->second, page.contentWidth(), 16, to);
        to = std::max(0.0f, to);
    };
    length("margin-top", out.margin);
    length("padding-top", out.padding);
    const std::string style = keyword(d, "border-top-style");
    if (style.empty()) return out;
    out.across = true;
    if (style == "none" || style == "hidden") {
        out.border = 0;
        return out;
    }
    const std::string width = keyword(d, "border-top-width", "medium");
    out.border = width == "thin" ? 1.0f : width == "thick" ? 5.0f : 3.0f;
    length("border-top-width", out.border);
    if (const auto it = d.find("border-top-color"); it != d.end()) out.colour = it->second;
    return out;
}

PageRules::PageRules(const std::vector<std::string>& sheets, const htmlayout::css::MediaContext& media) {
    for (const std::string& css : sheets) {
        if (css.find("@page") == std::string::npos && css.find("@PAGE") == std::string::npos) continue;
        read(withoutComments(css), media);
    }
}

void PageRules::read(std::string_view css, const htmlayout::css::MediaContext& media) {
    size_t at = 0;
    std::string_view prelude, block, rest;
    std::string name;
    bool hasBlock = false;
    while (nextRule(css, at, prelude, block, hasBlock)) {
        if (!hasBlock || !atRule(prelude, name, rest)) continue;
        if (name == "page") readPage(rest, block);
        else if (name == "layer" || (name == "media" && htmlayout::css::evaluateMediaQuery(std::string(rest), media)) ||
                 (name == "supports" && htmlayout::css::supportsCondition(std::string(rest))))
            read(block, media);
    }
}

void PageRules::declare(std::string_view text, Declarations& plain, Declarations& important) {
    for (const htmlayout::css::Declaration& d : htmlayout::css::parseInlineStyle(std::string(text))) {
        Declarations& to = d.important ? important : plain;
        for (const auto& e : htmlayout::css::expandShorthand(lower(d.property), d.value)) to.insert_or_assign(e.property, e.value);
    }
}

void PageRules::readPage(std::string_view selectors, std::string_view block) {
    Rule rule;
    // The margin boxes are rules among the declarations.
    std::string own;
    size_t at = 0;
    std::string_view prelude, inner, rest;
    std::string name;
    bool hasBlock = false;
    while (nextRule(block, at, prelude, inner, hasBlock)) {
        if (!hasBlock) {
            own += std::string(prelude) + ";";
        } else if (atRule(prelude, name, rest)) {
            declare(inner, rule.boxes[name], rule.boxesImportant[name]);
        }
    }
    declare(own, rule.own, rule.ownImportant);

    for (size_t from = 0, comma = 0; from <= selectors.size(); from = comma + 1) {
        comma = std::min(selectors.find(',', from), selectors.size());
        std::string_view one = trim(selectors.substr(from, comma - from));
        Rule r = rule;
        const size_t colon = std::min(one.find(':'), one.size());
        r.selector.name = std::string(trim(one.substr(0, colon)));
        bool known = true;
        for (one = one.substr(colon); !one.empty();) {
            const size_t next = std::min(one.find(':', 1), one.size());
            const std::string pseudo = lower(trim(one.substr(1, next - 1)));
            one = one.substr(next);
            if (pseudo == "first") r.selector.first = true;
            else if (pseudo == "blank") r.selector.blank = true;
            else if (pseudo == "left") r.selector.left = true;
            else if (pseudo == "right") r.selector.right = true;
            else known = false;
        }
        if (known) rules_.push_back(std::move(r));
    }
}

PageStyle PageRules::of(const PageKind& kind, const PageDefaults& defaults) const {
    std::vector<const Rule*> apply;
    for (const Rule& r : rules_) {
        const Selector& s = r.selector;
        if ((!s.name.empty() && s.name != kind.name) || (s.first && !kind.first) || (s.blank && !kind.blank) ||
            (s.left && !kind.left) || (s.right && kind.left))
            continue;
        apply.push_back(&r);
    }
    std::stable_sort(apply.begin(), apply.end(),
                     [](const Rule* a, const Rule* b) { return a->specificity() < b->specificity(); });
    PageStyle page;
    for (const Rule* r : apply) {
        lay(page.own, r->own);
        for (const auto& [name, d] : r->boxes) lay(page.boxes[name], d);
    }
    for (const Rule* r : apply) {
        lay(page.own, r->ownImportant);
        for (const auto& [name, d] : r->boxesImportant) lay(page.boxes[name], d);
    }

    page.width = defaults.width;
    page.height = defaults.height;
    if (defaults.landscape && page.width < page.height) std::swap(page.width, page.height);
    const float fontSize = [&] {
        float px = 16;
        const auto it = page.own.find("font-size");
        if (it != page.own.end()) lengthPx(it->second, 16, 16, px);
        return px;
    }();
    if (const std::string size = keyword(page.own, "size"); !size.empty() && !defaults.forceSize) {
        float w = page.width, h = page.height;
        std::vector<float> lengths;
        bool landscape = false, portrait = false;
        for (const std::string& word : words(size)) {
            float v = 0;
            if (word == "landscape") landscape = true;
            else if (word == "portrait") portrait = true;
            else if (paperSize(word, w, h)) continue;
            else if (lengthPx(word, 0, fontSize, v) && v > 0) lengths.push_back(v);
        }
        if (!lengths.empty()) {
            w = lengths.front();
            h = lengths.back();
        }
        if ((landscape && w < h) || (portrait && w > h)) std::swap(w, h);
        page.width = w;
        page.height = h;
    }
    for (const std::string& word : words(keyword(page.own, "marks"))) {
        if (word == "crop") page.crop = true;
        if (word == "cross") page.cross = true;
    }
    page.bleed = page.crop ? 8.0f : 0.0f;   // 6pt
    if (const std::string bleed = keyword(page.own, "bleed"); !bleed.empty() && bleed != "auto")
        lengthPx(bleed, 0, fontSize, page.bleed);
    page.bleed = std::clamp(page.bleed, 0.0f, 192.0f);
    const auto margin = [&](const char* name, float whole, float fallback) {
        float v = fallback;
        const auto it = page.own.find(name);
        if (it != page.own.end() && !defaults.forceMargins && keyword(page.own, name) != "auto")
            lengthPx(it->second, whole, fontSize, v);
        return v;
    };
    page.top = margin("margin-top", page.height, defaults.margins[0]);
    page.right = margin("margin-right", page.width, defaults.margins[1]);
    page.bottom = margin("margin-bottom", page.height, defaults.margins[2]);
    page.left = margin("margin-left", page.width, defaults.margins[3]);
    // Something is left to print on.
    const auto fit = [](float& a, float& b, float whole) {
        const float most = whole - std::min(whole, 16.0f);
        if (a + b <= most || a + b <= 0) return;
        const float k = most / (a + b);
        a *= k;
        b *= k;
    };
    fit(page.left, page.right, page.width);
    fit(page.top, page.bottom, page.height);
    return page;
}

} // namespace bro::pdf::write
