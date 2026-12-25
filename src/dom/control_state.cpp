#include "dom/control_state.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "dom/replaced_control.h"
#include "dom/selected_content.h"
#include "dom/shadow_root.h"
#include "dom/text_node.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <unordered_set>
#include <utility>

namespace bro::dom {

ControlState& Element::ensureControlState() {
    ElementRareData& r = ensureRare();
    if (!r.controlState) r.controlState = std::make_shared<ControlState>();
    return *r.controlState;
}

namespace {

ValueSanitizer s_sanitizer = nullptr;
ValueSanitizer s_typedReader = nullptr;
// Whether there has been a radio button at all: a tree insertion looks for
// them only then.
bool s_radios = false;

std::string sanitized(const Element* el, InputKind kind, std::string value) {
    return s_sanitizer ? s_sanitizer(el, kind, std::move(value)) : value;
}

constexpr std::array<std::pair<std::string_view, InputKind>, 22> kKinds{{
    {"text", InputKind::Text}, {"hidden", InputKind::Hidden}, {"search", InputKind::Search}, {"tel", InputKind::Tel},
    {"url", InputKind::Url}, {"email", InputKind::Email}, {"password", InputKind::Password}, {"date", InputKind::Date},
    {"month", InputKind::Month}, {"week", InputKind::Week}, {"time", InputKind::Time},
    {"datetime-local", InputKind::LocalDateTime}, {"number", InputKind::Number}, {"range", InputKind::Range},
    {"color", InputKind::Color}, {"checkbox", InputKind::Checkbox}, {"radio", InputKind::Radio},
    {"file", InputKind::File}, {"submit", InputKind::Submit}, {"image", InputKind::Image}, {"reset", InputKind::Reset},
    {"button", InputKind::Button},
}};

bool isSelectableKind(InputKind k) {
    return k == InputKind::Text || k == InputKind::Search || k == InputKind::Url || k == InputKind::Tel ||
           k == InputKind::Password;
}

const ControlState* stateOf(const Element* el) { return el ? el->controlState() : nullptr; }

// The element behind a child node: a fragment is one in storage only.
Element* asElement(Node* n) {
    return n && n->nodeType() == NodeType::Element ? static_cast<Element*>(n) : nullptr;
}

// Every element under `root`, in tree order, until `fn` answers true.
template <typename Fn>
bool walkElements(const Node* root, Fn&& fn) {
    for (Node* n : root->childNodes()) {
        Element* el = asElement(n);
        if (!el) continue;
        if (fn(el) || walkElements(el, fn)) return true;
    }
    return false;
}

// What the value state holds for an input of that kind.
std::string valueAs(const Element* el, InputKind kind) {
    const ControlState* s = stateOf(el);
    if (s && s->valueDirty) {
        if (!s->typed) return s->value;
        return s_typedReader ? s_typedReader(el, kind, s->value) : sanitized(el, kind, s->value);
    }
    return sanitized(el, kind, el->getAttribute("value"));
}

// What comes after the last separator of a path.
std::string fileName(const std::string& path) {
    const size_t cut = path.find_last_of("/\\");
    return cut == std::string::npos ? path : path.substr(cut + 1);
}

}  // namespace

void setValueSanitizer(ValueSanitizer fn) { s_sanitizer = fn; }
void setTypedReader(ValueSanitizer fn) { s_typedReader = fn; }

bool isHtmlTag(const Element* el, std::string_view upper) {
    if (!el || el->ns() != Element::Namespace::HTML) return false;
    const std::string& t = el->tagName();
    if (t.size() != upper.size()) return false;
    for (size_t i = 0; i < t.size(); ++i) {
        const char c = t[i] >= 'a' && t[i] <= 'z' ? static_cast<char>(t[i] - 'a' + 'A') : t[i];
        if (c != upper[i]) return false;
    }
    return true;
}

InputKind inputKindNamed(std::string_view type) {
    for (const auto& [name, kind] : kKinds) {
        if (name.size() != type.size()) continue;
        const bool same = std::equal(name.begin(), name.end(), type.begin(), [](char a, char b) {
            return a == (b >= 'A' && b <= 'Z' ? static_cast<char>(b - 'A' + 'a') : b);
        });
        if (same) return kind;
    }
    return InputKind::Text;
}

InputKind inputKindOf(const Element* el) {
    return isHtmlTag(el, "INPUT") ? inputKindNamed(el->getAttribute("type")) : InputKind::Text;
}

ValueMode valueModeOf(InputKind kind) {
    switch (kind) {
        case InputKind::Hidden:
        case InputKind::Submit:
        case InputKind::Image:
        case InputKind::Reset:
        case InputKind::Button: return ValueMode::Default;
        case InputKind::Checkbox:
        case InputKind::Radio: return ValueMode::DefaultOn;
        case InputKind::File: return ValueMode::Filename;
        default: return ValueMode::Value;
    }
}

bool readOnlyApplies(InputKind kind) {
    switch (kind) {
        case InputKind::Hidden:
        case InputKind::Range:
        case InputKind::Color:
        case InputKind::Checkbox:
        case InputKind::Radio:
        case InputKind::File:
        case InputKind::Submit:
        case InputKind::Image:
        case InputKind::Reset:
        case InputKind::Button: return false;
        default: return true;
    }
}

bool requiredApplies(InputKind kind) {
    return readOnlyApplies(kind) || kind == InputKind::Checkbox || kind == InputKind::Radio || kind == InputKind::File;
}

bool placeholderApplies(InputKind kind) {
    return isSelectableKind(kind) || kind == InputKind::Email || kind == InputKind::Number;
}

ButtonKind buttonKindOf(const Element* el) {
    if (isHtmlTag(el, "INPUT")) {
        switch (inputKindOf(el)) {
            case InputKind::Submit:
            case InputKind::Image: return ButtonKind::Submit;
            case InputKind::Reset: return ButtonKind::Reset;
            case InputKind::Button: return ButtonKind::Button;
            default: return ButtonKind::None;
        }
    }
    if (!isHtmlTag(el, "BUTTON")) return ButtonKind::None;
    std::string type = el->getAttribute("type");
    for (char& c : type)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (type == "submit") return ButtonKind::Submit;
    if (type == "reset") return ButtonKind::Reset;
    if (type == "button") return ButtonKind::Button;
    return el->hasAttribute("command") || el->hasAttribute("commandfor") ? ButtonKind::Button : ButtonKind::Submit;
}

bool canBeDisabled(const Element* el) {
    for (const char* tag : {"INPUT", "BUTTON", "SELECT", "TEXTAREA", "OPTION", "OPTGROUP", "FIELDSET"})
        if (isHtmlTag(el, tag)) return true;
    return isFormAssociatedCustom(el);
}

bool isReadWrite(const Element* el) {
    if (!el) return false;
    const bool input = isHtmlTag(el, "INPUT");
    if (input || isHtmlTag(el, "TEXTAREA")) {
        return (!input || readOnlyApplies(inputKindOf(el))) && !el->hasAttribute("readonly") && !isDisabledControl(el);
    }
    for (const Element* e = el; e; e = e->parentElement()) {
        if (!e->hasAttribute("contenteditable")) continue;
        std::string v = e->getAttribute("contenteditable");
        for (char& c : v)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (v == "false") return false;
        if (v.empty() || v == "true" || v == "plaintext-only") return true;
    }
    return false;
}

bool showsPlaceholder(const Element* el) {
    if (!el || !el->hasAttribute("placeholder")) return false;
    if (!isHtmlTag(el, "TEXTAREA") && !(isHtmlTag(el, "INPUT") && placeholderApplies(inputKindOf(el)))) return false;
    return editText(el).empty();
}

bool selectionApplies(const Element* el) {
    return isHtmlTag(el, "TEXTAREA") || (isHtmlTag(el, "INPUT") && isSelectableKind(inputKindOf(el)));
}

void noteControlChange(Element* el) {
    Document* doc = el->document();
    if (doc) doc->invalidateHasAround(el, /*includeSelf=*/false);
    el->noteValidityInput();
    el->markDirty();
    // field-sizing: content: its size follows what is in it.
    Element* sized = isHtmlTag(el, "OPTION") ? selectOf(el) : el;
    if (sized) {
        const auto it = sized->computedStyle().find("field-sizing");
        if (it != sized->computedStyle().end() && it->second == "content") sized->markLayoutDirty();
    }
    if (doc && doc->siblingQualifiers()) el->markLaterSiblingsDirty();
}

// ---- Values -----------------------------------------------------------------

std::string withNewlines(const std::string& text) {
    if (text.find('\r') == std::string::npos) return text;
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\r') {
            out += text[i];
            continue;
        }
        out += '\n';
        if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
    }
    return out;
}

