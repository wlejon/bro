// `bro.video.output` (docs/video-output-api.js): the viewer's video settings
// as the app and the settings panel see them. What the app lets apply
// (policy, allow) and what the device offers (info). The settings themselves
// are graphics.* keys in bro.settings (engine/video_output.h).

#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "engine/engine.h"
#include "engine/video_output.h"
#include "render/vulkan_context.h"
#include "util/json_in.h"

#include <span>
#include <string>

namespace bro::bronze_host {

namespace {

Value policyValue(const engine::VideoOutputPolicy& p) {
    ObjectBuilder o;
    for (const char* name : engine::VideoOutputPolicy::kParts) o.set(name, p.part(name));
    return o.get();
}

std::string stringify(Value v) {
    ev::Persistent vp(v);
    auto jsonG = ev::globalValue("JSON");
    if (!jsonG.found || !ev::isObject(jsonG.value)) return {};
    ev::Persistent jp(jsonG.value);
    Value fn = ev::getProperty(jp.get(), "stringify");
    if (!ev::isFunction(fn)) return {};
    Value arg = vp.get();
    ev::CallResult r = ev::call(fn, jp.get(), std::span<const Value>(&arg, 1));
    if (r.thrown || ev::isUndefined(r.value)) return {};
    return ev::toUtf8(r.value);
}

constexpr const char* kPartsError =
    "bro.video.output.allow: parts are picture, colorVision, quality and comfort, each true or false";

} // namespace

void installVideoOutputApi(ev::Value broRoot) {
    ev::Persistent root(broRoot);
    ev::Value videoObj = ev::getProperty(root.get(), "video");
    if (!ev::isObject(videoObj)) return;
    ev::Persistent video(videoObj);
    ObjectBuilder out;
    {
        ev::Persistent parts(ev::makeArray(4));
        uint32_t i = 0;
        for (const char* p : engine::VideoOutputPolicy::kParts)
            parts.set(ev::setElement(parts.get(), i++, ev::fromUtf8(p)));
        out.set("parts", parts.get());
    }

    out.def("policy", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = hostEngine();
        return policyValue(eng ? eng->videoOutputPolicy() : engine::VideoOutputPolicy{});
    });

    // allow(parts): an object of parts merged over the current policy, or
    // one of bro.json's forms (true, false, "exact", "none") replacing it.
    out.def("allow", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        if (!eng) return ev::undefined();
        if (a.empty()) return ev::throwTypeError("bro.video.output.allow: parts are required");
        engine::VideoOutputPolicy p = eng->videoOutputPolicy();
        if (ev::isObject(a[0])) {
            util::JsonValue v;
            if (!util::parseJson(stringify(a[0]), v) || !v.isObject()) return ev::throwTypeError(kPartsError);
            for (const auto& [name, val] : v.object) {
                bool* part = p.part(name);
                if (!part || val.type != util::JsonValue::Type::Bool) return ev::throwTypeError(kPartsError);
                *part = val.boolean;
            }
        } else {
            util::JsonValue v;
            if (ev::isBool(a[0])) { v.type = util::JsonValue::Type::Bool; v.boolean = ev::toBool(a[0]); }
            else { v.type = util::JsonValue::Type::String; v.string = ev::toUtf8(a[0]); }
            std::string why;
            if (!engine::parseVideoOutputPolicy(v, p, why)) return ev::throwTypeError("bro.video.output.allow: " + why);
        }
        eng->allowVideoOutput(p);
        return policyValue(p);
    });

    // What the device offers the settings: ray tracing, HDR output.
    out.def("info", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = hostEngine();
        ObjectBuilder o;
        render::VulkanContext* vk = eng ? eng->vulkanContext() : nullptr;
        o.set("gpu", vk != nullptr);
        o.set("rayTracing", vk && vk->hasRayQuery());
        o.set("hdr", eng && eng->hdrOutput());
        return o.get();
    });

    video.set(ev::setProperty(video.get(), "output", out.get()));
}

} // namespace bro::bronze_host
