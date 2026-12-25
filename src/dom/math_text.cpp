#include "dom/math_text.h"

#include "dom/accessibility.h"
#include "dom/element.h"
#include "layout/math/math_chars.h"
#include "layout/math/math_operators.h"

#include <string_view>
#include <vector>

namespace bro::dom {

namespace {

namespace math = htmlayout::layout::math;
using Kids = std::vector<const Element*>;

struct Piece {
    std::string text;
    bool atom = true;   // needs no brackets as part of something larger
    bool gap = false;   // a space goes between it and what follows (sin x, a sum)
};

bool hidden(const Element* el) {
    if (el->hasAttribute("hidden") || el->getAttribute("aria-hidden") == "true") return true;
    const auto& style = el->computedStyle();
    const auto it = style.find("display");
    return it != style.end() && it->second == "none";
}

Kids shownKids(const Element* el) {
    Kids out;
    for (const Element* kid : el->children())
        if (!hidden(kid)) out.push_back(kid);
    return out;
}

// Whether one pair of brackets holds all of it.
bool bracketed(std::string_view s) {
    if (s.size() < 2 || s.front() != '(' || s.back() != ')') return false;
    int depth = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '(') ++depth;
        else if (s[i] == ')' && --depth == 0) return i + 1 == s.size();
    }
    return false;
}

std::string wrap(const Piece& p) { return p.atom || bracketed(p.text) ? p.text : "(" + p.text + ")"; }

// The name an accent is read by; empty for what is not one.
std::string_view accentName(const std::string& mark) {
    const std::u32string c = math::decodeUtf8(mark);
    if (c.size() != 1) return {};
    switch (c[0]) {
    case U'^': case 0x02C6: case 0x0302: return "hat";
    case 0x00AF: case 0x02C9: case 0x203E: case 0x0304: case 0x0305: return "bar";
    case U'~': case 0x02DC: case 0x0303: return "tilde";
    case 0x2192: case 0x20D7: return "vec";
    case 0x02D9: case 0x0307: return "dot";
    case 0x00A8: case 0x0308: return "ddot";
    case 0x02C7: case 0x030C: return "check";
    case 0x02D8: case 0x0306: return "breve";
    case 0x23DE: return "overbrace";
    default: return {};
    }
}

// A prime, or a degree sign: written after its base, not above it.
bool followsBase(const std::string& script) {
    const std::u32string c = math::decodeUtf8(script);
    if (c.empty()) return false;
    for (char32_t x : c)
        if (!(x >= 0x2032 && x <= 0x2037) && x != 0x2057 && x != 0x00B0 && x != U'\'') return false;
    return true;
}

Piece read(const Element* el);

Piece token(const Element* el, const std::string& tag) {
    Piece p;
    p.text = renderedText(el);
    if (tag == "ms") p.text = "\"" + p.text + "\"";
    const std::u32string c = math::decodeUtf8(p.text);
    if (tag == "mi") p.gap = c.size() > 1;
    if (tag == "mtext") p.atom = p.text.find(' ') == std::string::npos;
    if (tag != "mo") return p;
    if (c.size() == 1) {
        if (c[0] >= 0x2061 && c[0] <= 0x2064) p.text.clear();
        p.gap = math::operatorEntry(c[0], math::Form::Prefix).largeop;
    } else {
        p.gap = true;   // lim, max
    }
    return p;
}

// What an operator puts around itself in a row.
struct Around {
    bool before = false, after = false;
    bool operand = false;   // whether what follows it follows an operand
};
Around aroundOperator(const Element* mo, const std::string& text, bool operand, bool last) {
    const std::u32string c = math::decodeUtf8(text);
    if (c.empty()) return {false, false, true};
    if (c.size() > 1 && ((c[0] >= U'a' && c[0] <= U'z') || (c[0] >= U'A' && c[0] <= U'Z'))) return {operand, true, false};
    const std::string& given = mo->getAttribute("form");
    math::Form form = !operand ? math::Form::Prefix : last ? math::Form::Postfix : math::Form::Infix;
    if (given == "prefix") form = math::Form::Prefix;
    else if (given == "infix") form = math::Form::Infix;
    else if (given == "postfix") form = math::Form::Postfix;
    const math::OperatorEntry e = c.size() == 1   ? math::operatorEntry(c[0], form)
                                  : c.size() == 2 ? math::operatorEntry(c[0], c[1], form)
                                                  : math::OperatorEntry{};
    if (e.largeop) return {operand, true, false};
    if (form == math::Form::Prefix) return {};
    // A closing bracket is one wherever it stands.
    const math::OperatorEntry end = c.size() == 1 ? math::operatorEntry(c[0], math::Form::Postfix) : e;
    if (form == math::Form::Postfix || (e.lspace == 0 && e.rspace == 0 && end.fence)) return {false, false, true};
    const auto zero = [&](const char* name) { return mo->getAttribute(name).starts_with("0"); };
    return {e.lspace > 0 && !zero("lspace"), e.rspace > 0 && !zero("rspace"), false};
}