std::string childText(const Element* el) {
    std::string out;
    if (!el) return out;
    for (Node* n : el->childNodes())
        if (n->nodeType() == NodeType::Text) out += static_cast<TextNode*>(n)->data();
    return out;
}

std::string liveValue(const Element* el) {
    if (isHtmlTag(el, "TEXTAREA")) {
        const ControlState* s = stateOf(el);
        return s && s->valueDirty ? s->value : withNewlines(childText(el));
    }
    if (!isHtmlTag(el, "INPUT")) return el ? el->getAttribute("value") : std::string();
    const InputKind kind = inputKindOf(el);
    switch (valueModeOf(kind)) {
        case ValueMode::Default: return el->getAttribute("value");
        case ValueMode::DefaultOn: return el->hasAttribute("value") ? el->getAttribute("value") : std::string("on");
        case ValueMode::Filename: {
            const std::vector<std::string>& files = el->selectedFiles();
            return files.empty() ? std::string() : "C:\\fakepath\\" + fileName(files.front());
        }
        case ValueMode::Value: break;
    }
    return valueAs(el, kind);
}

bool setLiveValue(Element* el, const std::string& value) {
    if (!el) return false;
    const bool area = isHtmlTag(el, "TEXTAREA");
    if (!area && !isHtmlTag(el, "INPUT")) {
        el->setAttribute("value", value);
        return true;
    }
    const InputKind kind = inputKindOf(el);
    const ValueMode mode = area ? ValueMode::Value : valueModeOf(kind);
    if (mode == ValueMode::Filename) {
        if (value.empty() && !el->selectedFiles().empty()) {
            el->setSelectedFiles({});
            noteControlChange(el);
        }
        return false;
    }
    if (mode != ValueMode::Value) {
        el->setAttribute("value", value);
        return true;
    }
    const std::string before = liveValue(el);
    ControlState& s = el->ensureControlState();
    s.value = area ? withNewlines(value) : sanitized(el, kind, value);
    s.valueDirty = true;
    s.typed = false;
    const bool changed = s.value != before;
    if (changed) s.direction = SelectionDirection::None;
    noteControlChange(el);
    return changed;
}

