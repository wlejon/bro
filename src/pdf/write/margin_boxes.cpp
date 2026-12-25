#include "pdf/write/margin_boxes.h"

#include "dom/element.h"
#include "layout/counter_style.h"
#include "layout/draw_traversal.h"
#include "pdf/write/page_content.h"
#include "pdf/write/pdf_renderer.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <optional>
#include <string_view>
#include <vector>

namespace bro::pdf::write {

namespace {

using bromath::Color;

// ---- The content property -----------------------------------------------------------

struct Said {
    std::string text;
    const dom::Element* element = nullptr;   // a running one, in place of text
};

// What a `content` says on `sheet`; nothing where the box is not to be.
std::optional<Said> contentOn(const Sheet& sheet, const std::string& value, int pages) {
    Said out;
    bool any = false;
    for (const ContentPart& p : contentParts(value)) {
        if (p.function.empty()) {
            out.text += p.text;
        } else if (p.function == "counter" || p.function == "counters") {
            const std::string name = p.arg(0);
            const auto own = sheet.counters.find(name);
            const int of = name == "page" ? sheet.counter : name == "pages" ? pages : own == sheet.counters.end() ? 0 : own->second;
            out.text += htmlayout::layout::counterText(of, p.arg(p.function == "counter" ? 1 : 2, "decimal"));
        } else if (p.function == "string") {
            if (const auto at = sheet.strings.find(p.arg(0)); at != sheet.strings.end())
                out.text += at->second.as(p.arg(1, "first"));
        } else if (p.function == "element") {
            if (const auto at = sheet.running.find(p.arg(0)); at != sheet.running.end())
                out.element = at->second.as(p.arg(1, "first"));
            if (!out.element) continue;
        } else {
            continue;
        }
        any = true;
    }
    if (!any) return std::nullopt;
    return out;
}

float heightOf(const dom::Element* el) {
    const auto& box = el->layoutBox();
    return std::max(0.0f, box.margin.top) + box.fullHeight() + std::max(0.0f, box.margin.bottom);
}

// ---- A box ----------------------------------------------------------------------------

struct Box {
    std::vector<std::string> paragraphs;
    std::string family;
    float size = 16, lineHeight = 0, ascent = 0, descent = 0;
    int weight = 400;
    bool italic = false;
    Color colour{0, 0, 0, 1}, background{0, 0, 0, 0};
    std::string align, vertical;
    float padding[4] = {}, border[4] = {};   // top, right, bottom, left
    Color borderColour[4] = {};
    float widest = 0;                         // of its lines unbroken, padding and border with it
    float tallest = 0;
    std::optional<float> width, height;
    const dom::Element* element = nullptr;    // drawn in it, in place of lines

