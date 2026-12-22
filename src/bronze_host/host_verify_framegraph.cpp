// Agent-facing Vulkan 3D `SceneFrameGraph` hazard verifier:
// `bro.verify.verifyFrameGraph(passes, opts?)`.

#include "bronze_host/host_verify.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_solve.h"
#include "embed/embed_options.h"
#include "scene/vulkan/frame/scene_frame_graph_verify.h"
#include "util/time.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

bool isPlainJsObject(Value v) {
    return ev::isObject(v) && !ev::isArray(v) && !ev::isFunction(v);
}

uint32_t readJsArrayLen(Value arr) {
    if (!ev::isArray(arr)) return 0;
    Value lv = ev::getProperty(arr, "length");
    if (!ev::isNumber(lv)) return 0;
    const double d = ev::toDouble(lv);
    return (std::isfinite(d) && d > 0.0) ? static_cast<uint32_t>(std::min(d, 65536.0)) : 0;
}

const char* frameGraphHazardKindName(scene::vk::FrameGraphHazardKind k) noexcept {
    switch (k) {
        case scene::vk::FrameGraphHazardKind::IntraPassConflict:        return "intra-pass-conflict";
        case scene::vk::FrameGraphHazardKind::HdrScopeFeedback:         return "hdr-scope-feedback";
        case scene::vk::FrameGraphHazardKind::LayoutMismatch:           return "layout-mismatch";
        case scene::vk::FrameGraphHazardKind::UninitializedRead:        return "uninitialized-read";
        case scene::vk::FrameGraphHazardKind::MissingSameLayoutBarrier: return "missing-same-layout-barrier";
        case scene::vk::FrameGraphHazardKind::BarrierInsideRenderPass:  return "barrier-inside-render-pass";
        case scene::vk::FrameGraphHazardKind::AsyncComputeHazard:       return "async-compute-hazard";
    }
    return "unknown";
}

bool parseImageAccessName(std::string_view name, scene::vk::ImageAccess& out) {
    if (name == "sampled" || name == "Sampled") { out = scene::vk::ImageAccess::Sampled; return true; }
    if (name == "colorTarget" || name == "ColorTarget") { out = scene::vk::ImageAccess::ColorTarget; return true; }
    if (name == "depthTarget" || name == "DepthTarget") { out = scene::vk::ImageAccess::DepthTarget; return true; }
    if (name == "transferSrc" || name == "TransferSrc") { out = scene::vk::ImageAccess::TransferSrc; return true; }
    if (name == "transferDst" || name == "TransferDst") { out = scene::vk::ImageAccess::TransferDst; return true; }
    if (name == "storage" || name == "Storage") { out = scene::vk::ImageAccess::Storage; return true; }
    return false;
}

bool parseImageLayoutName(std::string_view name, VkImageLayout& out) {
    if (name == "undefined") { out = VK_IMAGE_LAYOUT_UNDEFINED; return true; }
    if (name == "shaderReadOnly") { out = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; return true; }
    if (name == "colorAttachment") { out = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; return true; }
    if (name == "depthAttachment") { out = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL; return true; }
    if (name == "depthReadOnly") { out = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL; return true; }
    if (name == "transferSrc") { out = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; return true; }
    if (name == "transferDst") { out = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; return true; }
    if (name == "general") { out = VK_IMAGE_LAYOUT_GENERAL; return true; }
    return false;
}

}  // namespace

