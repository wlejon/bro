// `bro.gizmo` (docs/gizmo-api.js) — directly bound over bronze::embed::bindNamespace.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/native_scene_internal.h"
#include "engine/engine.h"
#include "engine/gizmo.h"

#include "embed/embed_bind.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace bro::bronze_host {

namespace {

struct GizmoCallbacks {
    ev::Persistent cbPosition;
    ev::Persistent cbOrientation;
    ev::Persistent cbBeginDrag;
    ev::Persistent cbTranslate;
    ev::Persistent cbRotate;
    ev::Persistent cbScale;
    ev::Persistent cbEndDrag;
    ev::Persistent cbHoverChange;

    void clear() {
        cbPosition.set(ev::undefined());
        cbOrientation.set(ev::undefined());
        cbBeginDrag.set(ev::undefined());
        cbTranslate.set(ev::undefined());
        cbRotate.set(ev::undefined());
        cbScale.set(ev::undefined());
        cbEndDrag.set(ev::undefined());
        cbHoverChange.set(ev::undefined());
    }
};

static GizmoCallbacks& gizmoCbs() {
    return hostContext().slot<GizmoCallbacks>(HostSlot::Gizmo);
}

// Calls a handler; what it throws is reported as an event listener's is, and answers undefined.
static Value callHandler(const ev::Persistent& handler, const char* name, std::span<const Value> args = {}) {
    Value fn = handler.get();
    if (!ev::isFunction(fn)) return ev::undefined();
    auto r = ev::call(fn, ev::undefined(), args);
    if (!r.thrown) return r.value;
    reportBronzeError(name, r.value);
    return ev::undefined();
}

// `n` numbers of an array, or of an object's x, y, z, w; false (and `out` as it was) for anything else.
static bool readNumbers(Value v, float* out, uint32_t n) {
    if (!ev::isObject(v)) return false;
    const Rooted from(v);
    static constexpr const char* kNames[4] = {"x", "y", "z", "w"};
    float got[4];
    for (uint32_t i = 0; i < n; ++i) {
        Value e = ev::getElement(from, i);
        if (ev::isUndefined(e)) e = ev::getProperty(from, kNames[i]);
        if (!ev::isNumber(e)) return false;
        got[i] = static_cast<float>(ev::toDouble(e));
    }
    std::copy(got, got + n, out);
    return true;
}

static bromath::Vec3 callPositionHandler() {
    float p[3] = {0, 0, 0};
    readNumbers(callHandler(gizmoCbs().cbPosition, "bro.gizmo position"), p, 3);
    return {p[0], p[1], p[2]};
}

static bromath::Quat callOrientationHandler() {
    float q[4] = {0, 0, 0, 1};
    readNumbers(callHandler(gizmoCbs().cbOrientation, "bro.gizmo orientation"), q, 4);
    return {q[0], q[1], q[2], q[3]};
}

// A CSS colour string, decoded to the scene's linear light (as every scene colour string is).
static void parseHexColor(const std::string& s, float (&out)[4]) {
    float r, g, b, a;
    if (!parseHexOrCssColor(s, r, g, b, a)) return;
    out[0] = r;
    out[1] = g;
    out[2] = b;
    out[3] = a;
}

std::optional<const char*> gizmoHoveredGet() {
    auto* e = hostEngine();
    if (!e) return std::nullopt;
    switch (e->gizmo().hovered()) {
        case engine::GizmoAxis::X: return "x";
        case engine::GizmoAxis::Y: return "y";
        case engine::GizmoAxis::Z: return "z";
        case engine::GizmoAxis::XY: return "xy";
        case engine::GizmoAxis::YZ: return "yz";
        case engine::GizmoAxis::XZ: return "xz";
        case engine::GizmoAxis::View: return "view";
        case engine::GizmoAxis::Center: return "center";
        default: return std::nullopt;
    }
}

bool gizmoVisibleGet() {
    auto* e = hostEngine();
    return e ? e->gizmo().visible() : false;
}

bool gizmoDraggingGet() {
    auto* e = hostEngine();
    return e ? e->gizmo().isDragging() : false;
}

void gizmoShow() {
    if (auto* e = hostEngine()) e->gizmo().show();
}

void gizmoHide() {
    if (auto* e = hostEngine()) e->gizmo().hide();
}

void gizmoSetMode(std::string_view mode) {
    auto* e = hostEngine();
    if (!e) return;
    if (mode == "translate")   e->gizmo().setMode(engine::GizmoMode::Translate);
    else if (mode == "rotate") e->gizmo().setMode(engine::GizmoMode::Rotate);
    else if (mode == "scale")  e->gizmo().setMode(engine::GizmoMode::Scale);
    else ev::throwTypeError("bro.gizmo.setMode: '" + std::string(mode) + "' is none of translate, rotate, scale");
}

void gizmoSetSpace(std::string_view space) {
    auto* e = hostEngine();
    if (!e) return;
    if (space == "local") e->gizmo().setSpace(engine::GizmoSpace::Local);
    else if (space == "world") e->gizmo().setSpace(engine::GizmoSpace::World);
    else ev::throwTypeError("bro.gizmo.setSpace: '" + std::string(space) + "' is neither world nor local");
}

void gizmoSetPosition(double x, double y, double z) {
    if (auto* e = hostEngine()) {
        e->gizmo().setPosition(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
    }
}

void gizmoSetOrientation(double x, double y, double z, double w) {
    if (auto* e = hostEngine()) {
        e->gizmo().setOrientation(bromath::Quat(static_cast<float>(x), static_cast<float>(y),
                                                static_cast<float>(z), static_cast<float>(w)));
    }
}

constexpr std::pair<const char*, engine::GizmoAxis> kHandleNames[] = {
    {"x", engine::GizmoAxis::X},   {"y", engine::GizmoAxis::Y},   {"z", engine::GizmoAxis::Z},
    {"xy", engine::GizmoAxis::XY}, {"yz", engine::GizmoAxis::YZ}, {"xz", engine::GizmoAxis::XZ},
    {"view", engine::GizmoAxis::View}, {"center", engine::GizmoAxis::Center}};

// A mode's handles: an array of their names, or null for all of them.
uint16_t readHandles(Value v, const char* mode) {
    if (ev::isNull(v)) return 0xFFFF;
    if (!ev::isArray(v)) ev::throwTypeError(std::string("bro.gizmo.configure: handles.") + mode + " must be an array of handle names, or null");
    const Rooted list(v);
    uint16_t bits = 0;
    const uint32_t n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(list, "length")));
    for (uint32_t i = 0; i < n; ++i) {
        const std::string name = ev::toUtf8(ev::getElement(list, i));
        const auto* at = std::find_if(std::begin(kHandleNames), std::end(kHandleNames), [&](const auto& h) { return name == h.first; });
        if (at == std::end(kHandleNames)) ev::throwTypeError("bro.gizmo.configure: '" + name + "' is no handle");
        bits |= static_cast<uint16_t>(1u << static_cast<unsigned>(at->second));
    }
    return bits;
}

