#include "engine/base_select_input.h"

#include "dom/base_select.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/node_handle.h"
#include "engine/host_runtime_bridge.h"
#include "engine/replaced_elements.h"
#include "layout/form_control.h"
#include "platform/keys.h"
#include "util/string_utils.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace bro::engine {

namespace {

// The option of `select` that `el` is or is in.
dom::Element* optionAround(const dom::Element* select, dom::Element* el) {
    for (; el && el != select; el = el->parentElement())
        if (dom::isHtmlTag(el, "OPTION")) return dom::selectOf(el) == select ? el : nullptr;
    return nullptr;
}

void moveFocus(dom::Element* to) {
    dom::Document* doc = to ? to->document() : nullptr;
    if (!doc || doc->activeElement() == to) return;
    dom::Element* from = doc->activeElement();
    const dom::ElementHandle target(doc, to);
    doc->setActiveElement(to);
    dispatchFocusEvents(ControlContext{}, from, to);
    if (dom::Element* left = target.get()) hostRuntimeBridge().revealElement(left);
}

std::vector<dom::Element*> enabledOptions(const dom::Element* select) {
    std::vector<dom::Element*> out = dom::optionsOf(select);
    std::erase_if(out, [](const dom::Element* o) { return dom::isOptionDisabled(o); });
    return out;
}

dom::Element* selectedAmong(const std::vector<dom::Element*>& options) {
    const auto at = std::find_if(options.begin(), options.end(), [](const dom::Element* o) { return dom::isSelected(o); });
    return at == options.end() ? nullptr : *at;
}

// Opens the list with the focus on the selected option, or the first there is.
void openForKeys(dom::Element* select) {
    dom::openPicker(select);
    const std::vector<dom::Element*> options = enabledOptions(select);
    if (options.empty()) return;
    dom::Element* selected = selectedAmong(options);
    moveFocus(selected ? selected : options.front());
}

void closeForKeys(dom::Element* select) {
    dom::closePicker(select);
    moveFocus(select);
}

void tellChange(const dom::ElementHandle& select) {
    if (dom::Element* el = select.get()) {
        dom::InputEvent evt("input");
        evt.setIsTrusted(true);
        dom::dispatchDomEvent(el, evt);
    }
    if (dom::Element* el = select.get()) {
        dom::Event evt("change", true, false);
        evt.setIsTrusted(true);
        dom::dispatchDomEvent(el, evt);
    }
}

// Selects `option` and no other. False when it was that already.
bool selectOnly(dom::Element* select, const dom::Element* option) {
    const std::vector<dom::Element*> options = dom::optionsOf(select);
    const int index = static_cast<int>(std::find(options.begin(), options.end(), option) - options.begin());
    if (index == dom::selectedIndexOf(select)) return false;
    layout::setSelectedIndex(select, index);
    return true;
}

// ---- finding an option by typing --------------------------------------------

struct Typed {
    uint32_t select = 0;   // node id
    std::string text;
    std::chrono::steady_clock::time_point at;
};
Typed g_typed;

bool stillTyping(const dom::Element* select) {
    return g_typed.select == select->nodeId() && !g_typed.text.empty() &&
           std::chrono::steady_clock::now() - g_typed.at < std::chrono::seconds(1);
}

std::string utf8Of(uint32_t c) {
    std::string out;
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 63));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 63));
        out += static_cast<char>(0x80 | (c & 63));
    }
    return out;
}

bool typesText(int keycode, int mod) {
    return keycode >= ' ' && keycode < 0x10000 && keycode != 0x7F && !platform::hasPrimaryMod(mod) &&
           (mod & platform::kmod::Alt) == 0;
}

// The option the letter typed now leads to, from `current` on.
dom::Element* typeAhead(const dom::Element* select, const std::vector<dom::Element*>& options, const dom::Element* current,
                        int keycode) {
    const std::string letter = util::toLower(utf8Of(static_cast<uint32_t>(keycode)));
    if (!stillTyping(select)) g_typed.text.clear();
    g_typed.select = select->nodeId();
    g_typed.at = std::chrono::steady_clock::now();
    const bool again = !g_typed.text.empty() && g_typed.text == letter;
    if (!again) g_typed.text += letter;
    const size_t count = options.size();
    const auto found = std::find(options.begin(), options.end(), current);
    size_t from = found == options.end() ? 0 : static_cast<size_t>(found - options.begin());
    if (found != options.end() && g_typed.text == letter) ++from;   // the next that begins so
    for (size_t i = 0; i < count; ++i) {
        dom::Element* option = options[(from + i) % count];
        if (util::toLower(dom::optionLabel(option)).starts_with(g_typed.text)) return option;
    }
    return nullptr;
}

// Where the arrow or Home or End leads from `current`; null for another key.
dom::Element* neighbour(const std::vector<dom::Element*>& options, const dom::Element* current, int keycode) {
    namespace kc = platform::kc;
    const bool up = keycode == kc::Up, down = keycode == kc::Down;
    if (options.empty() || (!up && !down && keycode != kc::Home && keycode != kc::End)) return nullptr;
    const int last = static_cast<int>(options.size()) - 1;
    const auto at = std::find(options.begin(), options.end(), current);
    int next = at == options.end() ? (up ? last : 0) : static_cast<int>(at - options.begin()) + (down ? 1 : up ? -1 : 0);
    if (keycode == kc::Home) next = 0;
    if (keycode == kc::End) next = last;
    return options[static_cast<size_t>(std::clamp(next, 0, last))];
}

