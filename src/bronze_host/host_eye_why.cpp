// bro.eye.why: why a scene's node or an element of the page is not seen.
#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_eye_creative.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/native_scene_internal.h"

#include "eye/eye_types.h"
#include "eye/eye_why.h"
#include "scene/scene_graph.h"

#include <span>
#include <string>

namespace bro::bronze_host::eye_detail {

bool extractImage(Value v, eye::EyeImage& out, bool allowLiveCapture, std::string& err);  // host_eye_marshal.cpp

namespace {

Value picture(Value, std::span<const Value>) {
    eye::EyeImage image;
    std::string err;
    if (!extractImage(ev::undefined(), image, true, err)) return ev::throwError("bro.eye.why: " + err);
    return makeImageDataValue(image.width, image.height, image.rgba.data());
}

Value whyElement(Value element) {
    const ev::Persistent el(element);
    const ev::Persistent fn(ev::globalValue("__bro_eye_why").value);
    const ev::Persistent draw(ev::makeFunction(ev::NativeFn(picture), 0, "picture"));
    const Value args[] = {el.get(), draw.get()};
    const ev::CallResult r = ev::call(fn.get(), ev::undefined(), args);
    return r.thrown ? ev::throwValue(r.value) : r.value;
}

}  // namespace

Value jsEyeWhy(Value, std::span<const Value> a) {
    if (!hostEngine()) return ev::throwError("bro.eye.why is unavailable in Worker realms");
    if (!a.empty() && hostElementOf(a[0])) return whyElement(a[0]);

    auto* cell = !a.empty() ? unwrapSceneGraphCell(a[0]) : nullptr;
    scene::SceneGraph* graph = cell ? cell->graph() : nullptr;
    if (!graph || a.size() < 2) return ev::throwTypeError("bro.eye.why(scene, node) or bro.eye.why(element): neither was given");
    scene::SceneNode* node = nullptr;
    if (ev::isString(a[1])) {
        const std::string name = ev::toUtf8(a[1]);
        node = graph->findByName(name);
        if (!node) return ev::throwError("bro.eye.why: no node in the scene is named '" + name + "'");
    } else {
        node = unwrapSceneNode(a[1]);
        if (!node) return ev::throwTypeError("bro.eye.why(scene, node): the node is one of the scene's, or its name; this one may have been destroyed");
    }

    const eye::EyeWhyResult r = eye::whyUnseen(*graph, *node);
    ObjectBuilder o;
    o.set("seen", ev::fromBool(r.seen));
    o.set("pixels", ev::fromDouble(r.pixels));
    o.set("contrast", ev::fromDouble(r.contrast));
    o.set("box", hostArrayOf(4, [&](size_t i) { return ev::fromDouble(r.box[i]); }));
    o.set("width", ev::fromDouble(r.width));
    o.set("height", ev::fromDouble(r.height));
    o.set("reasons", hostArrayOf(r.reasons.size(), [&](size_t i) {
        ObjectBuilder b;
        b.set("kind", ev::fromUtf8(r.reasons[i].kind));
        b.set("message", ev::fromUtf8(r.reasons[i].message));
        b.set("node", ev::fromUtf8(r.reasons[i].node));
        return b.get();
    }));
    return o.get();
}

}  // namespace bro::bronze_host::eye_detail