Value jsVerifyFrameGraph(Value, std::span<const Value> args) {
    if (args.empty() || !ev::isArray(args[0])) {
        return ev::throwTypeError("bro.verify.verifyFrameGraph(passes, opts?) requires a passes Array");
    }
    ev::Persistent passesArr(args[0]);
    const uint32_t numPasses = readJsArrayLen(passesArr.get());
    if (numPasses == 0) {
        return ev::throwTypeError("bro.verify.verifyFrameGraph: passes must be a non-empty Array");
    }

    const double t0 = util::currentTimeMs();

    // Virtual SceneVkImage registry with stable addresses (std::deque never invalidates pointers).
    std::deque<scene::vk::SceneVkImage> images;
    std::unordered_map<std::string, scene::vk::SceneVkImage*> nameToImage;
    std::unordered_map<const scene::vk::SceneVkImage*, std::string> imageToName;

    auto getOrCreateImage = [&](const std::string& name) -> scene::vk::SceneVkImage* {
        if (auto it = nameToImage.find(name); it != nameToImage.end()) return it->second;
        scene::vk::SceneVkImage img{};
        img.image = reinterpret_cast<VkImage>(static_cast<uintptr_t>(images.size() + 1u));
        images.push_back(img);
        scene::vk::SceneVkImage* ptr = &images.back();
        nameToImage.emplace(name, ptr);
        imageToName.emplace(ptr, name);
        return ptr;
    };

    scene::vk::FrameGraphVerifyConfig cfg;
    if (args.size() > 1 && !ev::isUndefined(args[1]) && !ev::isNull(args[1])) {
        if (!isPlainJsObject(args[1])) {
            return ev::throwTypeError("bro.verify.verifyFrameGraph: opts must be a plain object");
        }
        const ev::Options op(args[1], "bro.verify.verifyFrameGraph",
                             {"msaa", "asyncComputeActive", "emitSameLayoutBarriers",
                              "hdr", "hdrMsaa", "depth", "depthMsaa", "gbuffer", "gbufferMsaa",
                              "externallyInitialized", "initialLayouts"});
        auto reqBool = [&](const char* k, bool& dst) {
            Value v = op.get(k);
            if (!ev::isUndefined(v)) {
                if (!ev::isBool(v)) {
                    ev::throwTypeError(std::string("bro.verify.verifyFrameGraph: opts.") + k + " must be a boolean");
                }
                dst = ev::toBool(v);
            }
        };
        auto reqImgOpt = [&](const char* k, const scene::vk::SceneVkImage*& dst) {
            Value v = op.get(k);
            if (!ev::isUndefined(v)) {
                if (!ev::isString(v) || ev::toUtf8(v).empty()) {
                    ev::throwTypeError(
                        std::string("bro.verify.verifyFrameGraph: opts.") + k + " must be a non-empty string");
                }
                dst = getOrCreateImage(ev::toUtf8(v));
            }
        };
        reqBool("msaa", cfg.msaa);
        reqBool("asyncComputeActive", cfg.asyncComputeActive);
        reqBool("emitSameLayoutBarriers", cfg.emitSameLayoutBarriers);
        reqImgOpt("hdr", cfg.hdr);
        reqImgOpt("hdrMsaa", cfg.hdrMsaa);
        reqImgOpt("depth", cfg.depth);
        reqImgOpt("depthMsaa", cfg.depthMsaa);

        auto readImgList = [&](const char* k, std::vector<const scene::vk::SceneVkImage*>& out) {
            Value v = op.get(k);
            if (ev::isUndefined(v)) return;
            if (!ev::isArray(v)) {
                ev::throwTypeError(
                    std::string("bro.verify.verifyFrameGraph: opts.") + k + " must be an Array of non-empty strings");
            }
            ev::Persistent p(v);
            const uint32_t n = readJsArrayLen(p.get());
            for (uint32_t i = 0; i < n; ++i) {
                Value el = ev::getElement(p.get(), i);
                if (!ev::isString(el) || ev::toUtf8(el).empty()) {
                    ev::throwTypeError(std::string("bro.verify.verifyFrameGraph: opts.") + k + "[" +
                                       std::to_string(i) + "] must be a non-empty string");
                }
                out.push_back(getOrCreateImage(ev::toUtf8(el)));
            }
        };
        readImgList("gbuffer", cfg.gbuffer);
        readImgList("gbufferMsaa", cfg.gbufferMsaa);

        if (Value v = op.get("externallyInitialized"); !ev::isUndefined(v)) {
            if (!ev::isArray(v)) {
                return ev::throwTypeError(
                    "bro.verify.verifyFrameGraph: opts.externallyInitialized must be an Array of non-empty strings");
            }
            ev::Persistent p(v);
            const uint32_t n = readJsArrayLen(p.get());
            for (uint32_t i = 0; i < n; ++i) {
                Value el = ev::getElement(p.get(), i);
                if (!ev::isString(el) || ev::toUtf8(el).empty()) {
                    return ev::throwTypeError(
                        "bro.verify.verifyFrameGraph: opts.externallyInitialized elements must be non-empty strings");
                }
                cfg.externallyInitialized.insert(getOrCreateImage(ev::toUtf8(el)));
            }
        }
        if (Value v = op.get("initialLayouts"); !ev::isUndefined(v)) {
            if (!isPlainJsObject(v)) {
                return ev::throwTypeError("bro.verify.verifyFrameGraph: opts.initialLayouts must be a plain object");
            }
            ev::Persistent p(v);
            for (const std::string& imgName : getSolveObjectKeys(p.get())) {
                if (imgName.empty()) {
                    return ev::throwTypeError(
                        "bro.verify.verifyFrameGraph: initialLayouts image names must be non-empty");
                }
                Value lv = ev::getProperty(p.get(), imgName);
                if (!ev::isString(lv)) {
                    return ev::throwTypeError(
                        "bro.verify.verifyFrameGraph: initialLayouts values must be layout strings");
                }
                VkImageLayout lay = VK_IMAGE_LAYOUT_UNDEFINED;
                if (!parseImageLayoutName(ev::toUtf8(lv), lay)) {
                    return ev::throwTypeError(
                        ("bro.verify.verifyFrameGraph: unknown image layout '" + ev::toUtf8(lv) + "'").c_str());
                }
                getOrCreateImage(imgName)->currentLayout = lay;
            }
        }
    }

    std::vector<scene::vk::FrameGraphPassPlan> plans;
    plans.reserve(numPasses);
    for (uint32_t i = 0; i < numPasses; ++i) {
        Value item = ev::getElement(passesArr.get(), i);
        const std::string pfx = "bro.verify.verifyFrameGraph passes[" + std::to_string(i) + "]";
        if (!isPlainJsObject(item)) {
            return ev::throwTypeError((pfx + " must be a plain object").c_str());
        }
        const ev::Options po(item, pfx, {"name", "uses", "hdr", "readsCompute", "consumesComputeOutput"});
        scene::vk::FrameGraphPassPlan plan;
        if (Value nv = po.get("name"); !ev::isUndefined(nv)) {
            if (!ev::isString(nv)) return ev::throwTypeError((pfx + ".name must be a string").c_str());
            plan.name = ev::toUtf8(nv);
        }
        if (plan.name.empty()) plan.name = "pass_" + std::to_string(i);
        if (Value rc = po.get("readsCompute"); !ev::isUndefined(rc)) {
            if (!ev::isBool(rc)) return ev::throwTypeError((pfx + ".readsCompute must be a boolean").c_str());
            if (ev::toBool(rc)) plan.io.readsCompute();
        }
        if (Value cc = po.get("consumesComputeOutput"); !ev::isUndefined(cc)) {
            if (!ev::isBool(cc)) return ev::throwTypeError((pfx + ".consumesComputeOutput must be a boolean").c_str());
            plan.consumesComputeOutput = ev::toBool(cc);
        }

        if (Value hv = po.get("hdr"); !ev::isUndefined(hv)) {
            if (ev::isBool(hv)) {
                if (ev::toBool(hv)) plan.io.hdr({});
            } else if (isPlainJsObject(hv)) {
                const ev::Options ho(hv, pfx + ".hdr", {"gbuffer", "readOnlyDepth"});
                scene::vk::HdrScope scope{};
                if (Value gb = ho.get("gbuffer"); !ev::isUndefined(gb)) {
                    if (!ev::isBool(gb)) return ev::throwTypeError((pfx + ".hdr.gbuffer must be a boolean").c_str());
                    scope.gbuffer = ev::toBool(gb);
                }
                if (Value rd = ho.get("readOnlyDepth"); !ev::isUndefined(rd)) {
                    if (!ev::isBool(rd)) {
                        return ev::throwTypeError((pfx + ".hdr.readOnlyDepth must be a boolean").c_str());
                    }
                    scope.readOnlyDepth = ev::toBool(rd);
                }
                plan.io.hdr(scope);
            } else {
                return ev::throwTypeError((pfx + ".hdr must be a boolean or plain object").c_str());
            }
        }

        if (Value uv = po.get("uses"); !ev::isUndefined(uv)) {
            if (!ev::isArray(uv)) return ev::throwTypeError((pfx + ".uses must be an Array").c_str());
            ev::Persistent ua(uv);
            const uint32_t un = readJsArrayLen(ua.get());
            for (uint32_t j = 0; j < un; ++j) {
                Value u = ev::getElement(ua.get(), j);
                const std::string upfx = pfx + ".uses[" + std::to_string(j) + "]";
                if (!isPlainJsObject(u)) return ev::throwTypeError((upfx + " must be a plain object").c_str());
                const ev::Options uo(u, upfx, {"image", "access"});
                Value iv = uo.get("image");
                Value av = uo.get("access");
                if (!ev::isString(iv) || ev::toUtf8(iv).empty()) {
                    return ev::throwTypeError((upfx + ": image must be a non-empty string").c_str());
                }
                if (!ev::isString(av)) {
                    return ev::throwTypeError((upfx + ": access must be a string").c_str());
                }
                scene::vk::ImageAccess acc = scene::vk::ImageAccess::Sampled;
                if (!parseImageAccessName(ev::toUtf8(av), acc)) {
                    return ev::throwTypeError((upfx + ": unknown access '" + ev::toUtf8(av) + "'").c_str());
                }
                scene::vk::SceneVkImage* img = getOrCreateImage(ev::toUtf8(iv));
                switch (acc) {
                    case scene::vk::ImageAccess::Sampled:     plan.io.sample(*img); break;
                    case scene::vk::ImageAccess::ColorTarget: plan.io.colorTarget(*img); break;
                    case scene::vk::ImageAccess::DepthTarget: plan.io.depthTarget(*img); break;
                    case scene::vk::ImageAccess::TransferSrc: plan.io.transferSrc(*img); break;
                    case scene::vk::ImageAccess::TransferDst: plan.io.transferDst(*img); break;
                    case scene::vk::ImageAccess::Storage:     plan.io.storage(*img); break;
                }
            }
        }
        plans.push_back(std::move(plan));
    }

    const scene::vk::FrameGraphVerifyResult res = scene::vk::verifySceneFrameGraphPlan(plans, cfg);

    ObjectBuilder o;
    o.set("ok", ev::fromBool(res.ok));
    o.set("passesVerified", ev::fromDouble(static_cast<double>(res.passesVerified)));
    o.set("layoutTransitions", ev::fromDouble(static_cast<double>(res.layoutTransitions)));
    o.set("sameLayoutBarriers", ev::fromDouble(static_cast<double>(res.sameLayoutBarriers)));
    o.set("scopeOpens", ev::fromDouble(static_cast<double>(res.scopeOpens)));
    o.set("scopeCloses", ev::fromDouble(static_cast<double>(res.scopeCloses)));
    o.set("elapsedMs", ev::fromDouble(util::currentTimeMs() - t0));
    {
        ev::Persistent hz(hostArrayOf(res.hazards.size(), [&](size_t i) -> Value {
            const auto& h = res.hazards[i];
            ObjectBuilder hb;
            ev::Persistent k(ev::fromUtf8(frameGraphHazardKindName(h.kind)));
            ev::Persistent pn(ev::fromUtf8(h.passName));
            ev::Persistent dt(ev::fromUtf8(h.detail));
            hb.set("kind", k.get());
            hb.set("passIndex", ev::fromDouble(static_cast<double>(h.passIndex)));
            hb.set("passName", pn.get());
            if (h.image) {
                auto it = imageToName.find(h.image);
                if (it != imageToName.end()) {
                    ev::Persistent im(ev::fromUtf8(it->second));
                    hb.set("image", im.get());
                }
            }
            hb.set("detail", dt.get());
            return hb.get();
        }));
        o.set("hazards", hz.get());
    }
    return o.get();
}

}  // namespace bro::bronze_host