std::string editText(const Element* el) {
    const ControlState* s = stateOf(el);
    if (s && s->valueDirty && s->typed) return s->value;
    return liveValue(el);
}

void setEditText(Element* el, const std::string& text) {
    if (!el) return;
    if (isHtmlTag(el, "INPUT") && valueModeOf(inputKindOf(el)) != ValueMode::Value) {
        el->setAttribute("value", text);
        return;
    }
    ControlState& s = el->ensureControlState();
    s.value = isHtmlTag(el, "TEXTAREA") ? withNewlines(text) : text;
    s.valueDirty = true;
    s.typed = true;
    noteControlChange(el);
}

int initialCaretOf(Element* el) {
    const ControlState* s = stateOf(el);
    if (!s || !s->caretAtEnd) return 0;
    el->ensureControlState().caretAtEnd = false;
    return static_cast<int>(editText(el).size());
}

bool wasTyped(const Element* el) {
    const ControlState* s = stateOf(el);
    return s && s->valueDirty && s->typed;
}

bool hasBadInput(const Element* el) {
    if (!wasTyped(el) || !isHtmlTag(el, "INPUT")) return false;
    const std::string& text = stateOf(el)->value;
    switch (inputKindOf(el)) {
        case InputKind::Date:
        case InputKind::Month:
        case InputKind::Week:
        case InputKind::Time:
        case InputKind::LocalDateTime:
        case InputKind::Number: return !text.empty() && liveValue(el).empty();
        default: return false;
    }
}

