// What js/text_tracks.js and js/cue_display.js have of the host, on `__bro_media`:
//   trackUrl(track)               the URL a <track>'s src names
//   tracksWaiting(element, on)    canplaythrough waits for a track that is loading
//   cuesBegin(), cueRegion(...), cueAdd(...), cueBox(...), cueRun(...), cuesEnd(element)
//                                 the cues an element shows now: each cue is followed by its runs of text
// And what the DOM says of a <track> (Document::setTrackNotice), handed to
// `tracksNoted` in a task: it is said in the middle of a change.

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_element_video.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_media_hooks.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_url_reflect.h"
#include "bronze_host/host_values.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/node_handle.h"
#include "layout/cue_paint.h"
#include "layout/draw_traversal.h"
#include "layout/el_video.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

using layout::Cue;
using layout::CueOverlay;
using ElementHandle = dom::NodeHandle<dom::Element>;

std::vector<ElementHandle>& notedTracks() {
    static auto* all = new std::vector<ElementHandle>();
    return *all;
}

void tellNoted() {
    for (const ElementHandle& handle : std::exchange(notedTracks(), {})) {
        dom::Element* el = handle.get();
        if (!el) continue;
        const CompartmentScope scope(el->document());
        if (!scope.entered()) continue;
        if (const ev::CallResult r = callMediaHook("tracksNoted", hostElementValue(el)); r.thrown)
            reportBronzeError("text tracks", r.value);
    }
}

void noteTrack(dom::Element* el) {
    auto& all = notedTracks();
    if (std::any_of(all.begin(), all.end(), [el](const ElementHandle& h) { return h.get() == el; })) return;
    const bool first = all.empty();
    all.emplace_back(el->document(), el);
    if (first) postHostTask(tellNoted);
}

/// The overlay cuesBegin..cuesEnd is making. Nothing else runs in between.
std::shared_ptr<CueOverlay>& making() {
    static std::shared_ptr<CueOverlay> overlay;
    return overlay;
}

std::string textAt(std::span<const Value> a, size_t i) { return ev::toUtf8(argAt(a, i)); }
float floatAt(std::span<const Value> a, size_t i) { return static_cast<float>(numAt(a, i)); }

/// `other` for a colour that is not one.
bromath::Color colourAt(std::span<const Value> a, size_t i, bromath::Color other) {
    bromath::Color c = other;
    const std::string text = textAt(a, i);
    return !text.empty() && layout::DrawTraversal::tryParseColor(text, c) ? c : other;
}

Cue::Side sideAt(std::span<const Value> a, size_t i) {
    const std::string s = textAt(a, i);
    if (s == "start") return Cue::Side::Start;
    if (s == "center") return Cue::Side::Center;
    if (s == "end") return Cue::Side::End;
    if (s == "left" || s == "line-left") return Cue::Side::Left;
    if (s == "right" || s == "line-right") return Cue::Side::Right;
    return Cue::Side::Auto;
}

Value cueRegion(Value, std::span<const Value> a) {
    if (!making()) return ev::undefined();
    layout::CueRegion r;
    r.width = numAt(a, 0);
    r.lines = numAt(a, 1);
    r.anchorX = numAt(a, 2);
    r.anchorY = numAt(a, 3);
    r.viewX = numAt(a, 4);
    r.viewY = numAt(a, 5);
    r.scroll = boolAt(a, 6);
    r.back = colourAt(a, 7, r.back);
    making()->regions.push_back(r);
    return ev::undefined();
}

Value cueAdd(Value, std::span<const Value> a) {
    if (!making()) return ev::undefined();
    Cue c;
    c.serial = numAt(a, 0);
    c.region = satCast<int>(numAt(a, 1));
    const std::string vertical = textAt(a, 2);
    c.vertical = vertical == "rl"   ? Cue::Vertical::RightToLeft
                 : vertical == "lr" ? Cue::Vertical::LeftToRight
                                    : Cue::Vertical::None;
    c.snapToLines = boolAt(a, 3);
    c.line = ev::toDouble(argAt(a, 4));   // NaN is `auto`
    c.lineAlign = sideAt(a, 5);
    c.position = ev::toDouble(argAt(a, 6));
    c.positionAlign = sideAt(a, 7);
    c.size = numAt(a, 8);
    c.align = sideAt(a, 9);
    c.before = satCast<int>(numAt(a, 10));
    c.back = colourAt(a, 11, c.back);
    c.lineTimes = floatAt(a, 12);
    c.linePx = floatAt(a, 13);
    c.wrap = boolAt(a, 14);
    c.keepSpaces = boolAt(a, 15);
    making()->cues.push_back(std::move(c));
    return ev::undefined();
}

Value cueBox(Value, std::span<const Value> a) {
    if (!making() || making()->cues.empty()) return ev::undefined();
    Cue& c = making()->cues.back();
    c.balance = boolAt(a, 0);
    c.outlineTimes = floatAt(a, 1);
    c.outlinePx = floatAt(a, 2);
    c.outline = colourAt(a, 3, c.outline);
    return ev::undefined();
}

Value cueRun(Value, std::span<const Value> a) {
    if (!making() || making()->cues.empty()) return ev::undefined();
    layout::CueRun r;
    r.text = textAt(a, 0);
    r.ruby = satCast<int>(numAt(a, 1));
    r.sizeTimes = floatAt(a, 2);
    r.sizePx = floatAt(a, 3);
    r.family = textAt(a, 4);
    r.weight = satCast<int>(numAt(a, 5));
    r.italic = boolAt(a, 6);
    r.color = colourAt(a, 7, r.color);
    r.opacity = floatAt(a, 8);
    r.hidden = boolAt(a, 9);
    r.underline = boolAt(a, 10);
    r.through = boolAt(a, 11);
    r.over = boolAt(a, 12);
    r.shadow = textAt(a, 13);
    r.back = colourAt(a, 14, r.back);
    making()->cues.back().runs.push_back(std::move(r));
    return ev::undefined();
}

Value cuesEnd(Value, std::span<const Value> a) {
    const std::shared_ptr<CueOverlay> made = std::exchange(making(), nullptr);
    layout::ElVideo* v = mediaControlOf(argAt(a, 0), made && !made->cues.empty());
    if (!v || !made) return ev::undefined();
    if (v->cues) made->follow(*v->cues);
    v->cues = made->cues.empty() ? nullptr : made;
    if (dom::Element* el = v->element()) el->markPaintDirty();
    return ev::undefined();
}

}  // namespace

void addTextTrackHooks(ObjectBuilder& b) {
    dom::Document::setTrackNotice(&noteTrack);
    b.def("trackUrl", 1, [](Value, std::span<const Value> a) {
        const HostNodeState* st = hostNodeStateOfValue(argAt(a, 0));
        return ev::fromUtf8(st && st->el ? reflectedUrl(st->el, "src") : std::string());
    });
    b.def("tracksWaiting", 2, [](Value, std::span<const Value> a) {
        const bool on = boolAt(a, 1);
        if (layout::ElVideo* v = mediaControlOf(argAt(a, 0), on)) v->tracksLoading = on;
        return ev::undefined();
    });
    b.def("cuesBegin", 0, [](Value, std::span<const Value>) {
        making() = std::make_shared<CueOverlay>();
        return ev::undefined();
    });
    b.def("cueRegion", 8, cueRegion);
    b.def("cueAdd", 16, cueAdd);
    b.def("cueBox", 4, cueBox);
    b.def("cueRun", 15, cueRun);
    b.def("cuesEnd", 1, cuesEnd);
}

}  // namespace bro::bronze_host
