// native_scene_camera.cpp — Camera setup, math, view/projection matrices,
// and CameraNode property bindings onto SceneGraph and SceneNode.

#include "bronze_host/native_scene_internal.h"

#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace bro::bronze_host {
namespace {

constexpr double kDegToRad = 3.141592653589793 / 180.0;

bool isOrthoMode(std::string_view m) {
    return m == "orthographic" || m == "ortho";
}

Value makeMat4Array(const bromath::Mat4& m) {
    ev::ArrayBuilder ab;
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            ab.push(ev::fromDouble(m.at(row, col)));
        }
    }
    return ab.get();
}

Value sgSetCamera(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::undefined();

    float fov = static_cast<float>(60.0 * kDegToRad);
    float nearP = 0.1f;
    float farP = 1000.0f;
    bromath::Vec3 eye{0.0f, 5.0f, -10.0f};
    bromath::Vec3 target{0.0f, 0.0f, 0.0f};
    double eyeD[3] = {0.0, 5.0, -10.0};
    double targetD[3] = {0.0, 0.0, 0.0};
    bool hasEye = false;
    bool hasTarget = false;
    bromath::Vec3 up{0.0f, 1.0f, 0.0f};
    float aspect = 0.0f;
    bool hasQuat = false;
    bromath::Quat quat{0.0f, 0.0f, 0.0f, 1.0f};
    bool ortho = false;
    float size = 10.0f;

    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        auto readFlt = [&](const char* key, float& dst) -> bool {
            Value v = ev::getProperty(opts.get(), key);
            if (ev::isUndefined(v)) return false;
            dst = static_cast<float>(ev::toDouble(v));
            return true;
        };
        auto readVec3 = [&](const char* key, const char* altKey, bromath::Vec3& dst, double* dstD = nullptr) -> bool {
            Value v = ev::getProperty(opts.get(), key);
            if (ev::isUndefined(v) && altKey) v = ev::getProperty(opts.get(), altKey);
            std::vector<double> tmp;
            if (!readSceneDoubles(v, tmp) || tmp.size() < 3) return false;
            dst = {static_cast<float>(tmp[0]), static_cast<float>(tmp[1]), static_cast<float>(tmp[2])};
            if (dstD) { dstD[0] = tmp[0]; dstD[1] = tmp[1]; dstD[2] = tmp[2]; }
            return true;
        };

        Value originV = ev::getProperty(opts.get(), "origin");
        std::vector<double> originVec;
        if (readSceneDoubles(originV, originVec) && originVec.size() >= 3) {
            if (auto* gCur = unwrapSceneGraph(selfP.get())) {
                gCur->setCameraOrigin({originVec[0], originVec[1], originVec[2]});
            }
        }

        float fovDeg = 60.0f;
        if (readFlt("fov", fovDeg)) fov = static_cast<float>(static_cast<double>(fovDeg) * kDegToRad);
        readFlt("near", nearP);
        readFlt("far", farP);
        hasEye = readVec3("eye", "position", eye, eyeD);
        hasTarget = readVec3("target", "lookAt", target, targetD);
        readVec3("up", nullptr, up);
        readFlt("aspect", aspect);

        std::vector<double> qVec;
        if (readSceneDoubles(ev::getProperty(opts.get(), "quaternion"), qVec) && qVec.size() >= 4) {
            quat = bromath::Quat(static_cast<float>(qVec[0]), static_cast<float>(qVec[1]),
                                 static_cast<float>(qVec[2]), static_cast<float>(qVec[3]));
            hasQuat = true;
        }

        Value modeV = ev::getProperty(opts.get(), "mode");
        if (!ev::isUndefined(modeV)) ortho = isOrthoMode(ev::toUtf8(modeV));
        readFlt("size", size);
    }

    g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::undefined();

    const bool aspectFollowsCanvas = aspect <= 0.0f;
    if (aspectFollowsCanvas) {
        int cw = g->canvasWidth(), ch = g->canvasHeight();
        aspect = (cw > 0 && ch > 0) ? static_cast<float>(cw) / static_cast<float>(ch) : (4.0f / 3.0f);
    }
    g->setCameraAspectFollowsCanvas(aspectFollowsCanvas);

    if (hasQuat) {
        g->setCameraQuat(fov, aspect, nearP, farP, eye, bromath::qnorm(quat));
    } else if (ortho) {
        const float halfW = size * aspect * 0.5f;
        const float halfH = size * 0.5f;
        g->setCameraOrtho(-halfW, halfW, -halfH, halfH, nearP, farP, eye, target, up);
    } else {
        g->setCamera(fov, aspect, nearP, farP, eye, target, up);
    }
    // Aimed by the f64 direction itself: far from the origin, an f32 target
    // less an f32 eye (or an eye plus a direction) has lost the direction's
    // low bits, and the view turns with the rounding.
    if (!hasQuat && (hasEye || hasTarget)) {
        const double dx = targetD[0] - eyeD[0];
        const double dy = targetD[1] - eyeD[1];
        const double dz = targetD[2] - eyeD[2];
        const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (len > 1e-12) {
            g->aimCamera({static_cast<float>(dx / len), static_cast<float>(dy / len), static_cast<float>(dz / len)}, up);
        }
    }
    return ev::undefined();
}