void resetControlState(Element* el) {
    if (!el) return;
    if (isHtmlTag(el, "INPUT") || isHtmlTag(el, "TEXTAREA")) {
        el->setSelectedFiles({});
        if (el->controlState()) {
            ControlState& s = el->ensureControlState();
            s.value.clear();
            s.valueDirty = s.typed = s.checkedDirty = false;
            s.checked = -1;
        }
        if (isRadio(el) && isChecked(el)) {
            for (Element* other : radioGroupOf(el))
                if (other != el && isChecked(other)) {
                    other->ensureControlState().checked = 0;
                    noteControlChange(other);
                }
        }
    } else if (isHtmlTag(el, "SELECT")) {
        for (Element* o : optionsOf(el)) {
            if (!o->controlState()) continue;
            ControlState& s = o->ensureControlState();
            s.selected = -1;
            s.selectedDirty = false;
            noteControlChange(o);
        }
        el->ensureControlState().unsettled = true;
    } else if (isHtmlTag(el, "OUTPUT")) {
        el->setTextContent(outputDefault(el));
        if (el->controlState()) {
            el->ensureControlState().valueDirty = false;
            el->ensureControlState().value.clear();
        }
    } else {
        return;
    }
    el->setUserTouched(false);
    noteControlChange(el);
    if (isHtmlTag(el, "SELECT")) tellSelectedness(el, SelectednessNews::Changed);
}

std::string outputDefault(const Element* el) {
    const ControlState* s = stateOf(el);
    return s && s->valueDirty ? s->value : el ? el->textContent() : std::string();
}

void setOutputDefault(Element* el, const std::string& value) {
    const ControlState* s = stateOf(el);
    if (s && s->valueDirty) el->ensureControlState().value = value;
    else el->setTextContent(value);
}

void setOutputValue(Element* el, const std::string& value) {
    std::string was = outputDefault(el);
    ControlState& s = el->ensureControlState();
    s.value = std::move(was);
    s.valueDirty = true;
    el->setTextContent(value);
}

// ---- Checkedness ------------------------------------------------------------

bool isChecked(const Element* el) {
    if (!el) return false;
    const ControlState* s = stateOf(el);
    return s && s->checked >= 0 ? s->checked != 0 : el->hasAttribute("checked");
}

bool isRadio(const Element* el) { return isHtmlTag(el, "INPUT") && inputKindOf(el) == InputKind::Radio; }

std::vector<Element*> radioGroupOf(const Element* el) {
    std::vector<Element*> out;
    if (!isRadio(el)) return out;
    const std::string& name = el->getAttribute("name");
    if (name.empty()) return {const_cast<Element*>(el)};
    const Element* owner = formOwner(el);
    const Node* root = treeRootOf(el);
    if (root == el) return {const_cast<Element*>(el)};
    walkElements(root, [&](Element* e) {
        if (e == el || (isRadio(e) && e->getAttribute("name") == name && formOwner(e) == owner)) out.push_back(e);
        return false;
    });
    return out;
}

namespace {

// The others of a checked radio's group are not.
void uncheckOthers(Element* el) {
    for (Element* other : radioGroupOf(el)) {
        if (other == el) continue;
        if (isChecked(other)) other->ensureControlState().checked = 0;
        noteControlChange(other);  // :indeterminate, and :invalid of a required one
    }
}

// Every radio of that name in the element's tree matches anew.
void noteRadiosNamed(const Element* el, const std::string& name) {
    if (name.empty()) return;
    walkElements(treeRootOf(el), [&](Element* e) {
        if (e != el && isRadio(e) && e->getAttribute("name") == name) noteControlChange(e);
        return false;
    });
}

}  // namespace

void setChecked(Element* el, bool on) {
    if (!el) return;
    const bool was = isChecked(el);
    ControlState& s = el->ensureControlState();
    s.checked = on ? 1 : 0;
    s.checkedDirty = true;
    if (isRadio(el)) {
        if (on) uncheckOthers(el);
        else if (was) noteRadiosNamed(el, el->getAttribute("name"));
    }
    if (was != on) noteControlChange(el);
}

bool isIndeterminate(const Element* el) {
    const ControlState* s = stateOf(el);
    return s && s->indeterminate;
}

void setIndeterminate(Element* el, bool on) {
    if (!el || isIndeterminate(el) == on) return;
    el->ensureControlState().indeterminate = on;
    noteControlChange(el);
}

bool matchesIndeterminate(const Element* el) {
    if (isHtmlTag(el, "PROGRESS")) return !el->hasAttribute("value");
    if (!isHtmlTag(el, "INPUT")) return false;
    const InputKind kind = inputKindOf(el);
    if (kind == InputKind::Checkbox) return isIndeterminate(el) && !el->hasAttribute("switch");
    if (kind != InputKind::Radio) return false;
    const std::vector<Element*> group = radioGroupOf(el);
    return std::none_of(group.begin(), group.end(), [](const Element* e) { return isChecked(e); });
}

// ---- Options ----------------------------------------------------------------