bool listBoxKey(dom::Element* select, dom::Element* option, int keycode, int mod) {
    namespace kc = platform::kc;
    if (dom::isDisabledControl(select)) return false;
    const std::vector<dom::Element*> options = enabledOptions(select);
    const bool several = select->hasAttribute("multiple");
    if (option && (keycode == kc::Return || keycode == kc::KpEnter || (keycode == kc::Space && !stillTyping(select)))) {
        chooseOption(option);
        return true;
    }
    if (!option) option = selectedAmong(options);
    dom::Element* next = neighbour(options, option, keycode);
    if (!next && typesText(keycode, mod)) next = typeAhead(select, options, option, keycode);
    if (!next) return false;
    const dom::ElementHandle handle(select->document(), select), target(select->document(), next);
    moveFocus(next);
    // One option at a time goes with the focus.
    if (!several && handle.get() && target.get() && selectOnly(handle.get(), target.get())) tellChange(handle);
    return true;
}

}  // namespace

dom::Element* baseSelectFocus(dom::Element* target) {
    dom::Element* select = dom::baseSelectAround(target);
    if (!select) return nullptr;
    if (dom::inSelectButton(select, target)) return select;
    dom::Element* option = optionAround(select, target);
    if (!option) return nullptr;
    return dom::isOptionDisabled(option) ? select : option;
}

dom::Element* selectWithPlainList(dom::Element* target) {
    dom::Element* select = dom::baseSelectAround(target);
    return select && dom::inSelectButton(select, target) && !dom::hasBasePicker(select) ? select : nullptr;
}

bool pressBaseSelect(dom::Element* target) {
    dom::Element* select = dom::baseSelectAround(target);
    if (!select) return false;
    if (!dom::inSelectButton(select, target)) return optionAround(select, target) != nullptr;
    if (dom::isDisabledControl(select)) return true;
    if (!dom::hasBasePicker(select)) return false;
    if (dom::isPickerOpen(select)) dom::closePicker(select);
    else dom::openPicker(select);
    return true;
}

dom::Element* choosableOption(dom::Element* el) {
    if (!dom::isHtmlTag(el, "OPTION") || dom::isOptionDisabled(el)) return nullptr;
    const dom::Element* select = dom::baseSelectAround(el);
    if (!select || dom::selectOf(el) != select) return nullptr;
    return dom::isPickerOpen(select) || (dom::isBaseListBox(select) && !dom::isDisabledControl(select)) ? el : nullptr;
}

void chooseOption(dom::Element* option) {
    option = choosableOption(option);
    if (!option) return;
    dom::Element* select = dom::selectOf(option);
    const dom::ElementHandle handle(select->document(), select);
    bool changed = true;
    if (select->hasAttribute("multiple")) dom::setSelected(option, !dom::isSelected(option));
    else changed = selectOnly(select, option);
    if (!dom::isBaseListBox(select)) closeForKeys(select);
    if (changed) tellChange(handle);
}

bool isSelectButton(dom::Element* el) {
    dom::Element* parent = el ? el->parentElement() : nullptr;
    return dom::isHtmlTag(el, "BUTTON") && dom::isBaseSelect(parent) && dom::inSelectButton(parent, el);
}

bool baseSelectKey(dom::Element* el, int keycode, int mod) {
    namespace kc = platform::kc;
    dom::Element* select = dom::baseSelectAround(el);
    if (!select) return false;
    dom::Element* option = el == select ? nullptr : optionAround(select, el);
    if (el != select && option != el) return false;   // something else in the list has the focus
    if (dom::isBaseListBox(select)) return listBoxKey(select, option, keycode, mod);

    const bool open = dom::isPickerOpen(select);
    const bool space = keycode == kc::Space && !stillTyping(select);
    const bool enter = keycode == kc::Return || keycode == kc::KpEnter || space;
    const std::vector<dom::Element*> options = enabledOptions(select);
    if (!open) {
        if (el != select || dom::isDisabledControl(select)) return false;
        if (dom::hasBasePicker(select) && (enter || keycode == kc::Up || keycode == kc::Down)) {
            openForKeys(select);
            return true;
        }
        if (space || !typesText(keycode, mod)) return false;
        const dom::Element* found = typeAhead(select, options, selectedAmong(options), keycode);
        const dom::ElementHandle handle(select->document(), select);
        if (found && selectOnly(select, found)) tellChange(handle);
        return found != nullptr;
    }
    if (keycode == kc::Escape || keycode == kc::Tab) {
        closeForKeys(select);
        return keycode == kc::Escape;
    }
    if (enter) {
        if (option && choosableOption(option)) chooseOption(option);
        else closeForKeys(select);
        return true;
    }
    if (!option) option = selectedAmong(options);
    dom::Element* next = neighbour(options, option, keycode);
    if (!next && typesText(keycode, mod)) next = typeAhead(select, options, option, keycode);
    if (!next) return false;
    moveFocus(next);
    return true;
}

void showBaseSelectPicker(dom::Element* select) {
    if (dom::isBaseSelect(select) && !dom::isDisabledControl(select)) dom::openPicker(select);
}

}  // namespace bro::engine