Value sgCreateCamera(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || !g->root()) return ev::null();

    auto* cam = g->createCamera();
    g->root()->addChild(cam);

    bool setActive = false;
    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        Value fovV = ev::getProperty(opts.get(), "fov");
        if (!ev::isUndefined(fovV)) cam->setFovY(static_cast<float>(ev::toDouble(fovV) * kDegToRad));

        Value nearV = ev::getProperty(opts.get(), "near");
        if (!ev::isUndefined(nearV)) cam->setNearZ(static_cast<float>(ev::toDouble(nearV)));

        Value farV = ev::getProperty(opts.get(), "far");
        if (!ev::isUndefined(farV)) cam->setFarZ(static_cast<float>(ev::toDouble(farV)));

        Value aspectV = ev::getProperty(opts.get(), "aspect");
        if (!ev::isUndefined(aspectV)) cam->setAspect(static_cast<float>(ev::toDouble(aspectV)));

        Value sizeV = ev::getProperty(opts.get(), "size");
        if (ev::isUndefined(sizeV)) sizeV = ev::getProperty(opts.get(), "orthoHeight");
        if (!ev::isUndefined(sizeV)) cam->setOrthoHeight(static_cast<float>(ev::toDouble(sizeV)));

        Value modeV = ev::getProperty(opts.get(), "mode");
        if (ev::isUndefined(modeV)) modeV = ev::getProperty(opts.get(), "projection");
        if (!ev::isUndefined(modeV)) cam->setPerspective(!isOrthoMode(ev::toUtf8(modeV)));

        std::vector<double> origVec;
        if (readSceneDoubles(ev::getProperty(opts.get(), "origin"), origVec) && origVec.size() >= 3 &&
            std::isfinite(origVec[0]) && std::isfinite(origVec[1]) && std::isfinite(origVec[2])) {
            cam->setOrigin(origVec[0], origVec[1], origVec[2]);
            cam->rebaseOrigin(g->cameraOrigin());
        }

        Value eyeV = ev::getProperty(opts.get(), "eye");
        if (ev::isUndefined(eyeV)) eyeV = ev::getProperty(opts.get(), "position");
        std::vector<double> eyeVec;
        if (readSceneDoubles(eyeV, eyeVec) && eyeVec.size() >= 3) {
            cam->setPosition(static_cast<float>(eyeVec[0]), static_cast<float>(eyeVec[1]),
                             static_cast<float>(eyeVec[2]));
        }

        std::vector<double> qVec;
        if (readSceneDoubles(ev::getProperty(opts.get(), "quaternion"), qVec) && qVec.size() >= 4) {
            bromath::Quat q(static_cast<float>(qVec[0]), static_cast<float>(qVec[1]),
                            static_cast<float>(qVec[2]), static_cast<float>(qVec[3]));
            cam->setRotation(bromath::qnorm(q));
        } else {
            Value tgtV = ev::getProperty(opts.get(), "target");
            if (ev::isUndefined(tgtV)) tgtV = ev::getProperty(opts.get(), "lookAt");
            std::vector<double> tgtVec;
            if (readSceneDoubles(tgtV, tgtVec) && tgtVec.size() >= 3) {
                bromath::Vec3 tgt{static_cast<float>(tgtVec[0]), static_cast<float>(tgtVec[1]),
                                  static_cast<float>(tgtVec[2])};
                bromath::Vec3 up{0.0f, 1.0f, 0.0f};
                std::vector<double> upVec;
                if (readSceneDoubles(ev::getProperty(opts.get(), "up"), upVec) && upVec.size() >= 3) {
                    up = {static_cast<float>(upVec[0]), static_cast<float>(upVec[1]),
                          static_cast<float>(upVec[2])};
                }
                cam->lookAt(tgt, up);
            }
        }

        Value nameV = ev::getProperty(opts.get(), "name");
        if (!ev::isUndefined(nameV)) cam->setName(ev::toUtf8(nameV));

        Value activeV = ev::getProperty(opts.get(), "active");
        setActive = !ev::isUndefined(activeV) && ev::toBool(activeV);
    }

    g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::null();
    if (setActive) g->setActiveCamera(cam);
    return wrapSceneNodeValue(cam, g);
}