namespace {

void collectOptions(const Element* under, bool inGroup, std::vector<Element*>& out) {
    for (Node* n : under->childNodes()) {
        Element* el = asElement(n);
        if (!el) continue;
        if (isHtmlTag(el, "OPTION")) out.push_back(el);
        else if (isHtmlTag(el, "HR") || isHtmlTag(el, "DATALIST") || isHtmlTag(el, "SELECT")) continue;
        else if (isHtmlTag(el, "OPTGROUP")) {
            if (!inGroup) collectOptions(el, true, out);
        } else collectOptions(el, inGroup, out);
    }
}

bool rawSelected(const Element* option) {
    const ControlState* s = stateOf(option);
    return s && s->selected >= 0 ? s->selected != 0 : option->hasAttribute("selected");
}

void setRawSelected(Element* option, bool on) {
    if (rawSelected(option) == on) return;
    option->ensureControlState().selected = on ? 1 : 0;
    noteControlChange(option);
}

int displaySize(const std::string& size, bool multiple) {
    const long n = std::strtol(size.c_str(), nullptr, 10);
    if (n > 0 && n < 1 << 20) return static_cast<int>(n);
    return multiple ? 4 : 1;
}

// The selectedness setting algorithm: a drop-down box always has a selected
// option when one is enabled, and a select without `multiple` never has two.
void settle(const Element* select, bool multiple, int size) {
    if (!select) return;
    const ControlState* s = stateOf(select);
    if (s && !s->unsettled) return;
    const_cast<Element*>(select)->ensureControlState().unsettled = false;
    if (multiple) return;
    Element* chosen = nullptr;
    const std::vector<Element*> options = optionsOf(select);
    for (Element* o : options)
        if (rawSelected(o)) chosen = o;
    if (!chosen && size == 1) {
        for (Element* o : options)
            if (!isOptionDisabled(o)) {
                chosen = o;
                break;
            }
        if (chosen) chosen->ensureControlState().selected = 1;
    }
    for (Element* o : options)
        if (o != chosen && rawSelected(o)) o->ensureControlState().selected = 0;
}

void settle(const Element* select) {
    if (select) settle(select, select->hasAttribute("multiple"), displaySizeOf(select));
}

void unsettle(Element* select) {
    if (!select) return;
    select->ensureControlState().unsettled = true;
    noteControlChange(select);
}

void appendText(const Node* under, std::string& out) {
    for (Node* n : under->childNodes()) {
        if (n->nodeType() == NodeType::Text) {
            out += static_cast<TextNode*>(n)->data();
            continue;
        }
        const Element* el = asElement(n);
        if (!el || isHtmlTag(el, "SCRIPT") || isHtmlTag(el, "IMG")) continue;
        if (el->ns() == Element::Namespace::SVG && (el->tagName() == "script" || el->tagName() == "SCRIPT")) continue;
        appendText(el, out);
    }
}

// The select a node's options would belong to. A <selectedcontent>'s copies
// are nobody's.
Element* selectAround(Node* node) {
    for (Node* p = node; p; p = p->parentNode()) {
        Element* el = asElement(p);
        if (isHtmlTag(el, "SELECT")) return el;
        if (isHtmlTag(el, "SELECTEDCONTENT")) return nullptr;
    }
    return nullptr;
}

// `el` comes or goes: the select whose options that changes, or null.
Element* unsettleAround(Element* el) {
    const auto isPart = [](Element* e) { return isHtmlTag(e, "OPTION") || isHtmlTag(e, "OPTGROUP"); };
    const bool part = isPart(el);
    if (!part && el->childNodes().empty()) return nullptr;
    Element* select = selectAround(el->parentNode());
    if (!select || (!part && !walkElements(el, isPart))) return nullptr;
    unsettle(select);
    return select;
}

}  // namespace

std::vector<Element*> optionsOf(const Element* select) {
    std::vector<Element*> out;
    if (isHtmlTag(select, "SELECT")) collectOptions(select, false, out);
    return out;
}

Element* selectOf(const Element* option) {
    if (!isHtmlTag(option, "OPTION")) return nullptr;
    bool inGroup = false;
    for (Node* p = option->parentNode(); p; p = p->parentNode()) {
        Element* el = asElement(p);
        if (!el) return nullptr;
        if (isHtmlTag(el, "SELECT")) return el;
        if (isHtmlTag(el, "OPTION") || isHtmlTag(el, "HR") || isHtmlTag(el, "DATALIST")) return nullptr;
        if (isHtmlTag(el, "OPTGROUP")) {
            if (inGroup) return nullptr;
            inGroup = true;
        }
    }
    return nullptr;
}

