// native_scene_factories_fx.cpp — Shape, Sprite, Particles3D, and GaussianSplat factories.

#include "bronze_host/native_scene_factory_opts.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_shared_tensor.h"
#include "bronze_host/host_tensor_gpu_bridge.h"
#include "render/vulkan_compute.h"
#include "scene/nodes/particles3d_node.h"
#include "util/log.h"
#include <bromesh/io/splat_ply.h>
#include <brotensor/api.h>
#include <brotensor/tensor.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::scene_factory {
namespace {

bromath::Color particleColorFromValue(Value vIn) {
    const Rooted v(vIn);
    std::vector<float> arr;
    if (readSceneFloats(v, arr) && arr.size() >= 3) {
        return {arr[0], arr[1], arr[2], arr.size() >= 4 ? arr[3] : 1.0f};
    }
    if (ev::isString(v)) {
        const std::string s = ev::toUtf8(v);
        if (s.size() == 7 && s[0] == '#') {
            int r = std::stoi(s.substr(1, 2), nullptr, 16);
            int g = std::stoi(s.substr(3, 2), nullptr, 16);
            int b = std::stoi(s.substr(5, 2), nullptr, 16);
            return {bromath::csrgbToLinear(r / 255.0f), bromath::csrgbToLinear(g / 255.0f),
                    bromath::csrgbToLinear(b / 255.0f), 1.0f};
        }
    }
    return {1.0f, 1.0f, 1.0f, 1.0f};
}

Value createShape(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::undefined();
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    requireSceneOptions(opts, "createShape");
    auto* node = g->createShape();
    if (ev::isObject(opts)) {
        if (Value v = ev::getProperty(opts, "name"); ev::isString(v)) node->setName(ev::toUtf8(v));
        if (Value v = ev::getProperty(opts, "shape"); ev::isString(v)) {
            const std::string s = ev::toUtf8(v);
            using S = scene::ShapeNode::Shape;
            if (s == "rect") node->setShape(S::Rect);
            else if (s == "roundrect" || s == "roundRect") node->setShape(S::RoundRect);
            else if (s == "circle") node->setShape(S::Circle);
            else if (s == "ellipse") node->setShape(S::Ellipse);
            else if (s == "polygon") node->setShape(S::Polygon);
            else if (s == "line") node->setShape(S::Line);
        }
        if (hasProp(opts, "width") || hasProp(opts, "height")) node->setSize(optFloat(opts, "width", 0.0f), optFloat(opts, "height", 0.0f));
        if (Value v = ev::getProperty(opts, "radius"); ev::isNumber(v)) node->setRadius(static_cast<float>(ev::toDouble(v)));
        if (Value v = ev::getProperty(opts, "cornerRadius"); ev::isNumber(v)) node->setCornerRadius(static_cast<float>(ev::toDouble(v)));
        if (hasProp(opts, "radiusX") || hasProp(opts, "radiusY")) node->setRadii(optFloat(opts, "radiusX", 0.0f), optFloat(opts, "radiusY", 0.0f));
        if (Value v = ev::getProperty(opts, "fill"); ev::isString(v)) {
            float r = 1, gr = 1, b = 1, a = 1;
            if (parseHexOrCssColor(ev::toUtf8(v), r, gr, b, a)) node->setFillColor({r, gr, b, a});
        }
        if (Value v = ev::getProperty(opts, "stroke"); ev::isString(v)) {
            float r = 1, gr = 1, b = 1, a = 1;
            if (parseHexOrCssColor(ev::toUtf8(v), r, gr, b, a)) node->setStrokeColor({r, gr, b, a});
        }
        if (Value v = ev::getProperty(opts, "strokeWidth"); ev::isNumber(v)) {
            node->setStrokeWidth(static_cast<float>(ev::toDouble(v)));
            node->setHasStroke(true);
        }
        if (hasProp(opts, "anchorX") || hasProp(opts, "anchorY")) node->setAnchor(optFloat(opts, "anchorX", 0.5f), optFloat(opts, "anchorY", 0.5f));
        std::vector<float> pts;
        if (readSceneFloats(ev::getProperty(opts, "points"), pts)) node->setPoints(pts);
        std::vector<float> wa;
        if (readSceneFloats(ev::getProperty(opts, "worldAnchor"), wa) && wa.size() >= 3) node->setWorldAnchor({wa[0], wa[1], wa[2]});
        if (Value v = ev::getProperty(opts, "billboard"); ev::isString(v)) {
            std::string m = ev::toUtf8(v);
            node->setBillboardMode((m == "ylock" || m == "yLock") ? scene::SceneNode::BillboardMode::YLock
                                                                : scene::SceneNode::BillboardMode::Full);
        }
    }
    g->root()->addChild(node);
    applyNodeOpts(node, opts, g);
    return applySceneNodeExtras(wrapSceneNodeValue(node, g), opts);
}

Value createSprite(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::undefined();
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    requireSceneOptions(opts, "createSprite");
    auto* node = g->createSprite();
    if (ev::isObject(opts)) {
        if (Value shV = ev::getProperty(opts, "sheet"); ev::isObject(shV)) {
            const Rooted s(shV);
            auto intOr = [&](const char* k, int def) {
                Value v = ev::getProperty(s, k);
                return ev::isNumber(v) ? satCast<int>(ev::toDouble(v)) : def;
            };
            node->setSheetGrid(intOr("frameWidth", 0), intOr("frameHeight", 0), intOr("columns", 1), intOr("rows", 1));
            if (Value frV = ev::getProperty(s, "frames"); ev::isObject(frV)) {
                const Rooted frArr(frV);
                Value lenV = ev::getProperty(frArr, "length");
                if (ev::isNumber(lenV)) {
                    int32_t n = std::max(0, satCast<int32_t>(ev::toDouble(lenV)));
                    std::vector<scene::SpriteNode::Frame> frames;
                    frames.reserve(static_cast<size_t>(n));
                    for (int32_t i = 0; i < n; ++i) {
                        const Rooted f(ev::getElement(frArr, static_cast<uint32_t>(i)));
                        if (ev::isObject(f)) {
                            frames.push_back({optFloat(f, "x", 0.0f), optFloat(f, "y", 0.0f),
                                              optFloat(f, "w", 0.0f), optFloat(f, "h", 0.0f)});
                        }
                    }
                    node->setSheetFrames(std::move(frames));
                }
            }
        }
        if (Value animsV = ev::getProperty(opts, "animations"); ev::isObject(animsV)) {
            const Rooted anims(animsV);
            for (const std::string& key : objectKeys(anims)) {
                const Rooted specObj(ev::getProperty(anims, key));
                if (!ev::isObject(specObj)) continue;
                scene::SpriteNode::AnimationSpec spec;
                spec.fps = optFloat(specObj, "fps", 12.0f);
                Value loopV = ev::getProperty(specObj, "loop");
                spec.loop = ev::isBool(loopV) ? ev::toBool(loopV) : true;
                if (Value nextV = ev::getProperty(specObj, "next"); ev::isString(nextV)) spec.next = ev::toUtf8(nextV);
                std::vector<double> fNums;
                if (readSceneDoubles(ev::getProperty(specObj, "frames"), fNums)) {
                    for (double d : fNums) spec.frames.push_back(satCast<int>(d));
                }
                node->addAnimation(key, std::move(spec));
            }
        }
        if (Value v = ev::getProperty(opts, "name"); ev::isString(v)) node->setName(ev::toUtf8(v));
        if (Value v = ev::getProperty(opts, "src"); ev::isString(v)) node->setImagePath(readableAssetPath(ev::toUtf8(v)));
        if (hasProp(opts, "width") || hasProp(opts, "height")) node->setSize(optFloat(opts, "width", 0.0f), optFloat(opts, "height", 0.0f));
        if (Value v = ev::getProperty(opts, "opacity"); ev::isNumber(v)) node->setOpacity(static_cast<float>(ev::toDouble(v)));
        if (hasProp(opts, "anchorX") || hasProp(opts, "anchorY")) node->setAnchor(optFloat(opts, "anchorX", 0.5f), optFloat(opts, "anchorY", 0.5f));
        if (Value v = ev::getProperty(opts, "play"); ev::isString(v)) node->play(ev::toUtf8(v));
    }
    g->root()->addChild(node);
    applyNodeOpts(node, opts, g);
    return applySceneNodeExtras(wrapSceneNodeValue(node, g), opts);
}

Value createParticles3D(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::undefined();
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    requireSceneOptions(opts, "createParticles3D");
    auto* node = g->createParticles3D();
    if (ev::isObject(opts)) {
        if (Value v = ev::getProperty(opts, "name"); ev::isString(v)) node->setName(ev::toUtf8(v));
        if (Value v = ev::getProperty(opts, "seed"); ev::isNumber(v)) node->setSeed(static_cast<uint64_t>(ev::toDouble(v)));
        if (Value v = ev::getProperty(opts, "rate"); ev::isNumber(v)) node->setRate(static_cast<float>(ev::toDouble(v)));
        if (Value v = ev::getProperty(opts, "lifetime"); ev::isNumber(v)) {
            float lt = static_cast<float>(ev::toDouble(v));
            node->setLifetime(lt, lt);
        } else if (ev::isObject(v)) {
            const Rooted r(v);
            node->setLifetime(optFloat(r, "min", 0.5f), optFloat(r, "max", 1.0f));
        }
        if (Value v = ev::getProperty(opts, "size"); ev::isNumber(v)) {
            float s = static_cast<float>(ev::toDouble(v));
            node->setSize(s, s);
        } else if (ev::isObject(v)) {
            const Rooted r(v);
            node->setSize(optFloat(r, "start", 0.2f), optFloat(r, "end", 0.2f));
        }
        applyPosOpt(node, opts);
        if (Value v = ev::getProperty(opts, "maxParticles"); ev::isNumber(v)) node->setMaxParticles(satCast<int>(ev::toDouble(v)));
        Value texV = ev::getProperty(opts, "texture");
        if (ev::isString(texV)) {
            const std::string tex = ev::toUtf8(texV);
            requirePathAccess(tex, false);
            node->setTexturePath(tex);
        }
        if (Value v = ev::getProperty(opts, "softness"); ev::isNumber(v)) node->setSoftness(static_cast<float>(ev::toDouble(v)));
        if (Value v = ev::getProperty(opts, "duration"); ev::isNumber(v)) {
            Value lv = ev::getProperty(opts, "loop");
            node->setDuration(static_cast<float>(ev::toDouble(v)), ev::isBool(lv) && ev::toBool(lv));
        }
        if (Value v = ev::getProperty(opts, "blend"); ev::isString(v)) {
            node->setBlend(ev::toUtf8(v) == "additive" ? scene::Particles3DNode::Blend::Additive
                                                      : scene::Particles3DNode::Blend::Normal);
        }
        if (Value v = ev::getProperty(opts, "space"); ev::isString(v)) {
            node->setSpace(ev::toUtf8(v) == "local" ? scene::Particles3DNode::SimSpace::Local
                                                    : scene::Particles3DNode::SimSpace::World);
        }
        std::vector<float> vec;
        if (readSceneFloats(ev::getProperty(opts, "gravity"), vec) && vec.size() >= 3) node->setGravity({vec[0], vec[1], vec[2]});
        if (Value v = ev::getProperty(opts, "drag"); ev::isNumber(v)) node->setDrag(static_cast<float>(ev::toDouble(v)));
        if (Value v = ev::getProperty(opts, "velocity"); ev::isObject(v)) {
            const Rooted vel(v);
            node->setSpeed(optFloat(vel, "speed", 1.0f), optFloat(vel, "speedSpread", 0.0f));
            bromath::Vec3 dir{0, 1, 0};
            if (readSceneFloats(ev::getProperty(vel, "direction"), vec) && vec.size() >= 3) dir = {vec[0], vec[1], vec[2]};
            node->setDirection(dir, optFloat(vel, "spread", 0.0f));
        }
        if (Value v = ev::getProperty(opts, "rotation"); ev::isObject(v)) {
            const Rooted r(v);
            node->setRotation(optFloat(r, "start", 0.0f), optFloat(r, "spinSpeed", 0.0f), optFloat(r, "spinSpread", 0.0f));
        }
        if (Value v = ev::getProperty(opts, "shape"); ev::isObject(v)) {
            const Rooted sh(v);
            Value tv = ev::getProperty(sh, "type");
            std::string type = ev::isString(tv) ? ev::toUtf8(tv) : "point";
            if (type == "sphere") node->setShape(scene::Particles3DNode::EmitterShape::Sphere);
            else if (type == "hemisphere") node->setShape(scene::Particles3DNode::EmitterShape::Hemisphere);
            else if (type == "box") node->setShape(scene::Particles3DNode::EmitterShape::Box);
            else if (type == "cone") node->setShape(scene::Particles3DNode::EmitterShape::Cone);
            else node->setShape(scene::Particles3DNode::EmitterShape::Point);
            if (Value rv = ev::getProperty(sh, "radius"); ev::isNumber(rv)) {
                const float rad = static_cast<float>(ev::toDouble(rv));
                node->setShapeRadius(rad);
                // A box given a radius is a cube that far out on each axis.
                if (type == "box") node->setShapeExtents({rad, rad, rad});
            }
            // A box's own half-size on each axis (a flat slab of air over a floor, say).
            if (std::vector<float> he; readSceneFloats(ev::getProperty(sh, "halfExtents"), he) && he.size() >= 3)
                node->setShapeExtents({std::max(0.0f, he[0]), std::max(0.0f, he[1]), std::max(0.0f, he[2])});
        }
        if (Value v = ev::getProperty(opts, "color"); ev::isObject(v)) {
            const Rooted c(v);
            Value sv = ev::getProperty(c, "start");
            bromath::Color st = !ev::isUndefined(sv) ? particleColorFromValue(sv) : bromath::Color{1, 1, 1, 1};
            Value evV = ev::getProperty(c, "end");
            node->setColors(st, !ev::isUndefined(evV) ? particleColorFromValue(evV) : st);
        }
        if (Value v = ev::getProperty(opts, "burst"); ev::isNumber(v)) node->burst(satCast<int>(ev::toDouble(v)));
        Value ap = ev::getProperty(opts, "autoplay");
        if (!ev::isBool(ap) || ev::toBool(ap)) node->play();

        applyNodeOpts(node, opts, g);
        if (ev::isObject(texV)) withRgbaTexture(texV, [&](int w, int h, const uint8_t* p) { node->setTexturePixels(w, h, p); });
        if (Value fin = ev::getProperty(opts, "onFinished"); ev::isFunction(fin)) {
            auto fnRef = std::make_shared<ev::Persistent>(fin);
            node->setOnFinished([fnRef]() {
                if (fnRef && ev::isFunction(fnRef->get())) ev::call(fnRef->get(), ev::undefined(), {});
            });
        }
    }
    g->root()->addChild(node);
    return wrapSceneNodeValue(node, g);
}

Value createGaussianSplat(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g || !g->root()) return ev::undefined();
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    requireSceneOptions(opts, "createGaussianSplat");
    auto* node = g->createGaussianSplat();
    g->root()->addChild(node);