Value gizmoConfigure(Value, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        ev::throwTypeError("bro.gizmo.configure: config is required");
    }
    if (!ev::isObject(args[0])) {
        ev::throwTypeError("bro.gizmo.configure: config must be an object");
    }
    auto* e = hostEngine();
    if (!e) return ev::undefined();

    ev::Persistent cfgObj(args[0]);
    auto& cfg = e->gizmo().config();

    Value sizeV = ev::getProperty(cfgObj.get(), "size");
    if (!ev::isUndefined(sizeV)) cfg.targetPixelSize = static_cast<float>(ev::toDouble(sizeV));

    Value emV = ev::getProperty(cfgObj.get(), "emissive");
    if (!ev::isUndefined(emV)) cfg.emissive = static_cast<float>(ev::toDouble(emV));

    Value emHoverV = ev::getProperty(cfgObj.get(), "emissiveHover");
    if (!ev::isUndefined(emHoverV)) cfg.emissiveHover = static_cast<float>(ev::toDouble(emHoverV));

    Value aotV = ev::getProperty(cfgObj.get(), "alwaysOnTop");
    if (!ev::isUndefined(aotV)) cfg.alwaysOnTop = ev::toBool(aotV);

    static constexpr const char* kModes[3] = {"translate", "rotate", "scale"};
    if (Value handlesV = ev::getProperty(cfgObj.get(), "handles"); ev::isNull(handlesV)) {
        for (uint16_t& h : cfg.handles) h = 0xFFFF;
    } else if (ev::isObject(handlesV)) {
        ev::Persistent handles(handlesV);
        for (int m = 0; m < 3; ++m)
            if (Value v = ev::getProperty(handles.get(), kModes[m]); !ev::isUndefined(v)) cfg.handles[m] = readHandles(v, kModes[m]);
    }
    if (Value snapV = ev::getProperty(cfgObj.get(), "snap"); ev::isNull(snapV)) {
        cfg.snapTranslate = cfg.snapRotate = cfg.snapScale = 0.0f;
    } else if (ev::isObject(snapV)) {
        ev::Persistent snap(snapV);
        float* const steps[3] = {&cfg.snapTranslate, &cfg.snapRotate, &cfg.snapScale};
        for (int m = 0; m < 3; ++m) {
            Value v = ev::getProperty(snap.get(), kModes[m]);
            if (ev::isUndefined(v)) continue;
            const double step = ev::toDouble(v);
            if (!(step >= 0.0) || !std::isfinite(step)) ev::throwRangeError(std::string("bro.gizmo.configure: snap.") + kModes[m] + " must be 0 or more");
            *steps[m] = static_cast<float>(step);
        }
    }

    Value colorsV = ev::getProperty(cfgObj.get(), "colors");
    if (ev::isObject(colorsV)) {
        ev::Persistent colorsObj(colorsV);
        auto readColor = [&](const char* key, float (&dst)[4]) {
            Value cv = ev::getProperty(colorsObj.get(), key);
            if (!ev::isUndefined(cv) && !ev::isNull(cv)) {
                parseHexColor(ev::toUtf8(cv), dst);
            }
        };
        readColor("x", cfg.colorX);
        readColor("y", cfg.colorY);
        readColor("z", cfg.colorZ);
        readColor("hover", cfg.colorHover);
        readColor("active", cfg.colorActive);
    }
    return ev::undefined();
}