Element* optgroupOf(const Element* option) {
    if (!option) return nullptr;
    for (Node* p = option->parentNode(); p; p = p->parentNode()) {
        Element* el = asElement(p);
        if (!el || isHtmlTag(el, "SELECT") || isHtmlTag(el, "OPTION") || isHtmlTag(el, "HR") ||
            isHtmlTag(el, "DATALIST"))
            return nullptr;
        if (isHtmlTag(el, "OPTGROUP")) return el;
    }
    return nullptr;
}

bool isOptionDisabled(const Element* option) {
    if (!option) return false;
    if (option->hasAttribute("disabled")) return true;
    const Element* group = optgroupOf(option);
    return group && group->hasAttribute("disabled");
}

int displaySizeOf(const Element* select) {
    return select ? displaySize(select->getAttribute("size"), select->hasAttribute("multiple")) : 1;
}

std::string optionText(const Element* option) {
    std::string raw, out;
    if (!option) return out;
    appendText(option, raw);
    out.reserve(raw.size());
    bool gap = false;
    for (const char c : raw) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f') {
            gap = !out.empty();
            continue;
        }
        if (gap) out += ' ';
        gap = false;
        out += c;
    }
    return out;
}

std::string optionValue(const Element* option) {
    if (!option) return {};
    return option->hasAttribute("value") ? option->getAttribute("value") : optionText(option);
}

std::string optionLabel(const Element* option) {
    if (!option) return {};
    const std::string& label = option->getAttribute("label");
    return label.empty() ? optionText(option) : label;
}

bool isSelected(const Element* option) {
    if (!option) return false;
    settle(selectOf(option));
    return rawSelected(option);
}

void setSelected(Element* option, bool on) {
    if (!option) return;
    Element* select = selectOf(option);
    settle(select);
    setRawSelected(option, on);
    ControlState& s = option->ensureControlState();
    s.selected = on ? 1 : 0;
    s.selectedDirty = true;
    if (!select) return;
    if (!select->hasAttribute("multiple")) {
        if (on) {
            for (Element* o : optionsOf(select))
                if (o != option) setRawSelected(o, false);
        } else {
            select->ensureControlState().unsettled = true;
        }
    }
    noteControlChange(select);
    tellSelectedness(select, SelectednessNews::Changed);
}

int selectedIndexOf(const Element* select) {
    if (!isHtmlTag(select, "SELECT")) return -1;
    settle(select);
    const std::vector<Element*> options = optionsOf(select);
    for (size_t i = 0; i < options.size(); ++i)
        if (rawSelected(options[i])) return static_cast<int>(i);
    return -1;
}

void setSelectedIndexOf(Element* select, int index) {
    if (!isHtmlTag(select, "SELECT")) return;
    const std::vector<Element*> options = optionsOf(select);
    for (size_t i = 0; i < options.size(); ++i) {
        const bool on = static_cast<int>(i) == index;
        setRawSelected(options[i], on);
        ControlState& s = options[i]->ensureControlState();
        s.selected = on ? 1 : 0;
        if (on) s.selectedDirty = true;
    }
    select->ensureControlState().unsettled = false;
    noteControlChange(select);
    tellSelectedness(select, SelectednessNews::Changed);
}

// ---- Called by the DOM ------------------------------------------------------

namespace {

// Every name attribute there has been: what a form is asked for that no
// element was ever named is answered without a look at its controls.
std::unordered_set<std::string>& namesGiven() {
    static std::unordered_set<std::string> names;
    return names;
}

}  // namespace

void noteControlName(const std::string& name) {
    if (!name.empty() && namesGiven().insert(name).second) Document::tellNewName(name);
}

bool nameEverGiven(const std::string& name) { return namesGiven().count(name) != 0; }

bool mayNameControl(const Document* doc, const std::string& name) {
    return namesGiven().count(name) != 0 || (doc && doc->hasIdCandidate(name));
}

