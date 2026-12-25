// The selection API of an <input> and a <textarea> (HTML 4.10.19): select,
// selectionStart, selectionEnd, selectionDirection, setSelectionRange and
// setRangeText, and the `select` event that follows, in a task of its own, a
// change any of them made.
//
// Offsets are UTF-16 units here and bytes in the control, which has the
// selection; the direction script gave it is with the control's state.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_form_objects.h"
#include "bronze_host/host_reflect.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "dom/control_state.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/text_offsets.h"
#include "engine/engine.h"
#include "engine/replaced_elements.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"

#include <algorithm>
#include <memory>
#include <string>

namespace bro::bronze_host {

namespace {

using Direction = dom::SelectionDirection;

constexpr uint32_t kToEnd = 0xFFFFFFFFu;

// The text control of an element, made when it has none yet.
struct Field {
    layout::ElInput* input = nullptr;
    layout::ElTextarea* area = nullptr;

    explicit operator bool() const { return input || area; }
    int start() const { return input ? input->selectionStart() : area->selectionStart(); }
    int end() const { return input ? input->selectionEnd() : area->selectionEnd(); }
    bool backward() const { return input ? input->selectionBackward() : area->selectionBackward(); }
    void select(int from, int to, bool back) const {
        if (input) input->setSelectionRange(from, to, back);
        else area->setSelectionRange(from, to, back);
    }
};

Field fieldOf(dom::Element* el) {
    if (engine::Engine* eng = hostEngine(); eng && !el->inputControl() && !el->textareaControl())
        engine::ensureReplacedElements(el, eng->renderer());
    return {el->inputControl(), el->textareaControl()};
}

// fieldOf, laid out: a selection script sets is scrolled into view.
Field laidOutFieldOf(dom::Element* el) {
    if (engine::Engine* eng = hostEngine(); eng && el->document()) eng->flushLayoutForRead(el->document());
    return fieldOf(el);
}

struct Range {
    uint32_t start = 0, end = 0;
    Direction direction = Direction::None;
    bool operator==(const Range&) const = default;
};

Range rangeOf(dom::Element* el, const Field& field) {
    Range r;
    if (!field) return r;
    const std::string text = dom::editText(el);
    r.start = static_cast<uint32_t>(dom::utf8ByteToUtf16(text, field.start()));
    r.end = static_cast<uint32_t>(dom::utf8ByteToUtf16(text, field.end()));
    const dom::ControlState* state = el->controlState();
    const Direction given = state ? state->direction : Direction::None;
    // The user may have turned a selection round since.
    if (r.start == r.end) r.direction = given;
    else if (field.backward()) r.direction = Direction::Backward;
    else r.direction = given == Direction::Forward ? given : Direction::None;
    return r;
}

void queueSelectEvent(dom::Element* el) {
    // The wrapper keeps an element out of any document alive.
    const auto wrapper = std::make_shared<ev::Persistent>(hostElementValue(el));
    postHostTask([wrapper] {
        dom::Element* target = hostElementOf(wrapper->get());
        if (!target) return;
        dom::Event evt("select", true, false);
        evt.setIsTrusted(true);
        dom::dispatchDomEvent(target, evt);
    });
}

void setRange(dom::Element* el, uint32_t start, uint32_t end, Direction direction) {
    const Field field = laidOutFieldOf(el);
    if (!field) return;
    const Range before = rangeOf(el, field);
    const std::string text = dom::editText(el);
    end = std::min(end, static_cast<uint32_t>(dom::utf16Length(text)));
    start = std::min(start, end);
    field.select(dom::utf16ToUtf8Byte(text, static_cast<int>(start)), dom::utf16ToUtf8Byte(text, static_cast<int>(end)),
                 direction == Direction::Backward);
    el->ensureControlState().direction = direction;
    if (rangeOf(el, field) != before) queueSelectEvent(el);
}

const char* directionName(Direction d) {
    return d == Direction::Forward ? "forward" : d == Direction::Backward ? "backward" : "none";
}

Direction directionNamed(const std::string& name) {
    return name == "forward" ? Direction::Forward : name == "backward" ? Direction::Backward : Direction::None;
}

// The control a member that needs a selection was called on.
dom::Element* selectable(Value self, const char* member) {
    dom::Element* el = hostElementOf(self);
    if (!el) ev::throwTypeError(std::string(member) + ": illegal invocation");
    if (!dom::selectionApplies(el))
        ev::throwValue(hostMakeDomError("InvalidStateError", std::string(member) + ": the input's type has no selection"));
    return el;
}

Value select(Value self, std::span<const Value>) {
    dom::Element* el = hostElementOf(self);
    if (!el) return ev::undefined();
    const Field field = fieldOf(el);
    if (!field || (field.input && !field.input->isTextType(el))) return ev::undefined();
    setRange(el, 0, kToEnd, Direction::None);
    return ev::undefined();
}

Value setSelectionRange(Value self, std::span<const Value> a) {
    const uint32_t start = jsToUint32(hostNumber(argAt(a, 0)));
    const uint32_t end = jsToUint32(hostNumber(argAt(a, 1)));
    const Direction direction = ev::isUndefined(argAt(a, 2)) ? Direction::None : directionNamed(hostDomString(argAt(a, 2)));
    setRange(selectable(self, "setSelectionRange"), start, end, direction);
    return ev::undefined();
}

// setRangeText(replacement [, start, end [, mode]]): the text there, or what
// is selected, becomes `replacement`, as one step the user can undo.
Value setRangeText(Value self, std::span<const Value> a) {
    if (a.empty() || a.size() == 2) return ev::throwTypeError("setRangeText: a text, or a text, a start and an end");
    const std::string replacement = hostDomString(a[0]);
    const bool ranged = a.size() > 2;
    const uint32_t from = ranged ? jsToUint32(hostNumber(a[1])) : 0, to = ranged ? jsToUint32(hostNumber(a[2])) : 0;
    const std::string mode = ev::isUndefined(argAt(a, 3)) ? "preserve" : hostDomString(argAt(a, 3));
    if (mode != "select" && mode != "start" && mode != "end" && mode != "preserve")
        return ev::throwTypeError("setRangeText: '" + mode + "' is not a SelectionMode");

    dom::Element* el = selectable(self, "setRangeText");
    if (ranged && from > to)
        return ev::throwValue(hostMakeDomError("IndexSizeError", "setRangeText: the start is after the end"));
    const Field field = laidOutFieldOf(el);
    if (!field) return ev::undefined();

    const Range before = rangeOf(el, field);
    const std::string text = dom::editText(el);
    const int length = static_cast<int>(text.size());
    int selStart = std::clamp(field.start(), 0, length), selEnd = std::clamp(field.end(), selStart, length);
    int start = selStart, end = selEnd;
    if (ranged) {
        const auto units = static_cast<uint32_t>(dom::utf16Length(text));
        start = dom::utf16ToUtf8Byte(text, static_cast<int>(std::min(from, units)));
        end = dom::utf16ToUtf8Byte(text, static_cast<int>(std::min(to, units)));
    }
    const std::string next = text.substr(0, static_cast<size_t>(start)) + replacement + text.substr(static_cast<size_t>(end));
    const int newEnd = start + static_cast<int>(replacement.size());
    if (mode == "select") {
        selStart = start;
        selEnd = newEnd;
    } else if (mode == "start") {
        selStart = selEnd = start;
    } else if (mode == "end") {
        selStart = selEnd = newEnd;
    } else {
        const int delta = newEnd - end;
        if (selStart > end) selStart += delta;
        else if (selStart > start) selStart = start;
        if (selEnd > end) selEnd += delta;
        else if (selEnd > start) selEnd = newEnd;
    }
    if (field.input) field.input->spliceValue(el, next, selStart, selEnd);
    else field.area->spliceValue(el, next, selStart, selEnd);
    el->ensureControlState().direction = Direction::None;
    if (rangeOf(el, field) != before) queueSelectEvent(el);
    return ev::undefined();
}

}  // namespace

void decorateTextSelection(ObjectBuilder& b) {
    b.def("select", 0, select);
    b.def("setSelectionRange", 2, setSelectionRange);
    // (Arity 0: a text not given is told from an undefined one.)
    b.def("setRangeText", 0, setRangeText);
    b.accessor(
        "selectionStart",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            return dom::selectionApplies(el) ? ev::fromDouble(rangeOf(el, fieldOf(el)).start) : ev::null();
        },
        [](Value self, std::span<const Value> a) -> Value {
            const uint32_t start = jsToUint32(hostNumber(argAt(a, 0)));
            dom::Element* el = selectable(self, "selectionStart");
            const Range now = rangeOf(el, fieldOf(el));
            setRange(el, start, std::max(start, now.end), now.direction);
            return ev::undefined();
        });
    b.accessor(
        "selectionEnd",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            return dom::selectionApplies(el) ? ev::fromDouble(rangeOf(el, fieldOf(el)).end) : ev::null();
        },
        [](Value self, std::span<const Value> a) -> Value {
            const uint32_t end = jsToUint32(hostNumber(argAt(a, 0)));
            dom::Element* el = selectable(self, "selectionEnd");
            const Range now = rangeOf(el, fieldOf(el));
            setRange(el, now.start, end, now.direction);
            return ev::undefined();
        });
    b.accessor(
        "selectionDirection",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            return dom::selectionApplies(el) ? ev::fromUtf8(directionName(rangeOf(el, fieldOf(el)).direction)) : ev::null();
        },
        [](Value self, std::span<const Value> a) -> Value {
            const Direction direction = directionNamed(hostDomString(argAt(a, 0)));
            dom::Element* el = selectable(self, "selectionDirection");
            const Range now = rangeOf(el, fieldOf(el));
            setRange(el, now.start, now.end, direction);
            return ev::undefined();
        });
}

}  // namespace bro::bronze_host
