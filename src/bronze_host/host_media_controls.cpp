// What js/media_controls.js has of the host, on `__bro_media`:
//   controlsBegin(), controlsRow(label, on), controlsEnd(element, shown, open, over, overRow, first, sound)
//                                  what an element with `controls` shows now (layout/media_controls.h)
//   controlsNone(element)          and that it shows none
//   controlsAt(element, x, y, width, height) -> [part, value]
//                                  what is there, of a content box of that size

#include "bronze_host/host_element_video.h"
#include "bronze_host/host_media_hooks.h"
#include "bronze_host/host_values.h"
#include "dom/element.h"
#include "layout/el_video.h"
#include "layout/media_controls.h"

#include <memory>
#include <utility>

namespace bro::bronze_host {

namespace {

using layout::MediaControls;

/// Those controlsBegin..controlsEnd is making. Nothing else runs in between.
std::shared_ptr<MediaControls>& making() {
    static std::shared_ptr<MediaControls> controls;
    return controls;
}

void show(layout::ElVideo* v, std::shared_ptr<MediaControls> controls) {
    if (!v) return;
    v->controls = std::move(controls);
    if (dom::Element* el = v->element()) el->markPaintDirty();
}

Value controlsEnd(Value, std::span<const Value> a) {
    std::shared_ptr<MediaControls> made = std::exchange(making(), nullptr);
    if (!made) return ev::undefined();
    made->shown = boolAt(a, 1);
    made->open = boolAt(a, 2);
    made->over = static_cast<MediaControls::Part>(i32At(a, 3));
    made->overRow = i32At(a, 4);
    made->first = i32At(a, 5);
    made->sound = boolAt(a, 6);
    show(mediaControlOf(argAt(a, 0), true), std::move(made));
    return ev::undefined();
}

Value controlsAt(Value, std::span<const Value> a) {
    const layout::ElVideo* v = mediaControlOf(argAt(a, 0), false);
    MediaControls::Hit hit;
    if (v && v->controls)
        hit = v->controls->at(static_cast<float>(numAt(a, 1)), static_cast<float>(numAt(a, 2)),
                              static_cast<float>(numAt(a, 3)), static_cast<float>(numAt(a, 4)), v->duration());
    ArrayBuilder out;
    out.push(ev::fromDouble(static_cast<int>(hit.part)));
    out.push(ev::fromDouble(hit.value));
    return out.get();
}

}  // namespace

void addMediaControlHooks(ObjectBuilder& b) {
    b.def("controlsBegin", 0, [](Value, std::span<const Value>) {
        making() = std::make_shared<MediaControls>();
        return ev::undefined();
    });
    b.def("controlsRow", 2, [](Value, std::span<const Value> a) {
        if (making()) making()->rows.push_back({ev::toUtf8(argAt(a, 0)), boolAt(a, 1)});
        return ev::undefined();
    });
    b.def("controlsEnd", 7, controlsEnd);
    b.def("controlsNone", 1, [](Value, std::span<const Value> a) {
        show(mediaControlOf(argAt(a, 0), false), nullptr);
        return ev::undefined();
    });
    b.def("controlsAt", 5, controlsAt);
}

}  // namespace bro::bronze_host
