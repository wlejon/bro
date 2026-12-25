// Form control IDL properties and DOM interaction helpers.

#include "layout/form_control.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element_internals.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace bro::layout {

bool reflectsValue(const dom::Element* el) {
    for (const char* tag : {"INPUT", "TEXTAREA", "SELECT", "OPTION", "BUTTON", "PROGRESS", "METER", "OUTPUT", "LI",
                            "DATA", "PARAM"})
        if (dom::isHtmlTag(el, tag)) return true;
    return false;
}

std::string formValue(dom::Element* el) {
    if (!reflectsValue(el)) return std::string();
    if (dom::isHtmlTag(el, "OUTPUT")) return el->textContent();
    if (dom::isHtmlTag(el, "SELECT")) {
        const std::vector<dom::Element*> options = dom::optionsOf(el);
        const int at = dom::selectedIndexOf(el);
        return at >= 0 && at < static_cast<int>(options.size()) ? dom::optionValue(options[static_cast<size_t>(at)])
                                                                : std::string();
    }
    if (dom::isHtmlTag(el, "OPTION")) return dom::optionValue(el);
    return dom::liveValue(el);
}

void setFormValue(dom::Element* el, std::string_view value) {
    if (!reflectsValue(el)) return;
    const std::string s(value);
    if (dom::isHtmlTag(el, "OUTPUT")) {
        dom::setOutputValue(el, s);
        return;
    }
    if (dom::isHtmlTag(el, "SELECT")) {
        const std::vector<dom::Element*> options = dom::optionsOf(el);
        int match = -1;
        for (size_t i = 0; i < options.size() && match < 0; ++i)
            if (dom::optionValue(options[i]) == s) match = static_cast<int>(i);
        dom::setSelectedIndexOf(el, match);
        return;
    }
    // When the write changes the value, the cursor moves to the end of the new
    // text with nothing selected. Undo cannot cross a script's rewrite, and
    // `change` counts from what it left.
    const bool changed = dom::setLiveValue(el, s);
    const int end = static_cast<int>(dom::editText(el).size());
    if (auto* area = el->textareaControl()) {
        area->clearHistory();
        area->armChange(el);
        if (changed) area->setCursorPos(end);
    } else if (auto* input = el->inputControl()) {
        input->clearHistory();
        input->armChange(el);
        if (changed) input->setCursorPos(end);
    } else if (changed && dom::selectionApplies(el)) {
        el->ensureControlState().caretAtEnd = true;
    }
}

namespace {
void collectDescendantOptions(dom::Element* el, std::vector<dom::Element*>& out) {
    for (auto* child : el->children()) {
        if (dom::isHtmlTag(child, "OPTION")) out.push_back(child);
        else collectDescendantOptions(child, out);
    }
}
}  // namespace

std::vector<dom::Element*> selectOptions(dom::Element* el) {
    // A <datalist>'s options are every <option> under it, however deep: the
    // fallback markup of old pages wraps them in a <select>.
    if (!dom::isHtmlTag(el, "DATALIST")) return dom::optionsOf(el);
    std::vector<dom::Element*> out;
    collectDescendantOptions(el, out);
    return out;
}

dom::Element* inputList(dom::Element* input) {
    if (!dom::isHtmlTag(input, "INPUT") || !input->hasAttribute("list")) return nullptr;
    dom::Element* el = dom::elementByIdNear(input, input->getAttribute("list"));
    return dom::isHtmlTag(el, "DATALIST") ? el : nullptr;
}

std::vector<DatalistOption> datalistOptions(dom::Element* datalist) {
    std::vector<DatalistOption> out;
    if (!dom::isHtmlTag(datalist, "DATALIST")) return out;
    for (dom::Element* o : selectOptions(datalist)) {
        if (o->hasAttribute("disabled")) continue;
        std::string value = dom::optionValue(o);
        if (value.empty()) continue;  // HTML: an option with no value is no suggestion
        std::string label = o->hasAttribute("label") ? o->getAttribute("label")
                          : (o->hasAttribute("value") ? o->textContent() : std::string());
        // Whitespace in a label is collapsed and trimmed, as it is shown.
        std::string tidy;
        for (char c : label) {
            const bool ws = c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
            if (ws) { if (!tidy.empty() && tidy.back() != ' ') tidy.push_back(' '); }
            else tidy.push_back(c);
        }
        if (!tidy.empty() && tidy.back() == ' ') tidy.pop_back();
        out.push_back({std::move(value), std::move(tidy)});
    }
    return out;
}

int selectedIndex(dom::Element* el) { return dom::selectedIndexOf(el); }

void setSelectedIndex(dom::Element* el, int index) {
    dom::setSelectedIndexOf(el, index);
    if (el) el->markPaintDirty();  // it shows the selected option's label
}