scene::CameraNode* cameraNodeOf(Value self) {
    auto* n = unwrapSceneNode(self);
    return (n && n->type() == scene::SceneNode::Type::Camera) ? static_cast<scene::CameraNode*>(n) : nullptr;
}

}  // namespace

void installSceneCameraMethods(ev::ClassBinding<HostSceneGraphCell>& sg,
                               ev::ClassBinding<HostSceneNodeCell>& sn) {
    sg.rawProp("cameraX",
        [](Value self, std::span<const Value>) -> Value {
            auto* g = unwrapSceneGraph(self);
            return ev::fromDouble(g ? g->cameraX() : 0.0);
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::undefined();
            const ev::Persistent selfP(self);
            double v = ev::toDouble(a[0]);
            if (std::isfinite(v)) {
                if (auto* g = unwrapSceneGraph(selfP.get())) {
                    g->setCameraPosition(static_cast<float>(v), g->cameraY());
                }
            }
            return ev::undefined();
        });

    sg.rawProp("cameraY",
        [](Value self, std::span<const Value>) -> Value {
            auto* g = unwrapSceneGraph(self);
            return ev::fromDouble(g ? g->cameraY() : 0.0);
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::undefined();
            const ev::Persistent selfP(self);
            double v = ev::toDouble(a[0]);
            if (std::isfinite(v)) {
                if (auto* g = unwrapSceneGraph(selfP.get())) {
                    g->setCameraPosition(g->cameraX(), static_cast<float>(v));
                }
            }
            return ev::undefined();
        });

    sg.rawProp("cameraZoom",
        [](Value self, std::span<const Value>) -> Value {
            auto* g = unwrapSceneGraph(self);
            return ev::fromDouble(g ? g->cameraZoom() : 1.0);
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::undefined();
            const ev::Persistent selfP(self);
            double v = ev::toDouble(a[0]);
            if (std::isfinite(v) && v > 0.0) {
                if (auto* g = unwrapSceneGraph(selfP.get())) {
                    g->setCameraZoom(static_cast<float>(v));
                }
            }
            return ev::undefined();
        });

    sg.rawProp("activeCamera",
        [](Value self, std::span<const Value>) -> Value {
            auto* g = unwrapSceneGraph(self);
            if (!g) return ev::null();
            auto* cam = g->activeCamera();
            return cam ? wrapSceneNodeValue(cam, g) : ev::null();
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* g = unwrapSceneGraph(self);
            if (!g) return ev::undefined();
            if (a.empty() || ev::isNull(a[0]) || ev::isUndefined(a[0])) {
                g->setActiveCamera(nullptr);
                return ev::undefined();
            }
            auto* cam = cameraNodeOf(a[0]);
            if (cam) g->setActiveCamera(cam);
            return ev::undefined();
        });

    sg.rawProp("viewMatrix", [](Value self, std::span<const Value>) -> Value {
        auto* g = unwrapSceneGraph(self);
        return (g && g->root()) ? makeMat4Array(g->viewMatrix()) : ev::null();
    });

    sg.rawProp("projectionMatrix", [](Value self, std::span<const Value>) -> Value {
        auto* g = unwrapSceneGraph(self);
        return (g && g->root()) ? makeMat4Array(g->projectionMatrix()) : ev::null();
    });

    sg.rawProp("cameraEye", [](Value self, std::span<const Value>) -> Value {
        auto* g = unwrapSceneGraph(self);
        if (!g || !g->root()) return ev::null();
        const auto& e = g->cameraEye();
        return makeSceneNumArray({e.x, e.y, e.z});
    });

    sg.rawProp("cameraOrigin",
        [](Value self, std::span<const Value>) -> Value {
            auto* g = unwrapSceneGraph(self);
            if (!g || !g->root()) return ev::null();
            const auto& o = g->cameraOrigin();
            return makeSceneNumArray({o[0], o[1], o[2]});
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::undefined();
            const ev::Persistent selfP(self);
            std::vector<double> v;
            if (readSceneDoubles(a[0], v) && v.size() >= 3 &&
                std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2])) {
                if (auto* g = unwrapSceneGraph(selfP.get())) {
                    g->setCameraOrigin({v[0], v[1], v[2]});
                }
            }
            return ev::undefined();
        });

    sg.rawMethod("setCamera", 1, sgSetCamera);
    sg.rawMethod("createCamera", 1, sgCreateCamera);
    sg.rawMethod("setActiveCamera", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) {
            return ev::throwTypeError("bro.scene.SceneGraph.prototype.setActiveCamera: camera is required");
        }
        auto* g = unwrapSceneGraph(self);
        if (!g) return ev::undefined();
        if (ev::isNull(a[0])) {
            g->setActiveCamera(nullptr);
            return ev::undefined();
        }
        g->setActiveCamera(cameraNodeOf(a[0]));
        return ev::undefined();
    });

    // CameraNode properties on SceneNode.prototype (undefined / no-op off Camera nodes).
    sn.rawProp("fov",
        [](Value self, std::span<const Value>) -> Value {
            auto* c = cameraNodeOf(self);
            return c ? ev::fromDouble(c->fovDegrees()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::undefined();
            const ev::Persistent selfP(self);
            double v = ev::toDouble(a[0]);
            if (auto* c = cameraNodeOf(selfP.get())) c->setFovDegrees(static_cast<float>(v));
            return ev::undefined();
        });

    sn.rawProp("near",
        [](Value self, std::span<const Value>) -> Value {
            auto* c = cameraNodeOf(self);
            return c ? ev::fromDouble(c->nearZ()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::undefined();
            const ev::Persistent selfP(self);
            double v = ev::toDouble(a[0]);
            if (auto* c = cameraNodeOf(selfP.get())) c->setNearZ(static_cast<float>(v));
            return ev::undefined();
        });

    sn.rawProp("far",
        [](Value self, std::span<const Value>) -> Value {
            auto* c = cameraNodeOf(self);
            return c ? ev::fromDouble(c->farZ()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::undefined();
            const ev::Persistent selfP(self);
            double v = ev::toDouble(a[0]);
            if (auto* c = cameraNodeOf(selfP.get())) c->setFarZ(static_cast<float>(v));
            return ev::undefined();
        });

    sn.rawProp("projection",
        [](Value self, std::span<const Value>) -> Value {
            auto* c = cameraNodeOf(self);
            return c ? ev::fromUtf8(c->perspective() ? "perspective" : "orthographic") : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            const ev::Persistent selfP(self);
            std::string mode = a.empty() ? "perspective" : ev::toUtf8(a[0]);
            if (auto* c = cameraNodeOf(selfP.get())) c->setPerspective(mode == "perspective");
            return ev::undefined();
        });

    sn.rawProp("aspect",
        [](Value self, std::span<const Value>) -> Value {
            auto* c = cameraNodeOf(self);
            return c ? ev::fromDouble(c->aspect()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::undefined();
            const ev::Persistent selfP(self);
            double v = ev::toDouble(a[0]);
            if (auto* c = cameraNodeOf(selfP.get())) c->setAspect(static_cast<float>(v));
            return ev::undefined();
        });

    auto orthoGet = [](Value self, std::span<const Value>) -> Value {
        auto* c = cameraNodeOf(self);
        return c ? ev::fromDouble(c->orthoHeight()) : ev::undefined();
    };
    auto orthoSet = [](Value self, std::span<const Value> a) -> Value {
        if (a.empty()) return ev::undefined();
        const ev::Persistent selfP(self);
        double v = ev::toDouble(a[0]);
        if (auto* c = cameraNodeOf(selfP.get())) c->setOrthoHeight(static_cast<float>(v));
        return ev::undefined();
    };
    sn.rawProp("orthoHeight", orthoGet, orthoSet);
    sn.rawProp("size", orthoGet, orthoSet);
}

}  // namespace bro::bronze_host
