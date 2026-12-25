#include "pdf/write/leaders.h"

#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/paged_content.h"
#include "dom/text_node.h"
#include "layout/formatting_context.h"
#include "pdf/write/marks.h"
#include "render/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::pdf::write {

namespace {

using Style = htmlayout::css::ComputedStyle;
using Key = std::pair<const dom::Element*, std::string>;

std::string valueOf(const Style& s, const char* name) {
    const auto it = s.find(name);
    return it == s.end() ? std::string() : it->second;
}

// The line a leader is on.
struct Line {
    const dom::Element* in = nullptr;   // the block, or the flex or grid container, that has it
    float top = 0, bottom = 0;
    float end = 0;                      // on the left, where it is read from the right
};

std::optional<Line> lineAt(const dom::Element* el, float top, float bottom, bool rtl) {
    const float y = (top + bottom) / 2;
    for (const dom::Element* a = el; a; a = a->layoutParent()) {
        const std::string display = valueOf(a->computedStyle(), "display");
        if (display.find("flex") != std::string::npos || display.find("grid") != std::string::npos) {
            const dom::AbsoluteRect box = dom::absoluteContentBox(a);
            return Line{a, top, bottom, rtl ? box.x : box.x + box.width};
        }
        const auto& lines = a->layoutBox().lineBoxes;
        if (lines.empty()) continue;
        const dom::AbsolutePoint at = dom::absoluteContentOrigin(a);
        for (const auto& l : lines)
            if (y >= at.y + l.top - 0.5f && y <= at.y + l.top + l.height + 0.5f)
                return Line{a, at.y + l.top, at.y + l.top + l.height, at.x + l.left + (rtl ? 0.0f : l.width)};
    }
    return std::nullopt;
}

// How far what is on the line goes.
float reachOf(const Line& line, bool rtl, float reach) {
    const auto upTo = [&](float left, float right) { reach = rtl ? std::min(reach, left) : std::max(reach, right); };
    const auto runs = [&](const std::vector<htmlayout::layout::PlacedTextRun>& all, float x, float y) {
        for (const auto& run : all) {
            const float middle = y + run.y + run.height / 2;
            if (!run.text.empty() && middle > line.top && middle < line.bottom) upTo(x + run.x, x + run.x + run.width);
        }
    };
    walkElements(const_cast<dom::Element*>(line.in), [&](dom::Element* e) {
        if (e != line.in) {
            const Style& s = e->computedStyle();
            const std::string position = valueOf(s, "position"), side = valueOf(s, "float");
            if (position == "absolute" || position == "fixed" || (!side.empty() && side != "none")) return false;
            if (e->controlKind() != dom::ControlKind::None || e->tagName() == "IMG") {
                const dom::AbsoluteRect box = dom::absoluteBorderBox(e);
                if (box.y < line.bottom - 0.5f && box.y + box.height > line.top + 0.5f) upTo(box.x, box.x + box.width);
                return false;
            }
        }
        const dom::AbsolutePoint at = dom::absoluteContentOrigin(e);
        for (const char* part : {"before", "after"})
            if (e->hasPseudo(part)) {
                const auto& box = e->pseudoBox(part);
                runs(box.textRuns, at.x + box.contentRect.x, at.y + box.contentRect.y);
            }
        for (const dom::Node* child : e->composedChildNodes())
            if (child->nodeType() == dom::NodeType::Text)
                runs(static_cast<const dom::TextNode*>(child)->layoutBox().textRuns, at.x, at.y);
        return true;
    });
    return reach;
}

// What a leader's pseudo-element takes up.
struct Extent {
    float width = 0;    // of its lines together
    float first = 0;    // where the first is, in the element
    int lines = 0;
};

Extent extentOf(const Key& where) {
    const auto& box = where.first->pseudoBox(where.second);
    Extent out;
    float at = -1e30f;
    for (const auto& run : box.textRuns) {
        if (run.text.empty()) continue;
        out.width += run.width;
        if (out.lines == 0) out.first = box.contentRect.y + run.y;
        if (out.lines == 0 || run.y > at + run.height / 2) ++out.lines, at = run.y;
    }
    return out;
}

} // namespace