ControlAttributeGuard::ControlAttributeGuard(Element* el, const std::string& name, const std::string* old) {
    if (name == "name") {
        el_ = el;
    } else if (isHtmlTag(el, "INPUT")) {
        if (name != "type" && name != "checked" && name != "form" && name != "multiple" &&
            name != "min" && name != "max" && name != "step" && name != "alpha" && name != "colorspace")
            return;
    } else if (isHtmlTag(el, "OPTION")) {
        if (name != "selected" && name != "disabled") return;
    } else if (isHtmlTag(el, "OPTGROUP")) {
        if (name != "disabled") return;
    } else if (isHtmlTag(el, "SELECT")) {
        if (name != "multiple" && name != "size") return;
    } else if (isHtmlTag(el, "FORM")) {
        if (name != "id" || !s_radios) return;
    } else {
        return;
    }
    el_ = el;
    name_ = name;
    if (old) old_ = *old;
}

namespace {

void inputTypeChanged(Element* el, InputKind from, InputKind to) {
    if (from == to) return;
    const ValueMode had = valueModeOf(from), has = valueModeOf(to);
    if (had == ValueMode::Value && (has == ValueMode::Default || has == ValueMode::DefaultOn)) {
        const std::string value = valueAs(el, from);
        if (el->controlState()) {
            ControlState& s = el->ensureControlState();
            s.value.clear();
            s.valueDirty = s.typed = false;
        }
        if (!value.empty()) el->setAttribute("value", value);
    } else if (had == ValueMode::Value && has == ValueMode::Value) {
        if (const ControlState* s = stateOf(el); s && s->valueDirty) {
            std::string value = sanitized(el, to, valueAs(el, from));
            ControlState& w = el->ensureControlState();
            w.value = std::move(value);
            w.typed = false;
        }
    } else if (el->controlState()) {
        ControlState& s = el->ensureControlState();
        s.value.clear();
        s.valueDirty = s.typed = false;
    }
    if (from == InputKind::File) el->setSelectedFiles({});
    if (!isSelectableKind(from) && isSelectableKind(to)) {
        if (ReplacedControl* control = el->replacedControl()) control->resetTextSelection();
        if (el->controlState()) {
            el->ensureControlState().direction = SelectionDirection::None;
            el->ensureControlState().caretAtEnd = false;
        }
    }
    if (to == InputKind::Radio) s_radios = true;
}

void inputAttributeChanged(Element* el, const std::string& name, const std::string* old) {
    if (name == "type") {
        const InputKind from = inputKindNamed(old ? *old : std::string()), to = inputKindOf(el);
        inputTypeChanged(el, from, to);
        if (!isChecked(el)) return;
        if (to == InputKind::Radio) uncheckOthers(el);
        else if (from == InputKind::Radio) noteRadiosNamed(el, el->getAttribute("name"));
        return;
    }
    if (name == "checked") {
        const ControlState* s = stateOf(el);
        if (s && s->checkedDirty) return;
        if (s) el->ensureControlState().checked = -1;
        if (!isRadio(el)) return;
        if (isChecked(el)) uncheckOthers(el);
        else noteRadiosNamed(el, el->getAttribute("name"));
        return;
    }
    if (name == "name" || name == "form") {
        if (!isRadio(el)) return;
        if (isChecked(el)) uncheckOthers(el);
        noteRadiosNamed(el, el->getAttribute("name"));
        if (name == "name" && old) noteRadiosNamed(el, *old);
        return;
    }
    // multiple (an email's), min, max, step, alpha, colorspace: the value is
    // sanitized by them.
    if (const ControlState* s = stateOf(el); s && s->valueDirty && !s->typed) {
        std::string value = sanitized(el, inputKindOf(el), s->value);
        el->ensureControlState().value = std::move(value);
    }
}

void selectAttributeChanged(Element* select, const std::string& name, const std::string* old) {
    // Its options stood as the attributes before had them.
    const bool multiple = select->hasAttribute("multiple");
    const bool wasMultiple = name == "multiple" ? old != nullptr : multiple;
    const std::string size = name == "size" ? (old ? *old : std::string()) : select->getAttribute("size");
    settle(select, wasMultiple, displaySize(size, wasMultiple));
    if (wasMultiple && !multiple) {
        bool kept = false;
        for (Element* o : optionsOf(select)) {
            if (!rawSelected(o)) continue;
            if (kept) setRawSelected(o, false);
            kept = true;
        }
    }
    unsettle(select);
    tellSelectedness(select, wasMultiple && !multiple ? SelectednessNews::Single : SelectednessNews::Changed);
}

// An option's attribute, or its optgroup's, changed.
void optionsChanged(Element* select) {
    unsettle(select);
    tellSelectedness(select, SelectednessNews::Changed);
}

}  // namespace

