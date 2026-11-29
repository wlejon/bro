// `bro.gizmo` (docs/gizmo-api.js) — directly bound over bronze::embed::bindNamespace.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/native_scene_internal.h"
#include "engine/engine.h"
#include "engine/gizmo.h"

#include "embed/embed_bind.h"

#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <string_view>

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

static GizmoCallbacks s_cbs;

static bromath::Vec3 callPositionHandler() {
    Value fn = s_cbs.cbPosition.get();
    if (ev::isFunction(fn)) {
        auto r = ev::call(fn, ev::undefined(), {});
        if (!r.thrown && ev::isObject(r.value)) {
            const Rooted res(r.value);
            Value e0 = ev::getElement(res, 0);
            Value e1 = ev::getElement(res, 1);
            Value e2 = ev::getElement(res, 2);
            if (ev::isNumber(e0) && ev::isNumber(e1) && ev::isNumber(e2)) {
                return {static_cast<float>(ev::toDouble(e0)),
                        static_cast<float>(ev::toDouble(e1)),
                        static_cast<float>(ev::toDouble(e2))};
            }
        }
    }
    return {0, 0, 0};
}

static bromath::Quat callOrientationHandler() {
    Value fn = s_cbs.cbOrientation.get();
    if (ev::isFunction(fn)) {
        auto r = ev::call(fn, ev::undefined(), {});
        if (!r.thrown && ev::isObject(r.value)) {
            const Rooted res(r.value);
            Value e0 = ev::getElement(res, 0);
            Value e1 = ev::getElement(res, 1);
            Value e2 = ev::getElement(res, 2);
            Value e3 = ev::getElement(res, 3);
            if (ev::isNumber(e0) && ev::isNumber(e1) && ev::isNumber(e2) && ev::isNumber(e3)) {
                return {static_cast<float>(ev::toDouble(e0)),
                        static_cast<float>(ev::toDouble(e1)),
                        static_cast<float>(ev::toDouble(e2)),
                        static_cast<float>(ev::toDouble(e3))};
            }
        }
    }
    return {0, 0, 0, 1};
}

static void parseHexColor(const std::string& s, float (&out)[4]) {
    if (s.empty() || s[0] != '#') return;
    unsigned long val = std::strtoul(s.c_str() + 1, nullptr, 16);
    if (s.size() == 7) {
        out[0] = ((val >> 16) & 0xFF) / 255.0f;
        out[1] = ((val >> 8) & 0xFF) / 255.0f;
        out[2] = (val & 0xFF) / 255.0f;
        out[3] = 1.0f;
    } else if (s.size() == 9) {
        out[0] = ((val >> 24) & 0xFF) / 255.0f;
        out[1] = ((val >> 16) & 0xFF) / 255.0f;
        out[2] = ((val >> 8) & 0xFF) / 255.0f;
        out[3] = (val & 0xFF) / 255.0f;
    }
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
}

void gizmoSetSpace(std::string_view space) {
    auto* e = hostEngine();
    if (!e) return;
    if (space == "local") e->gizmo().setSpace(engine::GizmoSpace::Local);
    else                  e->gizmo().setSpace(engine::GizmoSpace::World);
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
    s_cbs.clear();

    Value pos = ev::getProperty(hObj.get(), "position");
    if (ev::isFunction(pos)) {
        s_cbs.cbPosition.set(pos);
        e->gizmo().onGetPosition = &callPositionHandler;
    }

    Value orient = ev::getProperty(hObj.get(), "orientation");
    if (ev::isFunction(orient)) {
        s_cbs.cbOrientation.set(orient);
        e->gizmo().onGetOrientation = &callOrientationHandler;
    }

    Value bDrag = ev::getProperty(hObj.get(), "beginDrag");
    if (ev::isFunction(bDrag)) {
        s_cbs.cbBeginDrag.set(bDrag);
        e->gizmo().onBeginDrag = []() {
            Value fn = s_cbs.cbBeginDrag.get();
            if (ev::isFunction(fn)) ev::call(fn, ev::undefined(), {});
        };
    }

    Value trans = ev::getProperty(hObj.get(), "translate");
    if (ev::isFunction(trans)) {
        s_cbs.cbTranslate.set(trans);
        e->gizmo().onTranslate = [](const bromath::Vec3& d) {
            Value fn = s_cbs.cbTranslate.get();
            if (ev::isFunction(fn)) {
                Value cbArgs[3] = {ev::fromDouble(d.x), ev::fromDouble(d.y), ev::fromDouble(d.z)};
                ev::call(fn, ev::undefined(), cbArgs);
            }
        };
    }

    Value rot = ev::getProperty(hObj.get(), "rotate");
    if (ev::isFunction(rot)) {
        s_cbs.cbRotate.set(rot);
        e->gizmo().onRotate = [](const bromath::Quat& q) {
            Value fn = s_cbs.cbRotate.get();
            if (ev::isFunction(fn)) {
                Value cbArgs[4] = {ev::fromDouble(q.x), ev::fromDouble(q.y),
                                   ev::fromDouble(q.z), ev::fromDouble(q.w)};
                ev::call(fn, ev::undefined(), cbArgs);
            }
        };
    }

    Value sc = ev::getProperty(hObj.get(), "scale");
    if (ev::isFunction(sc)) {
        s_cbs.cbScale.set(sc);
        e->gizmo().onScale = [](const bromath::Vec3& s) {
            Value fn = s_cbs.cbScale.get();
            if (ev::isFunction(fn)) {
                Value cbArgs[3] = {ev::fromDouble(s.x), ev::fromDouble(s.y), ev::fromDouble(s.z)};
                ev::call(fn, ev::undefined(), cbArgs);
            }
        };
    }

    Value eDrag = ev::getProperty(hObj.get(), "endDrag");
    if (ev::isFunction(eDrag)) {
        s_cbs.cbEndDrag.set(eDrag);
        e->gizmo().onEndDrag = [](bool committed) {
            Value fn = s_cbs.cbEndDrag.get();
            if (ev::isFunction(fn)) {
                Value arg = ev::fromBool(committed);
                ev::call(fn, ev::undefined(), std::span<const Value>(&arg, 1));
            }
        };
    }

    Value hChg = ev::getProperty(hObj.get(), "hoverChange");
    if (ev::isFunction(hChg)) {
        s_cbs.cbHoverChange.set(hChg);
        e->gizmo().onHoverChange = []() {
            Value fn = s_cbs.cbHoverChange.get();
            if (ev::isFunction(fn)) ev::call(fn, ev::undefined(), {});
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
    s_cbs.clear();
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
