#include "pdf/write/marks.h"

#include "dom/accessibility.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/text_node.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string_view>

namespace bro::pdf::write {

namespace {

constexpr double kPoint = 0.75;   // of a CSS px

bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

std::string oneLine(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (!space(c)) out += c;
        else if (!out.empty() && out.back() != ' ') out += ' ';
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// What an href names outside the page: only an address that says where it is
// means anything in a file that may be read anywhere.
bool isAddress(const std::string& href) {
    const size_t colon = href.find(':');
    if (colon == std::string::npos || colon == 0) return false;
    std::string scheme;
    for (size_t i = 0; i < colon; ++i) {
        const auto c = static_cast<unsigned char>(href[i]);
        if (!std::isalnum(c) && c != '+' && c != '-' && c != '.') return false;
        scheme += char(std::tolower(c));
    }
    return scheme.size() > 1 && scheme != "javascript" && scheme != "data" && scheme != "blob" && scheme != "bro";
}

std::string unescaped(std::string_view s) {
    const auto digit = [](char c) {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    };
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && digit(s[i + 1]) >= 0 && digit(s[i + 2]) >= 0) {
            out += char(digit(s[i + 1]) * 16 + digit(s[i + 2]));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

// What a URI may not hold, as %XX.
std::string escaped(const std::string& uri) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (const char ch : uri) {
        const auto c = static_cast<unsigned char>(ch);
        if (c > 0x20 && c < 0x7F) out += ch;
        else (out += '%') += kHex[c >> 4], out += kHex[c & 15];
    }
    return out;
}

std::string_view styleOf(const dom::Element* el, std::string_view name) {
    const auto& s = el->computedStyle();
    const auto it = s.find(name);
    return it == s.end() ? std::string_view() : std::string_view(it->second);
}

// A box of the document on one of its sheets.
gfx::Rect onSheet(const Sheet& s, const Piece& piece, float left, const gfx::Rect& box) {
    const float k = s.scale * piece.scale;
    const float x = s.style.left + (1 - piece.scale) * s.style.contentWidth() / 2;   // one made smaller is centred
    return {x + (box.left - left) * k, s.style.top + (piece.at + (box.top - piece.from) * piece.scale) * s.scale,
            x + (box.right - left) * k, s.style.top + (piece.at + (box.bottom - piece.from) * piece.scale) * s.scale};
}

// The runs of the text in `el`, where they are before any transform.
void runsIn(const dom::Element* el, std::vector<gfx::Rect>& out) {
    std::optional<dom::AbsoluteFrame> frame;
    for (const dom::Node* child : el->composedChildNodes()) {
        if (child->nodeType() == dom::NodeType::Element) {
            runsIn(static_cast<const dom::Element*>(child), out);
        } else if (child->nodeType() == dom::NodeType::Text) {
            for (const auto& run : static_cast<const dom::TextNode*>(child)->layoutBox().textRuns) {
                if (run.text.empty() || !(run.width > 0) || !(run.height > 0)) continue;
                if (!frame) frame = dom::computeAbsoluteFrame(el);
                out.push_back(gfx::Rect::xywh(frame->ox + run.x, frame->oy + run.y, run.width, run.height));
            }
        }
    }
}

// An inline element's box on each line it is on, from its own runs alone:
// layout::inlineFragmentRects goes through the whole document for each element.
std::vector<gfx::Rect> lineBoxesOf(const dom::Element* el) {
    std::vector<gfx::Rect> runs, lines;
    runsIn(el, runs);
    for (const gfx::Rect& r : runs) {
        const float middle = (r.top + r.bottom) / 2;
        const auto on = std::find_if(lines.rbegin(), lines.rend(), [&](const gfx::Rect& l) { return middle >= l.top && middle <= l.bottom; });
        if (on == lines.rend()) lines.push_back(r);
        else *on = {std::min(on->left, r.left), std::min(on->top, r.top), std::max(on->right, r.right), std::max(on->bottom, r.bottom)};
    }
    if (lines.empty()) return lines;
    std::stable_sort(lines.begin(), lines.end(), [](const gfx::Rect& a, const gfx::Rect& b) { return a.top < b.top; });
    const auto& box = el->layoutBox();
    for (gfx::Rect& l : lines) {
        l.top -= box.padding.top + box.border.top;
        l.bottom += box.padding.bottom + box.border.bottom;
    }
    lines.front().left -= box.padding.left + box.border.left;
    lines.back().right += box.padding.right + box.border.right;
    return lines;
}

} // namespace

void Marks::collect(dom::Element* root, htmlayout::layout::TextMetrics&, const Placing& placing,
                    const std::unordered_set<dom::Element*>& fixed, const std::unordered_set<dom::Element*>& apart) {
    const std::vector<Sheet>& sheets = placing.sheets;
    const float right = 1e6f;

    // Where a footnote is: laid out from the corner of the page's content.
    struct Put {
        size_t sheet;
        float x, y, scale;
    };

    // The pieces of all those sheets by where they begin in the column, and how
    // far down each of them and all before it go.
    struct Part {
        const Piece* piece;
        size_t sheet, order;
    };
    std::vector<Part> parts;
    for (size_t s = placing.first; s < sheets.size(); ++s)
        for (const Piece& piece : sheets[s].pieces) parts.push_back({&piece, s, parts.size()});
    std::stable_sort(parts.begin(), parts.end(), [](const Part& a, const Part& b) { return a.piece->from < b.piece->from; });
    std::vector<float> reach;
    for (const Part& part : parts) reach.push_back(reach.empty() ? part.piece->to : std::max(reach.back(), part.piece->to));
    // Those that begin above `bottom` and end below `top`, in the sheets' order.
    const auto among = [&](float top, float bottom) {
        std::vector<Part> out;
        auto i = size_t(std::lower_bound(parts.begin(), parts.end(), bottom, [](const Part& a, float y) { return a.piece->from < y; }) -
                        parts.begin());
        while (i-- > 0 && reach[i] > top)
            if (parts[i].piece->to > top) out.push_back(parts[i]);
        std::sort(out.begin(), out.end(), [](const Part& a, const Part& b) { return a.order < b.order; });
        return out;
    };

    const auto placeOf = [&](const dom::AbsoluteRect& b, const Put* put) -> std::optional<Place> {
        if (put) return Place{put->sheet, put->x + b.x * put->scale, put->y + b.y * put->scale};
        if (b.y < placing.from - 0.5f || b.y >= placing.to + 0.5f) return std::nullopt;
        // On the first sheet that has it; or, in the space a cut dropped, where
        // the document goes on.
        const std::vector<Part> there = among(b.y + 0.05f, std::nextafter(b.y, 1e30f));
        const Part* on = there.empty() ? nullptr : &there.front();
        if (!on) {
            auto next = std::lower_bound(parts.begin(), parts.end(), b.y, [](const Part& a, float y) { return a.piece->from < y; });
            while (next != parts.end() && next->piece->to <= b.y + 0.05f) ++next;
            if (next == parts.end()) return std::nullopt;
            on = &*next;
        }
        const float y = std::max(b.y, on->piece->from);
        const gfx::Rect at = onSheet(sheets[on->sheet], *on->piece, placing.left, {b.x, y, b.x, y});
        return Place{on->sheet, at.left, at.top};
    };

    const auto addLink = [&](Link link, const gfx::Rect& box, const Put* put) {
        if (put) {
            link.sheet = put->sheet;
            link.box = {put->x + box.left * put->scale, put->y + box.top * put->scale, put->x + box.right * put->scale,
                        put->y + box.bottom * put->scale};
            links_.push_back(link);
            return;
        }
        for (const Part& on : among(box.top, box.bottom)) {
            const gfx::Rect part = box.intersect({-right, on.piece->from, right, on.piece->to});
            if (part.empty()) continue;
            link.sheet = on.sheet;
            link.box = onSheet(sheets[on.sheet], *on.piece, placing.left, part);
            links_.push_back(link);
        }
    };

    const auto visit = [&](auto&& self, dom::Element* el, bool pinned, const Put* put) -> void {
        const auto within = [&](dom::Element* e) {
            if (e != el && apart.count(e)) {
                const dom::Element* in = e->layoutParent();
                if (!in || pinned || !e->hasFootnoteCall()) return false;
                const dom::AbsolutePoint origin = dom::absoluteContentOrigin(in);
                const auto& call = e->pseudoBox("footnote-call").contentRect;
                Link link;
                link.note = e;
                link.says = oneLine(e->textContent());
                addLink(link, gfx::Rect::xywh(origin.x + call.x, origin.y + call.y, call.width, call.height), put);
                return false;
            }
            if (e != el && fixed.count(e)) {
                self(self, e, true, nullptr);
                return false;
            }
            const dom::AbsoluteRect box = dom::absoluteBorderBox(e);
            const std::string& id = e->getAttribute("id");
            const std::string& name = e->tagName() == "A" ? e->getAttribute("name") : id;
            const std::string& tag = e->tagName();
            int level = tag.size() == 2 && tag[0] == 'H' && tag[1] >= '1' && tag[1] <= '6' ? tag[1] - '0' : 0;
            if (const std::string_view said = styleOf(e, "bookmark-level"); !said.empty())
                level = said == "none" ? 0 : std::max(0, std::atoi(std::string(said).c_str()));
            if (pinned || put) level = 0;
            if (!pinned && (level > 0 || !id.empty() || !name.empty())) {
                if (const auto at = placeOf(box, put)) {
                    if (!id.empty()) places_.try_emplace(id, *at);
                    if (!name.empty()) places_.try_emplace(name, *at);
                    if (level > 0 && styleOf(e, "visibility") != "hidden") {
                        std::string text;
                        if (placing.labels)
                            if (const auto own = placing.labels->find(e); own != placing.labels->end()) text = oneLine(own->second);
                        if (text.empty()) text = oneLine(e->textContent());
                        if (!text.empty())
                            headings_.push_back(Heading{level, std::move(text), *at, styleOf(e, "bookmark-state") == "closed"});
                    }
                }
            }
            if (tag != "A" && tag != "AREA") return true;
            const std::string href = oneLine(e->getAttribute("href"));
            if (href.empty() || styleOf(e, "visibility") == "hidden") return true;
            Link link;
            if (href[0] == '#') link.id = unescaped(std::string_view(href).substr(1));
            else if (isAddress(href)) link.uri = escaped(href);
            if (link.id.empty() && link.uri.empty()) return true;
            link.of = e;
            link.says = oneLine(dom::accessibleName(e, e->document()));
            if (link.says.empty()) link.says = href;

            std::vector<gfx::Rect> boxes;
            if (styleOf(e, "display") == "inline")
                for (const gfx::Rect& r : lineBoxesOf(e)) {
                    const dom::AbsoluteRect a = dom::projectRectThroughAncestors(e, r.left, r.top, r.width(), r.height());
                    boxes.push_back(gfx::Rect::xywh(a.x, a.y, a.width, a.height));
                }
            // An inline link round a picture has the picture's box.
            if (boxes.empty())
                for (dom::Element* child : e->children()) {
                    const dom::AbsoluteRect a = dom::absoluteBorderBox(child);
                    boxes.push_back(gfx::Rect::xywh(a.x, a.y, a.width, a.height));
                }
            if (styleOf(e, "display") != "inline" || boxes.empty())
                boxes.assign(1, gfx::Rect::xywh(box.x, box.y, box.width, box.height));
            for (const gfx::Rect& r : boxes) {
                if (r.empty()) continue;
                if (!pinned) {
                    addLink(link, r, put);
                    continue;
                }
                for (size_t s = placing.first; s < sheets.size(); ++s) {
                    if (sheets[s].kind.blank) continue;
                    link.sheet = s;
                    link.box = onSheet(sheets[s], Piece{}, placing.left, r);
                    links_.push_back(link);
                }
            }
            return true;
        };
        walkElements(el, within);
    };
    visit(visit, root, root && fixed.count(root) != 0, nullptr);
    for (size_t s = placing.first; s < sheets.size(); ++s)
        for (const Sheet::Note& note : sheets[s].notes) {
            const Sheet& sheet = sheets[s];
            const Put put{s, sheet.style.left, sheet.style.top + note.at * sheet.scale, sheet.scale * note.scale};
            notes_.try_emplace(note.element, Place{s, put.x, put.y});
            visit(visit, const_cast<dom::Element*>(note.element), false, &put);
        }
}

void Marks::numbers(const std::vector<Sheet>& sheets, std::unordered_map<std::string, int>& out) const {
    for (const auto& [id, at] : places_) out[id] = sheets[at.sheet].counter;
}

std::string Marks::destination(const Place& at, const std::vector<Sheet>& sheets, const std::vector<int>& pages) {
    std::string out = "[" + Doc::ref(pages[at.sheet]) + " /XYZ ";
    putNums(out, {std::max(0.0f, at.x) * kPoint, (sheets[at.sheet].style.height - std::max(0.0f, at.y)) * kPoint}, 2);
    return out + "null]";
}

std::string Marks::annotations(Doc& doc, size_t sheet, const std::vector<Sheet>& sheets, const std::vector<int>& pages,
                               Tags* tags) const {
    std::string out;
    const PageStyle& style = sheets[sheet].style;
    for (const Link& link : links_) {
        if (link.sheet != sheet) continue;
        std::string to;
        if (!link.uri.empty()) {
            to = "/A << /S /URI /URI " + literal(link.uri) + " >>";
        } else if (link.note) {
            const auto at = notes_.find(link.note);
            if (at == notes_.end()) continue;
            to = "/Dest " + destination(at->second, sheets, pages);
        } else {
            const auto at = places_.find(link.id);
            if (at == places_.end()) continue;
            to = "/Dest " + destination(at->second, sheets, pages);
        }
        const gfx::Rect r = link.box.intersect({0, 0, style.width, style.height});
        if (r.empty()) continue;
        std::string body = "<< /Type /Annot /Subtype /Link /F 4 /Border [0 0 0] /Rect [";
        putNums(body, {r.left * kPoint, (style.height - r.bottom) * kPoint, r.right * kPoint, (style.height - r.top) * kPoint}, 2);
        body += "] " + to;
        if (!link.says.empty()) body += " /Contents " + textString(link.says);
        const int object = doc.reserve();
        if (tags)
            body += " /StructParent " +
                    std::to_string(tags->annotation(link.note ? link.note : link.of, link.note != nullptr, object, sheet));
        doc.set(object, body + " >>");
        out += Doc::ref(object) + " ";
    }
    return out;
}

int Marks::outline(Doc& doc, const std::vector<Sheet>& sheets, const std::vector<int>& pages) const {
    if (headings_.empty()) return 0;
    struct Item {
        int object = 0;
        size_t parent = 0;               // item 0 is the outline itself
        std::vector<size_t> children;
        int under = 0;                   // how many show below it once it is open
    };
    std::vector<Item> items(headings_.size() + 1);
    for (Item& item : items) item.object = doc.reserve();
    std::vector<size_t> open{0};
    for (size_t i = 1; i < items.size(); ++i) {
        const int level = headings_[i - 1].level;
        while (open.size() > 1 && headings_[open.back() - 1].level >= level) open.pop_back();
        items[i].parent = open.back();
        items[open.back()].children.push_back(i);
        open.push_back(i);
    }
    for (size_t i = items.size(); i-- > 1;)
        items[items[i].parent].under += 1 + (headings_[i - 1].closed ? 0 : items[i].under);

    for (size_t i = 0; i < items.size(); ++i) {
        const Item& item = items[i];
        std::string body = "<< ";
        if (i == 0) {
            body += "/Type /Outlines ";
        } else {
            const Heading& h = headings_[i - 1];
            const std::vector<size_t>& beside = items[item.parent].children;
            const auto at = std::find(beside.begin(), beside.end(), i);
            body += "/Title " + textString(h.text) + " /Parent " + Doc::ref(items[item.parent].object) + " /Dest " +
                    destination(h.at, sheets, pages) + " ";
            if (at != beside.begin()) body += "/Prev " + Doc::ref(items[*(at - 1)].object) + " ";
            if (at + 1 != beside.end()) body += "/Next " + Doc::ref(items[*(at + 1)].object) + " ";
        }
        if (!item.children.empty())
            body += "/First " + Doc::ref(items[item.children.front()].object) + " /Last " +
                    Doc::ref(items[item.children.back()].object) + " /Count " +
                    std::to_string(i > 0 && headings_[i - 1].closed ? -item.under : item.under) + " ";
        doc.set(item.object, body + ">>");
    }
    return items[0].object;
}

} // namespace bro::pdf::write