Piece row(const Kids& kids) {
    if (kids.size() == 1) return read(kids[0]);
    Piece out;
    size_t parts = 0;
    bool operand = false, gap = false;
    const auto space = [&] {
        if (!out.text.empty() && out.text.back() != ' ') out.text += ' ';
    };
    for (size_t i = 0; i < kids.size(); ++i) {
        const std::string tag = lowerTagName(kids[i]);
        if (tag == "mspace") {
            gap = true;
            continue;
        }
        const Piece p = read(kids[i]);
        if (p.text.empty()) continue;
        ++parts;
        if (tag == "mo") {
            const Around a = aroundOperator(kids[i], p.text, operand, i + 1 == kids.size());
            if (a.before) space();
            out.text += p.text;
            gap = a.after;
            operand = a.operand;
            continue;
        }
        if (gap) space();
        out.text += p.text;
        gap = p.gap;
        operand = true;
    }
    out.text = collapseWhitespace(out.text);
    out.atom = parts <= 1;
    return out;
}

void addScripts(std::string& out, const Piece& sub, const Piece& sup) {
    if (!sub.text.empty()) out += "_" + wrap(sub);
    if (sup.text.empty()) return;
    if (followsBase(sup.text)) out += sup.text;
    else out += "^" + wrap(sup);
}

Piece scripts(const Element* base, const Element* sub, const Element* sup) {
    const Piece of = read(base);
    Piece out;
    out.text = wrap(of);
    addScripts(out.text, sub ? read(sub) : Piece{}, sup ? read(sup) : Piece{});
    out.atom = false;
    out.gap = of.gap;
    return out;
}

Piece call(std::string_view name, const Piece& of) {
    return {std::string(name) + (bracketed(of.text) ? of.text : "(" + of.text + ")")};
}

Piece table(const Element* el) {
    Piece out{"["};
    bool firstRow = true;
    for (const Element* tr : shownKids(el)) {
        if (!firstRow) out.text += "; ";
        firstRow = false;
        bool firstCell = true;
        for (const Element* td : shownKids(tr)) {
            if (!firstCell) out.text += ", ";
            firstCell = false;
            out.text += row(shownKids(td)).text;
        }
    }
    out.text += "]";
    return out;
}

Piece read(const Element* el) {
    const std::string tag = lowerTagName(el);
    if (el->ns() != Element::Namespace::MathML) {
        Piece p{renderedText(el)};
        p.atom = p.text.find(' ') == std::string::npos;
        return p;
    }
    if (tag == "mi" || tag == "mn" || tag == "mo" || tag == "mtext" || tag == "ms") return token(el, tag);
    if (tag == "mphantom" || tag == "mspace" || tag == "none" || tag == "mprescripts" ||
        tag.starts_with("annotation"))
        return {};
    if (tag == "mtable") return table(el);

    Kids kids = shownKids(el);
    if ((tag == "semantics" || tag == "maction") && kids.size() > 1) kids.resize(1);
    if (tag == "msqrt") {
        const Piece inside = row(kids);
        return {"\xE2\x88\x9A" + wrap(inside)};
    }
    if (kids.size() == 2) {
        if (tag == "mfrac") {
            const bool bar = !el->getAttribute("linethickness").starts_with("0");
            Piece out;
            if (bar) out.text = wrap(read(kids[0])) + "/" + wrap(read(kids[1]));
            else out.text = "(" + read(kids[0]).text + " over " + read(kids[1]).text + ")";
            out.atom = !bar;
            return out;
        }
        if (tag == "mroot") return {"root(" + read(kids[1]).text + ", " + read(kids[0]).text + ")"};
        if (tag == "mover")
            if (const std::string mark = read(kids[1]).text; !accentName(mark).empty())
                return call(accentName(mark), read(kids[0]));
        if (tag == "munder" && read(kids[1]).text == "\xE2\x8F\x9F") return call("underbrace", read(kids[0]));
        if (tag == "msub" || tag == "munder") return scripts(kids[0], kids[1], nullptr);
        if (tag == "msup" || tag == "mover") return scripts(kids[0], nullptr, kids[1]);
    }
    if (kids.size() == 3 && (tag == "msubsup" || tag == "munderover")) return scripts(kids[0], kids[1], kids[2]);
    if (tag == "mmultiscripts" && !kids.empty()) {
        std::string before, after;
        std::string* into = &after;
        for (size_t i = 1; i < kids.size();) {
            if (lowerTagName(kids[i]) == "mprescripts") {
                into = &before;
                ++i;
                continue;
            }
            const bool paired = i + 1 < kids.size() && lowerTagName(kids[i + 1]) != "mprescripts";
            addScripts(*into, read(kids[i]), paired ? read(kids[i + 1]) : Piece{});
            i += paired ? 2 : 1;
        }
        Piece out;
        out.text = before + (before.empty() ? "" : " ") + wrap(read(kids[0])) + after;
        out.atom = false;
        return out;
    }
    return row(kids);
}

}  // namespace

std::string mathText(const Element* math) {
    if (!math) return {};
    if (const std::string alt = collapseWhitespace(math->getAttribute("alttext")); !alt.empty()) return alt;
    return row(shownKids(math)).text;
}

}  // namespace bro::dom