    auto loadPly = [&](const std::string& path) {
        requirePathAccess(path, false);
        auto cloud = bromesh::loadSplatPLY(path);
        if (!cloud.empty()) node->setCloud(std::move(cloud));
    };
    if (ev::isString(opts)) {
        loadPly(ev::toUtf8(opts));
    } else if (ev::isObject(opts)) {
        if (Value p = ev::getProperty(opts, "path"); ev::isString(p)) {
            std::string path = ev::toUtf8(p);
            if (!path.empty()) loadPly(path);
        }
        if (Value cV = ev::getProperty(opts, "cloud"); ev::isObject(cV)) {
            const Rooted c(cV);
            bromesh::GaussianSplatCloud cloud;
            readSceneFloats(ev::getProperty(c, "positions"), cloud.positions);
            readSceneFloats(ev::getProperty(c, "scales"), cloud.scales);
            readSceneFloats(ev::getProperty(c, "rotations"), cloud.rotations);
            readSceneFloats(ev::getProperty(c, "opacities"), cloud.opacities);
            readSceneFloats(ev::getProperty(c, "sh"), cloud.sh);
            Value degV = ev::getProperty(c, "shDegree");
            cloud.shDegree = std::clamp(ev::isNumber(degV) ? satCast<int32_t>(ev::toDouble(degV)) : 0, 0, 3);
            const size_t count = cloud.count();
            if (!cloud.empty() &&
                (cloud.positions.size() % 3 != 0 || cloud.scales.size() != count * 3 ||
                 cloud.rotations.size() != count * 4 || cloud.opacities.size() != count ||
                 cloud.sh.size() != count * static_cast<size_t>(cloud.shStride()))) {
                return ev::throwTypeError(
                    "setCloud: positions (N*3), scales (N*3), rotations (N*4), "
                    "opacities (N) and sh (N*(shDegree+1)^2*3) must all describe the same N splats");
            }
            node->setCloud(std::move(cloud));
        }
        if (Value bV = ev::getProperty(opts, "buffer"); ev::isObject(bV)) {
            const Rooted bufRoot(bV);
            std::shared_ptr<render::ComputeBuffer> cb = computeBufferOf(bufRoot);
            size_t inferredCount = 0;
            if (!cb) {
                brotensor::Tensor* t = brotensor::api::getTensorFromHandle(bufRoot);
                if (!t) {
                    if (auto innerCb = computeBufferOf(ev::getProperty(bufRoot, "buffer"))) {
                        cb = std::move(innerCb);
                        if (auto* st = brotensor::api::getTensorFromHandle(ev::getProperty(bufRoot, "tensor"))) {
                            if (st->cols == 16 && st->rows > 0) inferredCount = static_cast<size_t>(st->rows);
                        }
                    } else {
                        t = brotensor::api::getTensorFromHandle(ev::getProperty(bufRoot, "tensor"));
                    }
                }
                if (!cb && t && t->cols == 16 && t->rows > 0 && t->dtype == brotensor::Dtype::FP32) {
                    inferredCount = static_cast<size_t>(t->rows);
                    cb = lookupSharedComputeBufferForTensor(*t);
                    if (!cb) {
                        auto* comp = engineCompute();
                        auto* vkCtx = engineVulkanContext();
                        std::string err;
                        const size_t nbytes = static_cast<size_t>(t->rows) * 16u * sizeof(float);
                        if (comp && vkCtx) {
                            cb = comp->createBuffer(nbytes, &err);
                            if (cb) {
                                comp->flush();
                                if (!copyTensorToComputeBuffer(vkCtx, *t, *cb, 0, nbytes, &err)) cb.reset();
                            }
                        }
                    }
                }
            }
            if (!cb) {
                return ev::throwTypeError(
                    "createGaussianSplat: buffer must be a KernelBuffer, SharedBuffer, or (N, 16) FP32 GpuTensor");
            }
            size_t count = inferredCount;
            if (Value cntV = ev::getProperty(opts, "count"); ev::isNumber(cntV)) {
                count = static_cast<size_t>(std::max(0.0, ev::toDouble(cntV)));
            } else if (count == 0) {
                count = static_cast<size_t>(cb->size() / (16u * sizeof(float)));
            }
            if (count > 0 && cb->size() < static_cast<VkDeviceSize>(count) * 16u * sizeof(float)) {
                return ev::throwRangeError("createGaussianSplat: buffer too small for count * 16 floats");
            }
            std::optional<bromath::AABB3> bounds;
            float maxSigma = 1.0f;
            if (Value bndV = ev::getProperty(opts, "bounds"); ev::isObject(bndV)) {
                const Rooted bndRoot(bndV);
                std::vector<float> lo, hi;
                if (readSceneFloats(ev::getProperty(bndRoot, "min"), lo) && lo.size() >= 3 &&
                    readSceneFloats(ev::getProperty(bndRoot, "max"), hi) && hi.size() >= 3) {
                    bounds = bromath::AABB3{{lo[0], lo[1], lo[2]}, {hi[0], hi[1], hi[2]}};
                }
                if (Value msV = ev::getProperty(bndRoot, "maxSigma"); ev::isNumber(msV) && ev::toDouble(msV) > 0.0) {
                    maxSigma = static_cast<float>(ev::toDouble(msV));
                }
            }
            node->setExternalSplatBuffer(std::move(cb), count, bounds, maxSigma);
        }
        setSplatOpaque(*node, ev::getProperty(opts, "opaque"));
        applyNodeOpts(node, opts, g);
    }
    return wrapSceneNodeValue(node, g);
}


} // namespace

void installSceneFxFactoryMethods(ev::ClassBinding<HostSceneGraphCell>& sg) {
    sg.rawMethod("createShape", 1, createShape)
      .rawMethod("createSprite", 1, createSprite)
      .rawMethod("createParticles3D", 1, createParticles3D)
      .rawMethod("createGaussianSplat", 1, createGaussianSplat);
}

} // namespace bro::bronze_host::scene_factory