float advanceOf(const std::string& text, const Style& s, render::Renderer& shaper) {
    std::string family = valueOf(s, "font-family");
    if (family.empty()) family = "sans-serif";
    render::FontRef font;
    font.family = family;
    const std::string size = valueOf(s, "font-size");
    font.size = size.empty() ? 16.0f : std::strtof(size.c_str(), nullptr);
    if (!(font.size > 0)) return 0;
    const std::string weight = valueOf(s, "font-weight"), slant = valueOf(s, "font-style");
    font.weight = weight == "bold" ? 700 : weight.empty() || weight == "normal" ? 400 : std::atoi(weight.c_str());
    font.italic = slant == "italic" || slant == "oblique";
    const auto spacing = [&](const char* name) {
        const std::string v = valueOf(s, name);
        return v.empty() || v == "normal" ? 0.0f : htmlayout::layout::resolveLength(v, 0, font.size);
    };
    size_t letters = 0, spaces = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        letters += (c & 0xC0) != 0x80;
        spaces += c == ' ' || (c == 0xC2 && i + 1 < text.size() && static_cast<unsigned char>(text[i + 1]) == 0xA0);
    }
    return shaper.measureText(text, font).width + spacing("letter-spacing") * float(letters) + spacing("word-spacing") * float(spaces);
}

bool clearLeaders(dom::PagedContent& paged) {
    bool changed = false;
    for (auto& [where, leader] : paged.leaders) {
        if (leader.count == 1 && leader.indent == 0) continue;
        leader.count = 1;
        leader.indent = 0;
        changed = true;
    }
    return changed;
}

void fillLeaders(dom::PagedContent& paged, render::Renderer& shaper, const std::function<void()>& layOut) {
    struct Room {
        float width = 0;    // for all of the leader
        Extent once;        // the extent with its string once
    };
    std::map<Key, Room> rooms;
    const auto fill = [](dom::PagedContent::Leader& leader, float room, float one) {
        leader.count = std::clamp(int(std::floor(room / one)), 1, 4000);
        leader.indent = std::max(0.0f, room - float(leader.count) * one);
    };

    for (auto& [where, leader] : paged.leaders) {
        const dom::Element* el = where.first;
        if (leader.text.empty() || !el->hasPseudo(where.second)) continue;
        const auto& box = el->pseudoBox(where.second);
        if (box.textRuns.empty()) continue;
        const auto& run = box.textRuns.back();
        const Style& style = el->pseudoStyle(where.second);
        std::string ten;
        for (int i = 0; i < 10; ++i) ten += leader.text;
        const float one = (advanceOf(ten + ten, style, shaper) - advanceOf(ten, style, shaper)) / 10;
        if (!(one > 0.01f)) continue;
        const bool rtl = valueOf(el->computedStyle(), "direction") == "rtl";
        const dom::AbsolutePoint at = dom::absoluteContentOrigin(el);
        const float top = at.y + box.contentRect.y + run.y, x = at.x + box.contentRect.x + run.x;
        const auto line = lineAt(el, top, top + run.height, rtl);
        if (!line) continue;
        const float reach = reachOf(*line, rtl, rtl ? x : x + run.width);
        // The edges of what it is in end on the line after it.
        const auto edge = [&](const htmlayout::layout::LayoutBox& b) {
            return rtl ? b.margin.left + b.border.left + b.padding.left : b.margin.right + b.border.right + b.padding.right;
        };
        float edges = edge(box);
        for (const dom::Element* e = el; e && e != line->in && valueOf(e->computedStyle(), "display") == "inline"; e = e->layoutParent())
            edges += edge(e->layoutBox());
        const float room = (rtl ? reach - line->end : line->end - reach) - edges + one - 0.1f;
        if (room < one) continue;
        rooms[where] = {room, extentOf(where)};
        fill(leader, room, one);
    }
    if (rooms.empty()) return;
    layOut();

    // The font may set many of them otherwise than measured: then by what they
    // took, and where even that is too much, once.
    for (const bool measured : {true, false}) {
        bool changed = false;
        for (const auto& [where, room] : rooms) {
            dom::PagedContent::Leader& leader = paged.leaders[where];
            if (leader.count <= 1 || !where.first->hasPseudo(where.second)) continue;
            const Extent now = extentOf(where);
            if (now.lines <= room.once.lines && now.first < room.once.first + 1) continue;
            const float one = (now.width - room.once.width) / float(leader.count - 1);
            const int before = leader.count;
            if (measured && one > 0.01f) fill(leader, room.width - 0.5f, one);
            if (leader.count >= before) leader.count = std::max(1, before * 9 / 10), leader.indent = 0;
            if (!measured) leader.count = 1, leader.indent = 0;
            changed = true;
        }
        if (!changed) return;
        layOut();
    }
}

} // namespace bro::pdf::write