void controlAttributeChanged(Element* el, const std::string& name, const std::string* old) {
    if (name == "name") {
        noteControlName(el->getAttribute(name));
        if (!isHtmlTag(el, "INPUT")) return;
    }
    if (isHtmlTag(el, "INPUT")) {
        inputAttributeChanged(el, name, old);
    } else if (isHtmlTag(el, "FORM")) {
        // Its id: the radios that named it, or do now, change groups.
        const std::string now = el->getAttribute("id"), was = old ? *old : std::string();
        walkElements(treeRootOf(el), [&](Element* e) {
            if (!isRadio(e) || !e->hasAttribute("form") || !isChecked(e)) return false;
            const std::string& form = e->getAttribute("form");
            if (!form.empty() && (form == now || form == was)) uncheckOthers(e);
            return false;
        });
    } else if (isHtmlTag(el, "SELECT")) {
        selectAttributeChanged(el, name, old);
    } else if (isHtmlTag(el, "OPTGROUP")) {
        for (Element* o : el->children()) noteControlChange(o);
        optionsChanged(selectAround(el));
    } else if (isHtmlTag(el, "OPTION")) {
        Element* select = selectOf(el);
        if (name == "disabled") {
            optionsChanged(select);
            return;
        }
        const ControlState* s = stateOf(el);
        const bool dirty = s && s->selectedDirty;
        if (!dirty) {
            // `selected` came or went.
            if (s) el->ensureControlState().selected = -1;
            if (select && rawSelected(el) && !select->hasAttribute("multiple")) {
                for (Element* o : optionsOf(select))
                    if (o != el) setRawSelected(o, false);
            }
        }
        optionsChanged(select);
    }
}

void controlInserted(Node* child) {
    Element* el = asElement(child);
    if (!el) return;
    if (isHtmlTag(el, "SELECTEDCONTENT")) noteSelectedContentElement();
    unsettleAround(el);
    if (!s_radios) return;
    auto settleRadio = [](Element* e) {
        if (isRadio(e) && isChecked(e)) uncheckOthers(e);
        return false;
    };
    settleRadio(el);
    walkElements(el, settleRadio);
}

void controlRemoving(Node* child) {
    if (!child) return;
    Element* parent = asElement(child->parentNode());
    if (parent && isHtmlTag(parent, "TEXTAREA")) {
        const ControlState* s = stateOf(parent);
        if (!(s && s->valueDirty))
            if (ReplacedControl* control = parent->replacedControl()) control->resetTextSelection();
    }
    Element* el = asElement(child);
    if (!el) return;
    tellSelectedness(unsettleAround(el), SelectednessNews::Left);
    if (!s_radios) return;
    auto noteGroup = [](Element* e) {
        if (isRadio(e) && isChecked(e)) noteRadiosNamed(e, e->getAttribute("name"));
        return false;
    };
    noteGroup(el);
    walkElements(el, noteGroup);
}

void controlRemoved(Node* child) {
    Element* el = s_radios ? asElement(child) : nullptr;
    if (!el) return;
    walkElements(el, [](Element* e) {
        if (isRadio(e) && e->hasAttribute("form") && isChecked(e)) uncheckOthers(e);
        return false;
    });
}

void cloneControlState(const Element* from, Element* to) {
    const ControlState* s = stateOf(from);
    if (isHtmlTag(from, "INPUT")) {
        if (!from->selectedFiles().empty()) to->setSelectedFiles(from->selectedFiles(), from->selectedRelativePaths());
        if (!s) return;
        ControlState& c = to->ensureControlState();
        c.value = s->value;
        c.valueDirty = s->valueDirty;
        c.typed = s->typed;
        c.checked = s->checked;
        c.checkedDirty = s->checkedDirty;
    } else if (s && isHtmlTag(from, "TEXTAREA")) {
        ControlState& c = to->ensureControlState();
        c.value = s->value;
        c.valueDirty = s->valueDirty;
        c.typed = s->typed;
    } else if (isHtmlTag(from, "OPTION")) {
        const bool on = isSelected(from);
        s = stateOf(from);
        if (!s) return;
        ControlState& c = to->ensureControlState();
        c.selected = on ? 1 : 0;
        c.selectedDirty = s->selectedDirty;
    }
}

}  // namespace bro::dom
