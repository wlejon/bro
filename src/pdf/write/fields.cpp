#include "pdf/write/fields.h"

#include "dom/accessibility.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "layout/draw_traversal.h"
#include "layout/el_input.h"
#include "layout/el_select.h"
#include "layout/el_textarea.h"
#include "pdf/write/pdf_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <utility>

namespace bro::pdf::write {

namespace {

constexpr float kPoint = 0.75f;   // of a CSS px

// Field flags (ISO 32000-1, tables 221, 226, 228, 230).
constexpr int kReadOnly = 1, kRequired = 1 << 1, kNoExport = 1 << 2;
constexpr int kMultiline = 1 << 12, kPassword = 1 << 13;
constexpr int kNoToggleToOff = 1 << 14, kRadio = 1 << 15;
constexpr int kCombo = 1 << 17, kMany = 1 << 21;

std::string styleOf(const dom::Element* el, std::string_view name) {
    const auto& s = el->computedStyle();
    const auto it = s.find(name);
    return it == s.end() ? std::string() : std::string(it->second);
}

std::string flags(int of) { return of == 0 ? std::string() : " /Ff " + std::to_string(of); }

int commonFlags(const dom::Element* el) {
    int out = 0;
    if (dom::isDisabledControl(el)) out |= kReadOnly | kNoExport;
    if (el->hasAttribute("required")) out |= kRequired;
    return out;
}

// What a control is called to who fills it in; never nothing.
std::string labelOf(const dom::Element* el) {
    if (std::string said = dom::accessibleName(el, el->document()); !said.empty()) return said;
    for (const char* attribute : {"placeholder", "title", "name", "id"})
        if (const std::string& said = el->getAttribute(attribute); !said.empty()) return said;
    return "Field";
}

std::string valueOf(const dom::Element* button) {
    return button->hasAttribute("value") ? button->getAttribute("value") : std::string("on");
}

// The names of the states in which each of these buttons is on: their values,
// where those can be names that differ, else numbers, with the values beside.
struct States {
    std::vector<std::string> names;
    std::string more;
};
States statesOf(const std::vector<std::string>& values) {
    States out;
    std::set<std::string_view> seen;
    bool plain = true;
    for (const std::string& v : values) {
        plain = plain && !v.empty() && v.size() <= 100 && v != "Off" && seen.insert(v).second &&
                std::all_of(v.begin(), v.end(), [](char c) { return c >= 0x20 && c < 0x7f; });
    }
    if (plain) {
        out.names = values;
        return out;
    }
    out.more = " /Opt [ ";
    for (size_t i = 0; i < values.size(); ++i) {
        out.names.push_back(std::to_string(i));
        out.more += textString(values[i]) + " ";
    }
    out.more += "]";
    return out;
}

// The font a value typed later is written in: of those every reader has, the
// one most like the control's. Its resource name goes into `used`.
std::string defaultLook(const dom::Element* el, float scale, std::string& used) {
    std::string family = styleOf(el, "font-family");
    for (char& c : family)
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
    const auto has = [&](std::string_view word) { return family.find(word) != std::string::npos; };
    const std::string weight = styleOf(el, "font-weight");
    const bool bold = weight == "bold" || std::atoi(weight.c_str()) >= 600;
    const bool mono = has("mono") || has("courier") || has("consol");
    const bool serif = !mono && (has("times") || has("georgia") || (has("serif") && !has("sans-serif")));
    const char* font = mono ? (bold ? "CoBo" : "Cour") : serif ? (bold ? "TiBo" : "TiRo") : (bold ? "HeBo" : "Helv");
    if (used.find(font) == std::string::npos) used += std::string(font) + " ";

    float size = std::strtof(styleOf(el, "font-size").c_str(), nullptr);
    if (!(size > 0)) size = 16;
    bromath::Color colour{0, 0, 0, 1};
    if (const std::string said = styleOf(el, "color"); !said.empty()) layout::DrawTraversal::tryParseColor(said, colour);
    std::string look = std::string("/") + font + " " + num(size * scale * kPoint, 2) + " Tf ";
    putNums(look, {colour.r, colour.g, colour.b});
    look += "rg";

    std::string align = styleOf(el, "text-align");
    const bool rtl = styleOf(el, "direction") == "rtl";
    if (align.empty() || align == "start") align = rtl ? "right" : "left";
    else if (align == "end") align = rtl ? "left" : "right";
    std::string out = " /DA " + literal(look);
    if (align == "center") out += " /Q 1";
    else if (align == "right") out += " /Q 2";
    return out;
}

std::string fontsOf(const std::string& used) {
    static constexpr std::pair<const char*, const char*> kFonts[] = {
        {"Helv", "Helvetica"}, {"HeBo", "Helvetica-Bold"}, {"TiRo", "Times-Roman"},
        {"TiBo", "Times-Bold"}, {"Cour", "Courier"},       {"CoBo", "Courier-Bold"}};
    std::string out;
    for (const auto& [key, font] : kFonts)
        if (used.find(key) != std::string::npos)
            out += std::string("/") + key + " << /Type /Font /Subtype /Type1 /BaseFont /" + font + " /Encoding /WinAnsiEncoding >> ";
    return out;
}

} // namespace

Fields::Kind Fields::kindOf(const dom::Element* el) {
    switch (el->controlKind()) {
        case dom::ControlKind::Textarea: return Kind::Area;
        case dom::ControlKind::Select: return Kind::Choice;
        case dom::ControlKind::Input: break;
        default: return Kind::None;
    }
    switch (dom::inputKindOf(el)) {
        case dom::InputKind::Checkbox:
        case dom::InputKind::Radio: {
            // Without its own look the page's CSS draws it, in one state only.
            const std::string look = styleOf(el, "appearance");
            if (look.empty() || look == "none") return Kind::None;
            return dom::inputKindOf(el) == dom::InputKind::Radio ? Kind::Radio : Kind::Check;
        }
        case dom::InputKind::Hidden:
        case dom::InputKind::Range:
        case dom::InputKind::Color:
        case dom::InputKind::File:
        case dom::InputKind::Submit:
        case dom::InputKind::Image:
        case dom::InputKind::Reset:
        case dom::InputKind::Button: return Kind::None;
        default: return Kind::Text;
    }
}

bool Fields::take(dom::Element* el, const Painter& p, float offsetX, float offsetY) {
    const Kind kind = kindOf(el);
    if (kind == Kind::None || taken_.count(el)) return false;
    if (std::any_of(pending_.begin(), pending_.end(), [&](const Widget& w) { return w.element == el; })) return false;
    const gfx::Matrix& m = p.matrix();
    if (m.perspective() || std::abs(m.b) > 1e-4f || std::abs(m.c) > 1e-4f || !(m.a > 0) || !(m.d > 0)) return false;

    // The padding box; of a button, a little more, for what is drawn on its edge.
    const auto& box = el->layoutBox();
    const float round = kind == Kind::Check || kind == Kind::Radio ? 1.0f : 0.0f;
    Widget w;
    w.element = el;
    w.kind = kind;
    w.insetX = box.padding.left + round;
    w.insetY = box.padding.top + round;
    w.width = box.contentRect.width + box.padding.left + box.padding.right + 2 * round;
    w.height = box.contentRect.height + box.padding.top + box.padding.bottom + 2 * round;
    if (!(box.contentRect.width > 0) || !(box.contentRect.height > 0)) return false;
    w.box = m.map(gfx::Rect::xywh(box.contentRect.x + offsetX - w.insetX, box.contentRect.y + offsetY - w.insetY, w.width, w.height));
    w.scaleX = m.a;
    w.scaleY = m.d;
    const gfx::Rect& clip = p.clipBounds();
    if (!gfx::Rect{clip.left - 2, clip.top - 2, clip.right + 2, clip.bottom + 2}.contains(w.box)) return false;
    pending_.push_back(w);
    return true;
}

// `state`: 1 or 0, a button on or off; -1, a control as it is.
int Fields::look(Pool& pool, render::Renderer& shaper, const Widget& w, int state) {
    Painter p(pool, w.width, w.height, false);
    // A password's length is not told either.
    if (dom::inputKindOf(w.element) != dom::InputKind::Password || w.kind != Kind::Text) {
        PdfRenderer r(p, shaper);
        const auto& box = w.element->layoutBox();
        const auto& style = w.element->computedStyle();
        const float x = w.insetX - box.contentRect.x, y = w.insetY - box.contentRect.y;
        if (layout::ElInput* input = w.element->inputControl()) {
            if (state >= 0) input->drawAs(state == 1);
            input->draw(&r, box, style, x, y);
            input->drawAs(std::nullopt);
        } else if (layout::ElTextarea* area = w.element->textareaControl()) {
            area->draw(&r, box, style, x, y);
        } else if (layout::ElSelect* select = w.element->selectControl()) {
            select->draw(&r, box, style, x, y);
        }
    }
    const Painter::Content c = p.finish();
    std::string dict = "/Type /XObject /Subtype /Form /BBox [0 0 ";
    putNums(dict, {w.width, w.height});
    dict += "] /Matrix [";   // from CSS px, y down
    putNums(dict, {w.scaleX * kPoint, 0, 0, -w.scaleY * kPoint, 0, w.height * w.scaleY * kPoint}, 5);
    return pool.doc.addStream(dict + "] /Resources " + c.resources, c.operators);
}

void Fields::settle(Pool& pool, render::Renderer& shaper, size_t sheet, float height) {
    for (Widget& w : pending_) {
        w.sheet = sheet;
        w.sheetHeight = height;
        w.object = pool.doc.reserve();
        if (w.kind == Kind::Check || w.kind == Kind::Radio) {
            w.shown = look(pool, shaper, w, 1);
            w.off = look(pool, shaper, w, 0);
        } else {
            w.shown = look(pool, shaper, w, -1);
        }
        taken_.insert(w.element);
        widgets_.push_back(w);
    }
    pending_.clear();
}

// ---- The form ---------------------------------------------------------------------

// Puts a field among the names, its own changed where another has it.
int Fields::nameField(std::vector<Name>& names, std::string name, int field) const {
    const auto kidOf = [&](int at, std::string_view part) {
        for (const int k : names[size_t(at)].kids)
            if (names[size_t(k)].part == part) return k;
        return -1;
    };
    const auto partsOf = [](const std::string& text) {
        std::vector<std::string> parts(1);
        for (const char c : text) {
            if (c == '.') parts.emplace_back();
            else parts.back() += c;
        }
        return parts;
    };
    std::vector<std::string> parts = partsOf(name);
    bool dotted = std::none_of(parts.begin(), parts.end(), [](const std::string& s) { return s.empty(); });
    for (int at = 0, i = 0; dotted && i + 1 < int(parts.size()); ++i) {
        at = kidOf(at, parts[size_t(i)]);
        if (at < 0) break;
        if (names[size_t(at)].field >= 0) dotted = false;   // a field itself, which holds no others
    }
    if (!dotted) {
        std::replace(name.begin(), name.end(), '.', '_');
        parts.assign(1, name);
    }

    int at = 0;
    const auto add = [&](std::string part) {
        const int made = int(names.size());
        Name n;
        n.part = std::move(part);
        n.parent = at;
        names.push_back(std::move(n));
        names[size_t(at)].kids.push_back(made);
        return made;
    };
    for (size_t i = 0; i + 1 < parts.size(); ++i) {
        const int next = kidOf(at, parts[i]);
        at = next >= 0 ? next : add(parts[i]);
    }
    std::string last = parts.back();
    for (int n = 2; kidOf(at, last) >= 0; ++n) last = parts.back() + "-" + std::to_string(n);
    const int made = add(std::move(last));
    names[size_t(made)].field = field;
    return made;
}

std::string Fields::widgetBody(const Widget& w, const std::vector<int>& pages, Tags* tags) const {
    std::string out = " /Type /Annot /Subtype /Widget /F 4 /Rect [";
    putNums(out, {w.box.left * kPoint, (w.sheetHeight - w.box.bottom) * kPoint, w.box.right * kPoint, (w.sheetHeight - w.box.top) * kPoint}, 2);
    out += "] /P " + Doc::ref(pages[w.sheet]);
    if (tags) out += " /StructParent " + std::to_string(tags->annotation(w.element, false, w.object, w.sheet, true));
    return out;
}

std::string Fields::textBody(const Widget& w, std::string& fonts) const {
    const dom::Element* el = w.element;
    const dom::InputKind kind = dom::inputKindOf(el);
    const bool secret = w.kind == Kind::Text && kind == dom::InputKind::Password;
    const std::string value = secret ? std::string() : dom::liveValue(el);
    int flag = commonFlags(el);
    if (el->hasAttribute("readonly") && (w.kind == Kind::Area || dom::readOnlyApplies(kind))) flag |= kReadOnly;
    if (w.kind == Kind::Area) flag |= kMultiline;
    if (secret) flag |= kPassword;
    std::string out = " /FT /Tx" + flags(flag) + defaultLook(el, w.scaleY, fonts);
    if (!value.empty()) out += " /V " + textString(value);
    const int most = std::atoi(el->getAttribute("maxlength").c_str());
    if (most > 0 && (w.kind == Kind::Area || dom::selectionApplies(el) || kind == dom::InputKind::Email) &&
        utf16be(value).size() / 2 <= size_t(most))
        out += " /MaxLen " + std::to_string(most);
    return out;
}

std::string Fields::choiceBody(const Widget& w, std::string& fonts) const {
    const dom::Element* el = w.element;
    const bool many = el->hasAttribute("multiple");
    int flag = commonFlags(el);
    if (many) flag |= kMany;
    else if (dom::displaySizeOf(el) <= 1) flag |= kCombo;

    std::string options, values, places;
    int at = 0, chosen = 0;
    for (const dom::Element* o : dom::optionsOf(el)) {
        const bool on = dom::isSelected(o);
        if (!on && dom::isOptionDisabled(o)) continue;   // it cannot be chosen
        const std::string value = textString(dom::optionValue(o));
        options += "[" + value + " " + textString(dom::optionLabel(o)) + "] ";
        if (on && (many || chosen == 0)) {
            values += (chosen++ ? " " : "") + value;
            places += std::to_string(at) + " ";
        }
        ++at;
    }
    std::string out = " /FT /Ch" + flags(flag) + defaultLook(el, w.scaleY, fonts) + " /Opt [ " + options + "]";
    if (chosen == 1) out += " /V " + values;
    else if (chosen > 1) out += " /V [" + values + "]";
    if (many && chosen > 0) out += " /I [" + places + "]";
    return out;
}

int Fields::write(Doc& doc, const std::vector<int>& pages, Tags* tags) {
    if (widgets_.empty()) return 0;
    std::vector<Field> fields;
    std::vector<Name> names(1);
    std::map<const dom::Element*, size_t> groups;   // by the first of a radio group
    for (size_t i = 0; i < widgets_.size(); ++i) {
        const Widget& w = widgets_[i];
        if (w.kind == Kind::Radio) {
            const std::vector<dom::Element*> group = dom::radioGroupOf(w.element);
            const auto [it, fresh] = groups.try_emplace(group.empty() ? w.element : group.front(), fields.size());
            if (!fresh) {
                fields[it->second].widgets.push_back(i);
                continue;
            }
        }
        std::string called = w.element->getAttribute("name");
        if (called.empty()) called = w.element->getAttribute("id");
        nameField(names, called.empty() ? std::string("field") : called, int(fields.size()));
        fields.push_back(Field{{i}});
    }
    // A field in one place is one object with its annotation.
    for (size_t n = 1; n < names.size(); ++n) {
        Name& at = names[n];
        const bool merged = at.field >= 0 && widgets_[fields[size_t(at.field)].widgets[0]].kind != Kind::Radio;
        at.object = merged ? widgets_[fields[size_t(at.field)].widgets[0]].object : doc.reserve();
    }

    std::string fonts;
    for (size_t n = 1; n < names.size(); ++n) {
        const Name& at = names[n];
        std::string body = "<< /T " + textString(at.part);
        if (at.parent > 0) body += " /Parent " + Doc::ref(names[size_t(at.parent)].object);
        if (at.field < 0) {
            body += " /Kids [ ";
            for (const int k : at.kids) body += Doc::ref(names[size_t(k)].object) + " ";
            doc.set(at.object, body + "] >>");
            continue;
        }
        const std::vector<size_t>& of = fields[size_t(at.field)].widgets;
        const Widget& first = widgets_[of[0]];
        if (first.kind != Kind::Radio) {
            body += " /TU " + textString(labelOf(first.element)) + widgetBody(first, pages, tags);
            if (first.kind == Kind::Check) {
                const States states = statesOf({valueOf(first.element)});
                const std::string on = name(states.names[0]), is = dom::isChecked(first.element) ? on : std::string("/Off");
                body += " /FT /Btn" + flags(commonFlags(first.element)) + states.more + " /V " + is + " /AS " + is + " /AP << /N << " + on +
                        " " + Doc::ref(first.shown) + " /Off " + Doc::ref(first.off) + " >> >>";
            } else {
                body += (first.kind == Kind::Choice ? choiceBody(first, fonts) : textBody(first, fonts)) + " /AP << /N " +
                        Doc::ref(first.shown) + " >>";
            }
            doc.set(at.object, body + " >>");
            continue;
        }

        std::vector<std::string> values;
        int flag = kRadio | kNoToggleToOff | kReadOnly | kNoExport;
        for (const size_t i : of) {
            const int own = commonFlags(widgets_[i].element);
            values.push_back(valueOf(widgets_[i].element));
            if (!(own & kReadOnly)) flag &= ~(kReadOnly | kNoExport);
            flag |= own & kRequired;
        }
        const States states = statesOf(values);
        std::string kids, on = "/Off";
        for (size_t k = 0; k < of.size(); ++k) {
            const Widget& w = widgets_[of[k]];
            const std::string state = name(states.names[k]);
            const bool is = dom::isChecked(w.element);
            if (is) on = state;
            kids += Doc::ref(w.object) + " ";
            doc.set(w.object, "<< /Parent " + Doc::ref(at.object) + " /TU " + textString(labelOf(w.element)) + widgetBody(w, pages, tags) +
                                  " /AS " + (is ? state : std::string("/Off")) + " /AP << /N << " + state + " " + Doc::ref(w.shown) +
                                  " /Off " + Doc::ref(w.off) + " >> >> >>");
        }
        doc.set(at.object, body + " /TU " + textString(at.part) + " /FT /Btn" + flags(flag) + states.more + " /V " + on + " /Kids [ " +
                               kids + "] >>");
    }

    std::string top;
    for (const int k : names[0].kids) top += Doc::ref(names[size_t(k)].object) + " ";
    std::string form = "<< /Fields [ " + top + "]";
    if (!fonts.empty()) form += " /DR << /Font << " + fontsOf(fonts) + ">> >>";
    return doc.add(form + " >>");
}

std::string Fields::annotations(size_t sheet) const {
    std::string out;
    for (const Widget& w : widgets_)
        if (w.sheet == sheet) out += Doc::ref(w.object) + " ";
    return out;
}

} // namespace bro::pdf::write