    render::FontRef font() const {
        render::FontRef f;
        f.family = family;
        f.size = size;
        f.weight = weight;
        f.italic = italic;
        return f;
    }
    float across() const { return padding[1] + padding[3] + border[1] + border[3]; }
    float down() const { return padding[0] + padding[2] + border[0] + border[2]; }
};

const std::string* valueOf(const Declarations& own, const Declarations& page, std::string_view name) {
    if (const auto it = own.find(name); it != own.end()) return &it->second;
    if (const auto it = page.find(name); it != page.end()) return &it->second;
    return nullptr;
}

float fontSizeOf(const std::string* value, float inherited) {
    if (!value) return inherited;
    static constexpr struct { const char* name; float px; } kNamed[] = {
        {"xx-small", 9}, {"x-small", 10}, {"small", 13}, {"medium", 16}, {"large", 18}, {"x-large", 24}, {"xx-large", 32}};
    for (const auto& n : kNamed)
        if (*value == n.name) return n.px;
    if (*value == "smaller") return inherited / 1.2f;
    if (*value == "larger") return inherited * 1.2f;
    float px = inherited;
    return lengthPx(*value, inherited, inherited, px) && px > 0 ? px : inherited;
}

std::optional<Box> readBox(const Sheet& sheet, const std::string& name, int pages, const std::string& family,
                           render::Renderer& shaper) {
    const auto found = sheet.style.boxes.find(name);
    if (found == sheet.style.boxes.end()) return std::nullopt;
    const Declarations& own = found->second;
    const Declarations& page = sheet.style.own;
    const auto content = own.find("content");
    if (content == own.end()) return std::nullopt;
    const std::optional<Said> said = contentOn(sheet, content->second, pages);
    if (!said) return std::nullopt;

    Box b;
    b.element = said->element;
    const std::string* v = valueOf(own, page, "font-family");
    b.family = v ? *v : family;
    const auto pageSize = page.find("font-size");
    b.size = fontSizeOf(pageSize == page.end() ? nullptr : &pageSize->second, 16);
    const auto ownSize = own.find("font-size");
    if (ownSize != own.end()) b.size = fontSizeOf(&ownSize->second, b.size);
    if ((v = valueOf(own, page, "font-weight")))
        b.weight = *v == "bold" || *v == "bolder" ? 700 : *v == "normal" ? 400 : std::clamp(std::atoi(v->c_str()), 1, 1000);
    if ((v = valueOf(own, page, "font-style"))) b.italic = *v != "normal";
    if ((v = valueOf(own, page, "color"))) layout::DrawTraversal::tryParseColor(*v, b.colour);
    if (const auto it = own.find("background-color"); it != own.end())
        layout::DrawTraversal::tryParseColor(it->second, b.background);

    const bool pre = [&] {
        const std::string* w = valueOf(own, page, "white-space");
        return w && w->rfind("pre", 0) == 0;
    }();
    b.paragraphs.emplace_back();
    for (const char c : said->text) {
        if (c == '\n' && pre) b.paragraphs.emplace_back();
        else b.paragraphs.back() += c == '\n' ? ' ' : c;
    }

    static constexpr const char* kSides[4] = {"top", "right", "bottom", "left"};
    for (int k = 0; k < 4; ++k) {
        const std::string side = kSides[k];
        if (const auto it = own.find("padding-" + side); it != own.end())
            lengthPx(it->second, sheet.style.contentWidth(), b.size, b.padding[k]);
        const std::string style = keyword(own, "border-" + side + "-style", "none");
        if (style == "none" || style == "hidden") continue;
        const std::string width = keyword(own, "border-" + side + "-width", "medium");
        if (width == "thin") b.border[k] = 1;
        else if (width == "thick") b.border[k] = 5;
        else if (!lengthPx(width, 0, b.size, b.border[k])) b.border[k] = 3;
        b.borderColour[k] = b.colour;
        if (const auto it = own.find("border-" + side + "-color"); it != own.end())
            layout::DrawTraversal::tryParseColor(it->second, b.borderColour[k]);
    }
    float px = 0;
    if (const auto it = own.find("width"); it != own.end() && lengthPx(it->second, sheet.style.contentWidth(), b.size, px))
        b.width = px + b.across();
    if (const auto it = own.find("height"); it != own.end() && lengthPx(it->second, sheet.style.contentHeight(), b.size, px))
        b.height = px + b.down();
    b.align = keyword(own, "text-align");
    b.vertical = keyword(own, "vertical-align");

    const render::LineMetrics line = render::LineMetrics::from(shaper.measureText("", b.font()));
    b.ascent = line.ascent;
    b.descent = line.descent;
    b.lineHeight = line.ascent + line.descent + line.leading;
    if ((v = valueOf(own, page, "line-height")) && *v != "normal") {
        char* end = nullptr;
        const float times = std::strtof(v->c_str(), &end);
        if (end != v->c_str() && *end == '\0') b.lineHeight = times * b.size;
        else lengthPx(*v, b.size, b.size, b.lineHeight);
    }
    for (const std::string& t : b.paragraphs) b.widest = std::max(b.widest, shaper.measureText(t, b.font()).width);
    if (b.element) b.widest = sheet.style.contentWidth();   // as it is laid out
    b.widest += b.across();
    b.tallest = (b.element ? heightOf(b.element) * sheet.scale : float(b.paragraphs.size()) * b.lineHeight) + b.down();
    return b;
}

std::vector<std::string> broken(const Box& b, float width, render::Renderer& shaper) {
    std::vector<std::string> lines;
    for (const std::string& paragraph : b.paragraphs) {
        if (shaper.measureText(paragraph, b.font()).width <= width + 0.5f) {
            lines.push_back(paragraph);
            continue;
        }
        std::string line;
        for (size_t i = 0; i < paragraph.size();) {
            const size_t end = std::min(paragraph.find(' ', i), paragraph.size());
            const std::string word = paragraph.substr(i, end - i);
            const std::string longer = line.empty() ? word : line + " " + word;
            if (!line.empty() && shaper.measureText(longer, b.font()).width > width + 0.5f) {
                lines.push_back(line);
                line = word;
            } else {
                line = longer;
            }
            i = end + 1;
        }
        lines.push_back(line);
    }
    return lines;
}

void drawBox(PdfRenderer& r, render::Renderer& shaper, const Box& b, const gfx::Rect& at, const char* align,
             const char* vertical, const DrawElement& drawElement) {
    if (b.background.a > 0) r.fillRect(at.left, at.top, at.width(), at.height(), b.background);
    if (b.border[0] > 0) r.fillRect(at.left, at.top, at.width(), b.border[0], b.borderColour[0]);
    if (b.border[2] > 0) r.fillRect(at.left, at.bottom - b.border[2], at.width(), b.border[2], b.borderColour[2]);
    if (b.border[1] > 0) r.fillRect(at.right - b.border[1], at.top, b.border[1], at.height(), b.borderColour[1]);
    if (b.border[3] > 0) r.fillRect(at.left, at.top, b.border[3], at.height(), b.borderColour[3]);

    const gfx::Rect in{at.left + b.border[3] + b.padding[3], at.top + b.border[0] + b.padding[0],
                       at.right - b.border[1] - b.padding[1], at.bottom - b.border[2] - b.padding[2]};
    const std::string_view how = b.align.empty() ? std::string_view(align) : std::string_view(b.align);
    const std::string_view where = b.vertical.empty() ? std::string_view(vertical) : std::string_view(b.vertical);
    if (b.element) {
        const float height = b.tallest - b.down();
        const float y = where == "top" ? in.top : where == "bottom" ? in.bottom - height : (in.top + in.bottom - height) / 2;
        if (drawElement) drawElement(b.element, in.left, y);
        return;
    }
    const std::vector<std::string> lines = broken(b, in.width(), shaper);
    const float height = float(lines.size()) * b.lineHeight;
    float y = where == "top" ? in.top : where == "bottom" ? in.bottom - height : (in.top + in.bottom - height) / 2;
    for (const std::string& line : lines) {
        const float width = shaper.measureText(line, b.font()).width;
        const float x = how == "right" || how == "end" ? in.right - width
                        : how == "center"              ? (in.left + in.right - width) / 2
                                                       : in.left;
        const float baseline = y + (b.lineHeight - b.ascent - b.descent) / 2 + b.ascent;
        if (!line.empty()) r.drawText(line, x, baseline, b.font(), b.colour);
        y += b.lineHeight;
    }
}

// How three boxes in a row share `room`: the middle one is in the middle, and
// each has as much as it needs before any has more. What is not there has none.
struct Share {
    float from = 0, size = 0;
};
void share(float room, const float (&needs)[3], const std::optional<float> (&given)[3], const bool (&there)[3], Share (&out)[3]) {
    float size[3] = {};
    if (there[1]) {
        const float sides = 2 * std::max(there[0] ? needs[0] : 0.0f, there[2] ? needs[2] : 0.0f);
        size[1] = given[1] ? *given[1] : needs[1] + sides > room && needs[1] + sides > 0 ? room * needs[1] / (needs[1] + sides)
                  : there[0] || there[2] ? needs[1]
                                         : room;
        size[0] = size[2] = std::max(0.0f, (room - size[1]) / 2);
    } else {
        const float a = there[0] ? needs[0] : 0, b = there[2] ? needs[2] : 0;
        size[0] = !there[0] ? 0 : !there[2] ? room : a + b > 0 ? room * a / (a + b) : room / 2;
        size[2] = there[2] ? room - size[0] : 0;
        if (given[2] && there[2] && !given[0] && there[0]) size[0] = std::max(0.0f, room - *given[2]);
        if (given[0] && there[0] && !given[2] && there[2]) size[2] = std::max(0.0f, room - *given[0]);
    }
    for (int k = 0; k < 3; ++k)
        if (given[k]) size[k] = *given[k];
    out[0] = {0, size[0]};
    out[1] = {(room - size[1]) / 2, size[1]};
    out[2] = {room - size[2], size[2]};
}

} // namespace

void drawMarginBoxes(Painter& p, render::Renderer& shaper, const Sheet& sheet, int pages, const std::string& family,
                     const DrawElement& drawElement) {
    const PageStyle& s = sheet.style;
    if (s.boxes.empty()) return;
    PdfRenderer r(p, shaper);
    const auto read = [&](const std::string& name) { return readBox(sheet, name, pages, family, shaper); };
    const float right = s.width - s.right, bottom = s.height - s.bottom;

    const auto corner = [&](const char* name, const gfx::Rect& at, const char* align) {
        if (const auto b = read(name)) drawBox(r, shaper, *b, at, align, "middle", drawElement);
    };
    corner("top-left-corner", {0, 0, s.left, s.top}, "right");
    corner("top-right-corner", {right, 0, s.width, s.top}, "left");
    corner("bottom-left-corner", {0, bottom, s.left, s.height}, "right");
    corner("bottom-right-corner", {right, bottom, s.width, s.height}, "left");

    static constexpr const char* kAcross[3] = {"left", "center", "right"};
    static constexpr const char* kDown[3] = {"top", "middle", "bottom"};
    for (const bool top : {true, false}) {
        std::optional<Box> box[3];
        float needs[3] = {};
        std::optional<float> given[3];
        bool there[3] = {};
        for (int k = 0; k < 3; ++k) {
            box[k] = read(std::string(top ? "top-" : "bottom-") + kAcross[k]);
            if (!box[k]) continue;
            there[k] = true;
            needs[k] = box[k]->widest;
            given[k] = box[k]->width;
        }
        Share out[3];
        share(s.contentWidth(), needs, given, there, out);
        for (int k = 0; k < 3; ++k) {
            if (!box[k]) continue;
            const float x = s.left + out[k].from, h = box[k]->height.value_or(top ? s.top : s.bottom);
            drawBox(r, shaper, *box[k], gfx::Rect::xywh(x, top ? s.top - h : bottom, out[k].size, h), kAcross[k], "middle",
                    drawElement);
        }
    }
    for (const bool left : {true, false}) {
        std::optional<Box> box[3];
        float needs[3] = {};
        std::optional<float> given[3];
        bool there[3] = {};
        for (int k = 0; k < 3; ++k) {
            box[k] = read(std::string(left ? "left-" : "right-") + kDown[k]);
            if (!box[k]) continue;
            there[k] = true;
            needs[k] = box[k]->tallest;
            given[k] = box[k]->height;
        }
        Share out[3];
        share(s.contentHeight(), needs, given, there, out);
        for (int k = 0; k < 3; ++k) {
            if (!box[k]) continue;
            const float y = s.top + out[k].from, w = box[k]->width.value_or(left ? s.left : s.right);
            drawBox(r, shaper, *box[k], gfx::Rect::xywh(left ? s.left - w : right, y, w, out[k].size), "center", kDown[k],
                    drawElement);
        }
    }
}

} // namespace bro::pdf::write