int tabIndex(const dom::Element* el) {
    if (!el) return -1;
    if (el->hasAttribute("tabindex")) {
        const std::string& v = el->getAttribute("tabindex");
        // An unparsable tabindex is as good as none — HTML says invalid values
        // fall back to the default, not to 0.
        char* end = nullptr;
        long n = std::strtol(v.c_str(), &end, 10);
        if (end != v.c_str()) return static_cast<int>(n);
    }
    static const char* const kFocusable[] = {
        "a", "area", "button", "input", "select", "textarea", "iframe", "appview",
        "summary", "audio", "video", "terminal",
    };
    std::string t = el->tagName();
    for (char& c : t)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    for (const char* tag : kFocusable) {
        if (t != tag) continue;
        // <a> and <area> are focusable only WITH an href; a bare <a> used as a
        // styling hook is not in the tab order, and treating it as one is how a
        // page ends up with a hundred invisible tab stops.
        if ((t == "a" || t == "area") && !el->hasAttribute("href")) return -1;
        return 0;
    }
    return -1;
}

void setTabIndex(dom::Element* el, int value) {
    if (el) el->setAttribute("tabindex", std::to_string(value));
}

bool isRadioInput(dom::Element* el) { return dom::isRadio(el); }

dom::Element* formOwnerOf(dom::Element* el) { return dom::formOwner(el); }

void clearRadioGroup(dom::Element* el) {
    for (dom::Element* other : dom::radioGroupOf(el))
        if (other != el && dom::isChecked(other)) dom::setChecked(other, false);
}

std::vector<dom::Element*> radioGroup(dom::Element* el) { return dom::radioGroupOf(el); }

dom::Element* checkedRadioInGroup(dom::Element* el) {
    if (dom::isRadio(el) && dom::isChecked(el)) return el;
    for (dom::Element* other : dom::radioGroupOf(el))
        if (dom::isChecked(other)) return other;
    return nullptr;
}

bool isLabelable(const dom::Element* el) {
    if (dom::isHtmlTag(el, "INPUT")) return dom::inputKindOf(el) != dom::InputKind::Hidden;
    for (const char* tag : {"BUTTON", "SELECT", "TEXTAREA", "PROGRESS", "METER", "OUTPUT"})
        if (dom::isHtmlTag(el, tag)) return true;
    return dom::isFormAssociatedCustom(el);
}

bool isInteractiveContent(const dom::Element* el) {
    if (!el) return false;
    if (dom::isHtmlTag(el, "INPUT")) return dom::inputKindOf(el) != dom::InputKind::Hidden;
    if (dom::isHtmlTag(el, "A")) return el->hasAttribute("href");
    if (dom::isHtmlTag(el, "AUDIO") || dom::isHtmlTag(el, "VIDEO")) return el->hasAttribute("controls");
    if (dom::isHtmlTag(el, "IMG")) return el->hasAttribute("usemap");
    for (const char* tag : {"BUTTON", "SELECT", "TEXTAREA", "DETAILS", "EMBED"})
        if (dom::isHtmlTag(el, tag)) return true;
    return el->isFrameHost();
}

dom::Element* findLabeledControl(const dom::Element* label) {
    if (!dom::isHtmlTag(label, "LABEL")) return nullptr;
    if (label->hasAttribute("for")) {
        dom::Element* target = dom::elementByIdNear(label, label->getAttribute("for"));
        return isLabelable(target) ? target : nullptr;
    }
    auto findFirstLabelable = [](auto& self, const dom::Element* el) -> dom::Element* {
        for (auto* child : el->children()) {
            if (isLabelable(child)) return child;
            if (auto* found = self(self, child)) return found;
        }
        return nullptr;
    };
    return findFirstLabelable(findFirstLabelable, label);
}

std::vector<dom::Element*> labelsOf(dom::Element* el) {
    std::vector<dom::Element*> out;
    if (!isLabelable(el)) return out;
    auto collect = [&](auto& self, const dom::Node* under) -> void {
        for (dom::Node* n : under->childNodes()) {
            if (n->nodeType() != dom::NodeType::Element) continue;
            auto* e = static_cast<dom::Element*>(n);
            if (dom::isHtmlTag(e, "LABEL") && findLabeledControl(e) == el) out.push_back(e);
            self(self, e);
        }
    };
    // The top of a detached tree can be a label itself.
    const dom::Node* root = dom::treeRootOf(el);
    if (root->nodeType() == dom::NodeType::Element) {
        auto* top = const_cast<dom::Element*>(static_cast<const dom::Element*>(root));
        if (dom::isHtmlTag(top, "LABEL") && findLabeledControl(top) == el) out.push_back(top);
    }
    collect(collect, root);
    return out;
}

}  // namespace bro::layout
