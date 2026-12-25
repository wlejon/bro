#include "dom/base_select.h"

#include "css/cascade.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_ref_adapter.h"
#include "dom/shadow_root.h"
#include "dom/text_node.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bro::dom {

namespace {

using htmlayout::css::ComputedStyle;

std::string valueOf(const ComputedStyle& style, const char* name) {
    const auto it = style.find(name);
    return it == style.end() ? std::string() : it->second;
}

// The tree above, used or not.
ShadowRoot* treeOf(const Element* select) {
    ShadowRoot* root = select ? select->shadowRoot() : nullptr;
    return root && root->options().selectTree && root->childNodes().size() == 3 ? root : nullptr;
}

Element* childAt(const Node* parent, size_t i) {
    return parent && i < parent->childNodes().size() ? static_cast<Element*>(parent->childNodes()[i]) : nullptr;
}

// The parent, or the host of the shadow tree it is at the top of.
Element* outer(const Element* el) {
    if (Element* parent = el->parentElement()) return parent;
    const auto* root = dynamic_cast<const ShadowRoot*>(el->parentNode());
    return root ? root->host() : nullptr;
}

// `holder` holds one text node.
void setText(Element* holder, const std::string& text) {
    if (!holder || holder->childNodes().empty()) return;
    auto* node = static_cast<TextNode*>(holder->childNodes().front());
    if (node->data() == text) return;
    node->setData(text);
    holder->markStructureDirty();   // an empty text has no layout node
}

void makeTree(Element* select) {
    Document* doc = select->document();
    ShadowRoot* root = doc ? select->attachShadow(ShadowRoot::Mode::Closed) : nullptr;
    if (!root) return;
    root->options().selectTree = true;
    Element* button = doc->createElement("SLOT");
    Element* label = doc->createElement("SPAN");
    label->appendChild(doc->createTextNode(""));
    button->appendChild(label);
    Element* icon = doc->createElement("DIV");
    icon->appendChild(doc->createTextNode(""));
    Element* picker = doc->createElement("DIV");
    picker->setAttribute("popover", "auto");
    picker->appendChild(doc->createElement("SLOT"));
    root->appendChild(button);
    root->appendChild(icon);
    root->appendChild(picker);
}

// The text a `content` of strings, or of the disclosure counter, stands for.
std::string textOfContent(const std::string& content) {
    std::string out;
    for (size_t i = 0; i < content.size();) {
        const char c = content[i];
        if (c == '/') break;   // its alternative text follows
        if (c == '"' || c == '\'') {
            for (++i; i < content.size() && content[i] != c; ++i) {
                if (content[i] == '\\' && i + 1 < content.size()) ++i;
                out += content[i];
            }
            ++i;
            continue;
        }
        const size_t end = content.find(')', i);
        if (content.compare(i, 8, "counter(") == 0 && end != std::string::npos) {
            const std::string_view call = std::string_view(content).substr(i, end - i);
            if (call.find("disclosure-open") != std::string_view::npos) out += "\xE2\x96\xBE";
            else if (call.find("disclosure-closed") != std::string_view::npos) out += "\xE2\x96\xB8";
            i = end + 1;
            continue;
        }
        ++i;
    }
    return out;
}

}  // namespace

bool isBaseSelect(const Element* el) {
    const ShadowRoot* root = el ? el->shadowRoot() : nullptr;
    return root && root->options().selectInUse;
}

bool inBaseSelect(const Element* el) {
    for (; el; el = el->parentElement())
        if (isHtmlTag(el, "SELECT")) return isBaseSelect(el);
    return false;
}

Element* baseSelectAround(Element* el) {
    for (; el; el = outer(el))
        if (isHtmlTag(el, "SELECT")) return isBaseSelect(el) ? el : nullptr;
    return nullptr;
}

bool hasPicker(const Element* el) {
    return isHtmlTag(el, "SELECT") && !el->hasAttribute("multiple") && displaySizeOf(el) == 1;
}

bool isBaseListBox(const Element* el) { return isBaseSelect(el) && el->shadowRoot()->options().selectList; }

bool inBaseListBox(const Element* el) {
    for (; el; el = el->parentElement())
        if (isHtmlTag(el, "SELECT")) return isBaseListBox(el);
    return false;
}

bool hasBasePicker(const Element* select) {
    const Element* picker = isBaseSelect(select) && !isBaseListBox(select) ? pickerOf(select) : nullptr;
    return picker && valueOf(picker->computedStyle(), "appearance") == "base-select";
}