Value gizmoAttach(Value, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        ev::throwTypeError("bro.gizmo.attach: handlers is required");
    }
    if (!ev::isObject(args[0])) {
        ev::throwTypeError("bro.gizmo.attach: handlers must be an object");
    }
    auto* e = hostEngine();
    if (!e) return ev::undefined();

    ev::Persistent hObj(args[0]);
    e->gizmo().clearCallbacks();
    auto& cbs = gizmoCbs();
    cbs.clear();

    Value pos = ev::getProperty(hObj.get(), "position");
    if (ev::isFunction(pos)) {
        cbs.cbPosition.set(pos);
        e->gizmo().onGetPosition = &callPositionHandler;
    }

    Value orient = ev::getProperty(hObj.get(), "orientation");
    if (ev::isFunction(orient)) {
        cbs.cbOrientation.set(orient);
        e->gizmo().onGetOrientation = &callOrientationHandler;
    }

    Value bDrag = ev::getProperty(hObj.get(), "beginDrag");
    if (ev::isFunction(bDrag)) {
        cbs.cbBeginDrag.set(bDrag);
        e->gizmo().onBeginDrag = []() {
            callHandler(gizmoCbs().cbBeginDrag, "bro.gizmo beginDrag");
        };
    }

    Value trans = ev::getProperty(hObj.get(), "translate");
    if (ev::isFunction(trans)) {
        cbs.cbTranslate.set(trans);
        e->gizmo().onTranslate = [](const bromath::Vec3& d) {
            Value cbArgs[3] = {ev::fromDouble(d.x), ev::fromDouble(d.y), ev::fromDouble(d.z)};
            callHandler(gizmoCbs().cbTranslate, "bro.gizmo translate", cbArgs);
        };
    }

    Value rot = ev::getProperty(hObj.get(), "rotate");
    if (ev::isFunction(rot)) {
        cbs.cbRotate.set(rot);
        e->gizmo().onRotate = [](const bromath::Quat& q) {
            Value cbArgs[4] = {ev::fromDouble(q.x), ev::fromDouble(q.y), ev::fromDouble(q.z), ev::fromDouble(q.w)};
            callHandler(gizmoCbs().cbRotate, "bro.gizmo rotate", cbArgs);
        };
    }

    Value sc = ev::getProperty(hObj.get(), "scale");
    if (ev::isFunction(sc)) {
        cbs.cbScale.set(sc);
        e->gizmo().onScale = [](const bromath::Vec3& s) {
            Value cbArgs[3] = {ev::fromDouble(s.x), ev::fromDouble(s.y), ev::fromDouble(s.z)};
            callHandler(gizmoCbs().cbScale, "bro.gizmo scale", cbArgs);
        };
    }

    Value eDrag = ev::getProperty(hObj.get(), "endDrag");
    if (ev::isFunction(eDrag)) {
        cbs.cbEndDrag.set(eDrag);
        e->gizmo().onEndDrag = [](bool committed) {
            Value arg = ev::fromBool(committed);
            callHandler(gizmoCbs().cbEndDrag, "bro.gizmo endDrag", std::span<const Value>(&arg, 1));
        };
    }

    Value hChg = ev::getProperty(hObj.get(), "hoverChange");
    if (ev::isFunction(hChg)) {
        cbs.cbHoverChange.set(hChg);
        e->gizmo().onHoverChange = []() {
            callHandler(gizmoCbs().cbHoverChange, "bro.gizmo hoverChange");
        };
    }

    e->gizmo().show();
    return ev::undefined();
}

void gizmoDetach() {
    if (auto* e = hostEngine()) {
        e->gizmo().clearCallbacks();
        e->gizmo().hide();
    }
    if (auto* cbs = hostContext().slotIfPresent<GizmoCallbacks>(HostSlot::Gizmo)) cbs->clear();
}

}  // namespace

void installGizmoApi(Value broRoot) {
    ev::Persistent root(broRoot);
    Value gizmoObj = ev::getProperty(root.get(), "gizmo");
    if (!ev::isObject(gizmoObj)) return;
    ev::bindNamespace(gizmoObj, "bro.gizmo")
        .prop<&gizmoVisibleGet>("visible")
        .prop<&gizmoDraggingGet>("dragging")
        .prop<&gizmoHoveredGet>("hovered")
        .fn<&gizmoShow>("show")
        .fn<&gizmoHide>("hide")
        .requiredFn<&gizmoSetMode>("setMode")
        .requiredFn<&gizmoSetSpace>("setSpace")
        .requiredFn<&gizmoSetPosition>("setPosition")
        .requiredFn<&gizmoSetOrientation>("setOrientation")
        .rawFn("configure", 1, &gizmoConfigure)
        .rawFn("attach", 1, &gizmoAttach)
        .fn<&gizmoDetach>("detach");
}

}  // namespace bro::bronze_host
