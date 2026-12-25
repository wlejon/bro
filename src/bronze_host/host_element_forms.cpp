// The form controls' live state: value, checkedness, selected index,
// files. (Their reflected attributes are host_reflect.cpp's.)

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_anchor_download.h"
#include "bronze_host/host_url_reflect.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "engine/element_activation.h"
#include "engine/engine.h"
#include "engine/replaced_elements.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/form_control.h"
#include "dom/text_offsets.h"
#include "api/api.h"  // brokit::api::setFileWebkitRelativePath
#include "platform/dialogs.h"

#include <algorithm>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {
// Where a non-reflecting element's `value` actually lives.
constexpr const char* kValueExpando = "__broValue";

} // namespace

void decorateElementForms(ObjectBuilder& b) {
    // `value` is on the ONE element prototype, so it is reached by every
    // element and not only by the controls that reflect one. A <div>'s
    // `.value` is an ordinary expando (form_control.h says so at
    // reflectsValue), and an accessor that answers "" for it is not merely
    // imprecise: the setter swallows the write. That cost real time to find —
    // three.js's editor stores an object id on each outliner row as
    // `option.value = object.id`, reads it back in the row's click handler,
    // and got "" instead, so `parseInt` made a NaN, `getObjectById` answered
    // undefined, and selecting anything threw on `object.uuid`.
    //
    // The fallback is stored on an expando property so non-form elements
    // setting `div.value` can read it back cleanly.
    b.accessor("value",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
                   if (!st->el) return ev::fromUtf8(std::string());
                   if (!layout::reflectsValue(st->el))
                       return ev::getProperty(self_, kValueExpando);
                   return ev::fromUtf8(layout::formValue(st->el));
               },
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st || !st->el) return ev::undefined();
                   Value v = argAt(a, 0);
                   if (!layout::reflectsValue(st->el)) {
                       // Whatever it is — number, object, undefined — kept as
                       // it was given, because an expando is not coerced.
                       ev::setProperty(self_, kValueExpando, v);
                       return ev::undefined();
                   }
                    {
                        // An object's toString may run script, which may free the element.
                        const ev::Persistent receiver(self_);
                        std::string s = ev::isUndefined(v) || ev::isNull(v) ? "" : hostDomString(v);
                        if (!st->el) return ev::undefined();
                        if (!s.empty() && dom::isHtmlTag(st->el, "INPUT") && dom::inputKindOf(st->el) == dom::InputKind::File)
                            return ev::throwValue(hostMakeDomError("InvalidStateError",
                                "value: a file input's can only be set to the empty string"));
                        layout::setFormValue(st->el, s);
                    }
                    return ev::undefined();
                });

    b.accessor("selectedIndex",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
                   return ev::fromDouble(st->el ? layout::selectedIndex(st->el) : -1);
               },
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
                   if (st->el) layout::setSelectedIndex(st->el, i32At(a, 0));
                   return ev::undefined();
               });

    b.accessor("checked",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
                   return ev::fromBool(dom::isChecked(st->el));
               },
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (st && st->el) dom::setChecked(st->el, ev::toBool(argAt(a, 0)));
                   return ev::undefined();
               });

    // tabIndex is a number whose default depends on the tag, so it goes through
    // layout::tabIndex rather than reading the attribute here — see
    // form_control.h for why a flat default is wrong in both directions.
    b.accessor("tabIndex",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
                   return ev::fromDouble(st->el ? layout::tabIndex(st->el) : -1);
               },
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
                   if (st->el) layout::setTabIndex(st->el, i32At(a, 0));
                   return ev::undefined();
               });

    // files: the FileList of an <input type=file> — the paths the picker (or
    // headless's setPickedFiles) returned, as real File objects with the
    // non-standard `.path` (host_file_path.cpp; docs/file-api.js). Null for
    // any other element, per spec, and empty until the user picks something,
    // which is what a page checks first. The same helper the drop path uses,
    // so a picked file and a dropped one are the same kind of object.
    b.accessor("files",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st || !st->el) return ev::null();
                   if (dom::inputKindOf(st->el) != dom::InputKind::File) return ev::null();
                   const std::vector<std::string> paths = st->el->selectedFiles();
                   const std::vector<std::string> relative = st->el->selectedRelativePaths();
                   return hostArrayOf(paths.size(), [&paths, &relative](size_t i) {
                       const Value file = makeFileOrDescriptorFromPath(paths[i]);
                       if (i < relative.size()) brokit::api::setFileWebkitRelativePath(file, relative[i]);
                       return file;
                   });
               },
               nullptr);

    // click() is the whole activation behaviour, not a click event: a submit
    // button submits its form, a summary opens its details, a label focuses
    // and clicks its control. Focus does not move to the clicked element
    // itself, as on the web. engine::clickElement is the one copy of
    // that, shared with the hit-tested path.
    b.def("click", 0, [](Value self_, std::span<const Value>) {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->el) return ev::undefined();
        engine::clickElement(st->el);
        return ev::undefined();
    });
}

// HTMLInputElement's own members. `list` is the <datalist> the list attribute
// names (null when it names nothing, or something else); the engine shows its
// options under the field as the user types (engine/input_datalist.cpp).
void decorateInputProto(ObjectBuilder& b) {
    decorateInputNumbers(b);
    decorateInputPickers(b);
    decorateInputPicture(b);
    b.accessor("indeterminate",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   return st && st->el ? ev::fromBool(dom::isIndeterminate(st->el)) : ev::undefined();
               },
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (st && st->el) dom::setIndeterminate(st->el, ev::toBool(argAt(a, 0)));
                   return ev::undefined();
               });
    b.accessor("list",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st || !st->el) return ev::null();
                   dom::Element* list = layout::inputList(st->el);
                   return list ? hostElementValue(list) : ev::null();
               },
               nullptr);
}

// HTMLTextAreaElement's own: defaultValue is the text between its tags.
void decorateTextareaProto(ObjectBuilder& b) {
    decorateLabels(b);
    b.accessor("type", [](Value, std::span<const Value>) { return ev::fromUtf8("textarea"); }, nullptr);
    b.accessor("textLength",
               [](Value self_, std::span<const Value>) {
                   dom::Element* el = hostElementOf(self_);
                   return ev::fromDouble(el ? dom::utf16Length(dom::liveValue(el)) : 0);
               },
               nullptr);
    b.accessor("defaultValue",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   return st && st->el ? ev::fromUtf8(dom::childText(st->el)) : ev::undefined();
               },
               [](Value self_, std::span<const Value> a) {
                   const ev::Persistent receiver(self_);
                   const std::string text = hostDomString(argAt(a, 0));
                   HostNodeState* st = hostNodeStateOfValue(receiver.get());
                   if (st && st->el) st->el->setTextContent(text);
                   return ev::undefined();
               });
}

}  // namespace bro::bronze_host