Element* pickerOf(const Element* select) { return childAt(treeOf(select), 2); }

Element* baseSelectPart(const Element* select, const char* pseudo) {
    if (!isBaseSelect(select) || !pseudo) return nullptr;
    const std::string_view name = pseudo;
    return name == "picker:select" ? pickerOf(select) : name == "picker-icon" ? childAt(treeOf(select), 1) : nullptr;
}

Element* selectOfPart(const Element* el) {
    const Node* parent = el ? el->parentNode() : nullptr;
    if (!parent || parent->nodeType() != NodeType::DocumentFragment) return nullptr;
    const auto* root = dynamic_cast<const ShadowRoot*>(parent);
    return root && root->options().selectTree && root->childNodes().front() != el ? root->host() : nullptr;
}

bool inSelectButton(const Element* select, const Element* el) {
    const ShadowRoot* root = treeOf(select);
    if (!root || root->options().selectList) return false;
    const Element* picker = pickerOf(select);
    for (const Element* at = el; at && at != select; at = outer(at)) {
        if (at == picker) return false;
        if (at->parentElement() != select) continue;
        return root->assignedSlot(const_cast<Element*>(at)) == root->childNodes().front();
    }
    return true;
}

ComputedStyle selectPartStyle(const htmlayout::css::Cascade& cascade, Element* part, const ComputedStyle& selectStyle,
                              bool starting) {
    Element* select = selectOfPart(part);
    const bool picker = part == pickerOf(select), list = select->shadowRoot()->options().selectList;
    htmlayout::css::Cascade::PseudoBox box;
    box.startingStyle = starting;
    ComputedStyle style;
    if (!list)
        style = cascade.resolvePseudo(*ElementRefAdapter::getOrCreate(select), picker ? "picker:select" : "picker-icon",
                                      selectStyle, &box);
    if (style.empty())
        style = cascade.resolveMatched(*ElementRefAdapter::getOrCreate(part), std::vector<uint32_t>{}, std::string(),
                                       &selectStyle);
    // A list box has its options in it, and nothing to open them with.
    if (list) {
        style["display"] = picker ? "contents" : "none";
        return style;
    }
    if (!picker) setText(part, textOfContent(valueOf(style, "content")));
    else if (!isPickerOpen(select) || valueOf(style, "appearance") != "base-select") style["display"] = "none";
    return style;
}

bool updateBaseSelect(Element* select) {
    const bool wanted = valueOf(select->computedStyle(), "appearance") == "base-select", list = !hasPicker(select);
    if (wanted && !select->hasShadow()) makeTree(select);
    ShadowRoot* root = treeOf(select);
    if (!root) return false;
    const bool changed = root->options().selectInUse != wanted || (wanted && root->options().selectList != list);
    if (changed) {
        if (!wanted || list) closePicker(select);
        root->options().selectInUse = wanted;
        root->options().selectList = list;
        select->setStyleShareKey(nullptr);
        select->markStructureDirty();
    }
    if (wanted) {
        const std::vector<Element*> options = optionsOf(select);
        const int at = selectedIndexOf(select);
        setText(childAt(childAt(root, 0), 0),
                !list && at >= 0 && at < static_cast<int>(options.size()) ? optionLabel(options[static_cast<size_t>(at)]) : std::string());
    }
    return changed;
}

bool showsCheckmark(const htmlayout::css::Cascade& cascade, Element* option) {
    if (!isHtmlTag(option, "OPTION") || !inBaseSelect(option)) return false;
    const ComputedStyle style =
        cascade.resolvePseudo(*ElementRefAdapter::getOrCreate(option), "checkmark", option->computedStyle());
    const std::string content = valueOf(style, "content");
    return !content.empty() && content != "none" && content != "normal" && valueOf(style, "display") != "none";
}

bool isPickerOpen(const Element* select) {
    const Element* picker = pickerOf(select);
    return picker && select->document() && select->document()->isInTopLayer(picker);
}

void openPicker(Element* select) {
    Element* picker = hasBasePicker(select) ? pickerOf(select) : nullptr;
    if (picker && select->document() && !isPickerOpen(select)) select->document()->addPopover(picker, select, select);
}

void closePicker(Element* select) {
    if (isPickerOpen(select)) select->document()->removeFromTopLayer(pickerOf(select));
}

}  // namespace bro::dom
