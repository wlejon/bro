// native_scene_nodes.cpp — Core SceneNode properties, hierarchy, transforms,
// material flags, LOD, visibility range, and instancing.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_values.h"

#include <bromesh/api.h>
#include <bromesh/manipulation/normals.h>
#include <bromesh/mesh_data.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace bro::bronze_host {
namespace {

constexpr float kDeg2Rad = 0.017453292519943295f;

bool isMeshLike(const scene::SceneNode* n) {
    return n && (n->type() == scene::SceneNode::Type::Mesh ||
                 n->type() == scene::SceneNode::Type::InstancedMesh);
}

const char* nodeTypeName(scene::SceneNode::Type type) {
    switch (type) {
        case scene::SceneNode::Type::Mesh: return "mesh";
        case scene::SceneNode::Type::InstancedMesh: return "instancedMesh";
        case scene::SceneNode::Type::Light: return "light";
        case scene::SceneNode::Type::Camera: return "camera";
        case scene::SceneNode::Type::Shape: return "shape";
        case scene::SceneNode::Type::Sprite: return "sprite";
        case scene::SceneNode::Type::Html: return "html";
        case scene::SceneNode::Type::Particles: return "particles";
        case scene::SceneNode::Type::Particles3D: return "particles3d";
        case scene::SceneNode::Type::GaussianSplat: return "gaussianSplat";
        case scene::SceneNode::Type::Decal: return "decal";
        case scene::SceneNode::Type::ReflectionProbe: return "reflectionProbe";
        case scene::SceneNode::Type::InteriorVolume: return "interiorVolume";
        case scene::SceneNode::Type::VoxelWorld: return "voxelWorld";
        default: return "node";
    }
}

const char* nodeTypeName(scene::SceneNode* n) {
    if (!n) return nullptr;
    if (n->type() == scene::SceneNode::Type::Mesh && static_cast<scene::MeshNode*>(n)->asSkinnedMesh()) return "skinnedMesh";
    return nodeTypeName(n->type());
}

template <auto GetMesh, auto SetMesh, auto GetInst, auto SetInst>
void bindMeshBoolProp(ev::ClassBinding<HostSceneNodeCell>& sn, const char* name) {
    sn.prop<&HostSceneNodeCell::getMeshBoolProp<GetMesh, GetInst>,
            &HostSceneNodeCell::setMeshBoolProp<SetMesh, SetInst>>(name);
}

// Stack-only reader for small numeric arrays/typed-arrays (e.g. mat4 / rgba) to avoid heap churn.
bool readFixedFloats(Value v, float* out, size_t maxCount, size_t& outCount) {
    outCount = 0;
    if (auto ta = ev::typedArrayInfo(v); ta.data) {
        size_t n = std::min<size_t>(ta.elementCount, maxCount);
        if (ta.elementKind == ev::elements::Float32) {
            std::memcpy(out, ta.data, n * sizeof(float));
        } else if (ta.elementKind == ev::elements::Float64) {
            const auto* p = reinterpret_cast<const double*>(ta.data);
            for (size_t i = 0; i < n; ++i) out[i] = static_cast<float>(p[i]);
        } else if (ta.elementKind == ev::elements::Int32) {
            const auto* p = reinterpret_cast<const int32_t*>(ta.data);
            for (size_t i = 0; i < n; ++i) out[i] = static_cast<float>(p[i]);
        } else if (ta.elementKind == ev::elements::Uint32) {
            const auto* p = reinterpret_cast<const uint32_t*>(ta.data);
            for (size_t i = 0; i < n; ++i) out[i] = static_cast<float>(p[i]);
        } else if (ta.elementKind == ev::elements::Uint8 || ta.elementKind == ev::elements::Uint8Clamped) {
            for (size_t i = 0; i < n; ++i) out[i] = static_cast<float>(ta.data[i]);
        } else {
            for (size_t i = 0; i < n; ++i) out[i] = 0.0f;
        }
        outCount = n;
        return true;
    }
    if (!ev::isObject(v)) return false;
    const ev::Persistent arr(v);
    Value lenV = ev::getProperty(arr.get(), "length");
    if (!ev::isNumber(lenV)) return false;
    size_t n = std::min(static_cast<size_t>(std::max(0, satCast<int32_t>(ev::toDouble(lenV)))), maxCount);
    for (size_t i = 0; i < n; ++i) {
        Value el = ev::getElement(arr.get(), static_cast<uint32_t>(i));
        out[i] = ev::isNumber(el) ? static_cast<float>(ev::toDouble(el)) : 0.0f;
    }
    outCount = n;
    return true;
}

template <auto GetMesh, auto SetMesh, auto GetInst, auto SetInst>
void bindMeshFloatProp(ev::ClassBinding<HostSceneNodeCell>& sn, const char* name) {
    sn.rawProp(name,
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!isMeshLike(n)) return ev::undefined();
            if (n->type() == scene::SceneNode::Type::Mesh)
                return ev::fromDouble(static_cast<double>((static_cast<scene::MeshNode*>(n)->*GetMesh)()));
            return ev::fromDouble(static_cast<double>((static_cast<scene::InstancedMeshNode*>(n)->*GetInst)()));
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!isMeshLike(n)) return ev::undefined();
            float v = static_cast<float>(args.empty() ? std::numeric_limits<double>::quiet_NaN() : ev::toDouble(args[0]));
            if (n->type() == scene::SceneNode::Type::Mesh)
                (static_cast<scene::MeshNode*>(n)->*SetMesh)(v);
            else
                (static_cast<scene::InstancedMeshNode*>(n)->*SetInst)(v);
            return ev::undefined();
        });
}

enum class VecPropKind { Pos, Rot, Scale };

double readAxis(scene::SceneNode* n, VecPropKind kind, int axis) {
    if (!n) return kind == VecPropKind::Scale ? 1.0 : 0.0;
    const auto& v = kind == VecPropKind::Pos ? n->position()
                    : (kind == VecPropKind::Rot ? n->rotationEuler() : n->scale());
    return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
}

void writeAxis(scene::SceneNode* n, VecPropKind kind, int axis, double val) {
    if (!n || !std::isfinite(val)) return;
    float f = static_cast<float>(val);
    if (kind == VecPropKind::Pos) {
        auto p = n->position();
        if (axis == 0) p.x = f; else if (axis == 1) p.y = f; else p.z = f;
        n->setPosition(p);
    } else if (kind == VecPropKind::Rot) {
        auto e = n->rotationEuler();
        n->setRotationEuler(axis == 0 ? f : e.x, axis == 1 ? f : e.y, axis == 2 ? f : e.z);
    } else {
        auto s = n->scale();
        if (axis == 0) s.x = f; else if (axis == 1) s.y = f; else s.z = f;
        n->setScale(s);
    }
}

Value setQuatOrEuler(scene::SceneNode* n, std::span<const Value> args) {
    if (!n || args.empty()) return ev::undefined();
    std::vector<double> v;
    readSceneDoubles(args[0], v);
    if (v.size() >= 4 && std::isfinite(v[0]) && std::isfinite(v[1]) &&
        std::isfinite(v[2]) && std::isfinite(v[3])) {
        n->setRotation(bromath::Quat(static_cast<float>(v[0]), static_cast<float>(v[1]),
                                     static_cast<float>(v[2]), static_cast<float>(v[3])));
    } else if (v.size() == 3 && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2])) {
        n->setRotationEuler(static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2]));
    } else {
        return ev::throwTypeError("a rotation is a quaternion [x, y, z, w] or angles [x, y, z], of finite numbers");
    }
    return ev::undefined();
}

Value makeVec3Obj(double x, double y, double z) {
    ev::ObjectBuilder b;
    b.set("x", ev::fromDouble(x));
    b.set("y", ev::fromDouble(y));
    b.set("z", ev::fromDouble(z));
    return b.get();
}

void requireFinite(std::initializer_list<double> v, const char* fn) {
    for (double x : v)
        if (!std::isfinite(x)) ev::throwTypeError(std::string(fn) + ": expected finite numbers, one argument for each axis");
}

Value nodeSetPosition(Value self, std::span<const Value> args) {
    if (args.size() < 3 || ev::isUndefined(args[0]) || ev::isUndefined(args[1]) || ev::isUndefined(args[2]))
        return ev::throwTypeError("x, y, z are required");
    double x = ev::toDouble(args[0]), y = ev::toDouble(args[1]), z = ev::toDouble(args[2]);
    requireFinite({x, y, z}, "setPosition");
    if (auto* n = unwrapSceneNode(self)) n->setPosition(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
    return self;
}

Value nodeSetRotation(Value self, std::span<const Value> args) {
    if (args.size() < 3 || ev::isUndefined(args[0]) || ev::isUndefined(args[1]) || ev::isUndefined(args[2]))
        return ev::throwTypeError("x, y, z are required");
    double x = ev::toDouble(args[0]), y = ev::toDouble(args[1]), z = ev::toDouble(args[2]);
    bool wGiven = args.size() >= 4 && !ev::isUndefined(args[3]);
    double w = wGiven ? ev::toDouble(args[3]) : 0.0;
    requireFinite({x, y, z, w}, "setRotation");
    if (auto* n = unwrapSceneNode(self)) {
        if (wGiven) n->setRotation(bromath::Quat(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), static_cast<float>(w)));
        else n->setRotationEuler(static_cast<float>(x) * kDeg2Rad, static_cast<float>(y) * kDeg2Rad, static_cast<float>(z) * kDeg2Rad);
    }
    return self;
}

Value nodeSetScale(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) return ev::throwTypeError("x is required");
    double x = ev::toDouble(args[0]);
    double y = (args.size() >= 2 && !ev::isUndefined(args[1])) ? ev::toDouble(args[1]) : x;
    double z = (args.size() >= 3 && !ev::isUndefined(args[2])) ? ev::toDouble(args[2]) : x;
    requireFinite({x, y, z}, "setScale");
    if (auto* n = unwrapSceneNode(self)) n->setScale(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
    return self;
}

Value nodeLookAt(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        return ev::throwTypeError("target is required");
    }
    const bool numbers = ev::isNumber(args[0]) && args.size() >= 3;
    const size_t upAt = numbers ? 3 : 1;
    bromath::Vec3 target;
    if (numbers) {
        const double x = ev::toDouble(args[0]), y = ev::toDouble(args[1]), z = ev::toDouble(args[2]);
        requireFinite({x, y, z}, "lookAt");
        target = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
    } else {
        target = requireVec3(args[0], "lookAt", "target");
    }
    bromath::Vec3 up{0.0f, 1.0f, 0.0f};
    if (args.size() > upAt && !ev::isUndefined(args[upAt])) up = requireVec3(args[upAt], "lookAt", "up");
    if (auto* n = unwrapSceneNode(self)) n->lookAt(target, up);
    return self;
}

Value nodeLocalToWorld(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    if (!n) return makeVec3Obj(0, 0, 0);
    double px = args.empty() ? std::numeric_limits<double>::quiet_NaN() : ev::toDouble(args[0]);
    double py = args.size() < 2 ? std::numeric_limits<double>::quiet_NaN() : ev::toDouble(args[1]);
    double pz = (args.size() >= 3 && !ev::isUndefined(args[2])) ? ev::toDouble(args[2]) : 0.0;
    const auto& m = n->worldMatrix();
    return makeVec3Obj(m.at(0, 0) * px + m.at(0, 1) * py + m.at(0, 2) * pz + m.at(0, 3),
                       m.at(1, 0) * px + m.at(1, 1) * py + m.at(1, 2) * pz + m.at(1, 3),
                       m.at(2, 0) * px + m.at(2, 1) * py + m.at(2, 2) * pz + m.at(2, 3));
}

Value nodeWorldToLocal(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    if (!n) return makeVec3Obj(0, 0, 0);
    double px = args.empty() ? std::numeric_limits<double>::quiet_NaN() : ev::toDouble(args[0]);
    double py = args.size() < 2 ? std::numeric_limits<double>::quiet_NaN() : ev::toDouble(args[1]);
    double pz = (args.size() >= 3 && !ev::isUndefined(args[2])) ? ev::toDouble(args[2]) : 0.0;
    const auto& m = n->worldMatrix();
    const double m00 = m.at(0, 0), m01 = m.at(0, 1), m02 = m.at(0, 2), m03 = m.at(0, 3);
    const double m10 = m.at(1, 0), m11 = m.at(1, 1), m12 = m.at(1, 2), m13 = m.at(1, 3);
    const double m20 = m.at(2, 0), m21 = m.at(2, 1), m22 = m.at(2, 2), m23 = m.at(2, 3);
    const double dx = px - m03, dy = py - m13, dz = pz - m23;
    const double c00 = m11 * m22 - m12 * m21;
    const double c01 = m12 * m20 - m10 * m22;
    const double c02 = m10 * m21 - m11 * m20;
    const double det = m00 * c00 + m01 * c01 + m02 * c02;
    if (std::abs(det) < 1e-12) return makeVec3Obj(0, 0, 0);
    const double invDet = 1.0 / det;
    const double c10 = m02 * m21 - m01 * m22;
    const double c11 = m00 * m22 - m02 * m20;
    const double c12 = m01 * m20 - m00 * m21;
    const double c20 = m01 * m12 - m02 * m11;
    const double c21 = m02 * m10 - m00 * m12;
    const double c22 = m00 * m11 - m01 * m10;
    return makeVec3Obj((c00 * dx + c10 * dy + c20 * dz) * invDet,
                       (c01 * dx + c11 * dy + c21 * dz) * invDet,
                       (c02 * dx + c12 * dy + c22 * dz) * invDet);
}

Value nodeSetMaterial(Value self, std::span<const Value> args) {
    if (args.empty() || !ev::isObject(args[0]))
        return ev::throwTypeError("setMaterial: expected { color, metallic, roughness, emissive, emissiveColor }");
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setMaterial", {scene::SceneNode::Type::Mesh, scene::SceneNode::Type::InstancedMesh});
    if (!isMeshLike(n)) return self;
    const ev::Persistent opts(args[0]);
    auto apply = [&](const char* key, auto setMesh, auto setInst) {
        Value v = ev::getProperty(opts.get(), key);
        if (!ev::isUndefined(v)) {
            float f = static_cast<float>(ev::toDouble(v));
            if (n->type() == scene::SceneNode::Type::Mesh) (static_cast<scene::MeshNode*>(n)->*setMesh)(f);
            else (static_cast<scene::InstancedMeshNode*>(n)->*setInst)(f);
        }
    };
    apply("metallic", &scene::MeshNode::setMetallic, &scene::InstancedMeshNode::setMetallic);
    apply("roughness", &scene::MeshNode::setRoughness, &scene::InstancedMeshNode::setRoughness);
    apply("emissive", &scene::MeshNode::setEmissive, &scene::InstancedMeshNode::setEmissive);
    // Colours, in createMesh's forms (CSS string or [r, g, b(, a)]).
    auto applyColor = [&](const char* key, auto&& set) {
        float r = 1, g = 1, b = 1, a = 1;
        if (parseColorValue(ev::getProperty(opts.get(), key), r, g, b, a)) set(r, g, b, a);
    };
    const bool mesh = n->type() == scene::SceneNode::Type::Mesh;
    applyColor("color", [&](float r, float g, float b, float a) {
        if (mesh) static_cast<scene::MeshNode*>(n)->setColor(r, g, b, a);
        else static_cast<scene::InstancedMeshNode*>(n)->setColor(r, g, b, a);
    });
    applyColor("emissiveColor", [&](float r, float g, float b, float) {
        if (mesh) static_cast<scene::MeshNode*>(n)->setEmissiveColor(r, g, b);
        else static_cast<scene::InstancedMeshNode*>(n)->setEmissiveColor(r, g, b);
    });
    return self;
}

Value nodeSetLodMeshes(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setLodMeshes", {scene::SceneNode::Type::Mesh, scene::SceneNode::Type::InstancedMesh});
    if (!n) return self;
    if (n->type() == scene::SceneNode::Type::InstancedMesh) {
        return applyInstancedLodMeshes(self, args.empty() ? ev::undefined() : args[0]);
    }
    std::vector<scene::MeshNode::LodLevel> levels;
    const auto unread = [] { ev::throwTypeError("setLodMeshes: expected an array of { mesh or geometry, maxDist }, or null to clear them"); };
    if (!args.empty() && !ev::isUndefined(args[0]) && !ev::isNull(args[0])) {
        if (!hostIsArray(args[0])) unread();
        const ev::Persistent arr(args[0]);
        Value lenV = ev::getProperty(arr.get(), "length");
        uint32_t len = 0;
        if (ev::isNumber(lenV) && lengthWithin(ev::toDouble(lenV), kMaxHostListLength, len)) {
            for (uint32_t i = 0; i < len; ++i) {
                Value item = ev::getElement(arr.get(), i);
                if (!ev::isObject(item)) unread();
                const ev::Persistent itemP(item);
                scene::MeshNode::LodLevel lvl;
                Value mdV = ev::getProperty(itemP.get(), "maxDist");
                if (ev::isUndefined(mdV) || !ev::toBool(mdV)) mdV = ev::getProperty(itemP.get(), "distance");
                lvl.maxDist = ev::isNumber(mdV) ? static_cast<float>(ev::toDouble(mdV)) : 0.0f;
                // Shared geometry: no copy of it, one on the card for every node that draws it.
                const Value shared = ev::getProperty(itemP.get(), "geometry");
                if (!ev::isUndefined(shared)) {
                    const Value geoId = ev::isObject(shared) ? ev::getProperty(shared, "id") : ev::undefined();
                    auto* cell = unwrapSceneNodeCell(self);
                    if (auto* graph = cell ? cell->graph() : nullptr; graph && ev::isNumber(geoId))
                        lvl.geometry = graph->geometry(static_cast<uint32_t>(ev::toDouble(geoId)));
                    if (!lvl.geometry) ev::throwTypeError("setLodMeshes: 'geometry' must be a SceneGeometry not yet released");
                    levels.push_back(std::move(lvl));
                    continue;
                }
                const ev::Persistent meshP(ev::getProperty(itemP.get(), "mesh"));
                if (!ev::isObject(meshP.get())) unread();
                readFloatVector(ev::getProperty(meshP.get(), "positions"), lvl.mesh.positions);
                readFloatVector(ev::getProperty(meshP.get(), "normals"), lvl.mesh.normals);
                readU32Vector(ev::getProperty(meshP.get(), "indices"), lvl.mesh.indices);
                levels.push_back(std::move(lvl));
            }
        }
    }
    static_cast<scene::MeshNode*>(n)->setLodMeshes(std::move(levels));
    return self;
}

Value nodeUpdateMesh(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        return ev::throwTypeError("bro.scene.SceneNode.prototype.updateMesh: mesh is required");
    }
    bool recomputeNormals = false;
    if (args.size() >= 2 && ev::isObject(args[1])) {
        const ev::Persistent opts(args[1]);
        recomputeNormals = ev::toBool(ev::getProperty(opts.get(), "recomputeNormals"));
    }
    auto* n = unwrapSceneNode(self);
    if (!n || n->type() != scene::SceneNode::Type::Mesh) {
        return ev::throwTypeError("updateMesh: node is not a MeshNode");
    }
    const ev::Persistent meshVal(args[0]);
    if (!ev::isObject(meshVal.get())) {
        return ev::throwTypeError("updateMesh: expected a Mesh or { positions, indices, ... }");
    }
    bromesh::MeshData meshData;
    if (const auto* md = bromesh::api::meshDataOf(meshVal.get())) {
        meshData = *md;
    } else {
        if (!readFloatVector(ev::getProperty(meshVal.get(), "positions"), meshData.positions) ||
            !readU32Vector(ev::getProperty(meshVal.get(), "indices"), meshData.indices)) {
            return ev::throwTypeError("updateMesh: positions (Float32Array) and indices (Uint32Array) are required");
        }
        readFloatVector(ev::getProperty(meshVal.get(), "normals"), meshData.normals);
        readFloatVector(ev::getProperty(meshVal.get(), "uvs"), meshData.uvs);
        readFloatVector(ev::getProperty(meshVal.get(), "colors"), meshData.colors);
        readFloatVector(ev::getProperty(meshVal.get(), "tangents"), meshData.tangents);
        if (const std::string wrong = wrongStreams(meshData); !wrong.empty()) return ev::throwTypeError("updateMesh: " + wrong);
    }
    if ((recomputeNormals || meshData.normals.empty()) && !meshData.positions.empty()) {
        bromesh::computeNormals(meshData);
    }
    static_cast<scene::MeshNode*>(n)->setMesh(std::move(meshData));
    return self;
}

Value nodeSetInstanceTransform(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0]))
        return ev::throwTypeError("bro.scene.SceneNode.prototype.setInstanceTransform: index is required");
    if (args.size() < 2 || ev::isUndefined(args[1]))
        return ev::throwTypeError("bro.scene.SceneNode.prototype.setInstanceTransform: matrix is required");
    auto* n = unwrapSceneNode(self);
    int32_t index = satCast<int32_t>(ev::toDouble(args[0]));
    float mat[16];
    size_t count = 0;
    if (n && n->type() == scene::SceneNode::Type::InstancedMesh && index >= 0 &&
        readFixedFloats(args[1], mat, 16, count) && count >= 16) {
        auto* im = static_cast<scene::InstancedMeshNode*>(n);
        size_t idx = static_cast<size_t>(index);
        if (idx < im->instanceCount()) {
            float rec[16];
            if (!im->instanceRecord(idx, rec)) {
                std::memset(rec, 0, sizeof(rec));
                rec[12] = rec[13] = rec[14] = rec[15] = 1.0f;
            }
            rec[0] = mat[0];  rec[1] = mat[4];
            rec[2] = mat[8];  rec[3] = mat[12];
            rec[4] = mat[1];  rec[5] = mat[5];
            rec[6] = mat[9];  rec[7] = mat[13];
            rec[8] = mat[2];  rec[9] = mat[6];
            rec[10] = mat[10]; rec[11] = mat[14];
            im->updateInstance(idx, rec);
        }
    }
    return ev::undefined();
}

Value nodeSetInstanceColor(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0]))
        return ev::throwTypeError("bro.scene.SceneNode.prototype.setInstanceColor: index is required");
    if (args.size() < 2 || ev::isUndefined(args[1]))
        return ev::throwTypeError("bro.scene.SceneNode.prototype.setInstanceColor: color is required");
    auto* n = unwrapSceneNode(self);
    int32_t index = satCast<int32_t>(ev::toDouble(args[0]));
    float color[4];
    size_t count = 0;
    if (n && n->type() == scene::SceneNode::Type::InstancedMesh && index >= 0 &&
        readFixedFloats(args[1], color, 4, count) && count >= 3) {
        auto* im = static_cast<scene::InstancedMeshNode*>(n);
        size_t idx = static_cast<size_t>(index);
        if (idx < im->instanceCount()) {
            float rec[16];
            float rows[12];
            if (im->instanceRows(idx, rows)) {
                for (int k = 0; k < 12; ++k) rec[k] = rows[k];
            } else {
                std::memset(rec, 0, sizeof(rec));
                rec[0] = rec[5] = rec[10] = 1.0f;
            }
            rec[12] = color[0];
            rec[13] = color[1];
            rec[14] = color[2];
            rec[15] = (count >= 4) ? color[3] : 1.0f;
            im->updateInstance(idx, rec);
        }
    }
    return ev::undefined();
}

Value nodeSetInstanceCount(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0]))
        return ev::throwTypeError("bro.scene.SceneNode.prototype.setInstanceCount: count is required");
    auto* n = unwrapSceneNode(self);
    int32_t count = satCast<int32_t>(ev::toDouble(args[0]));
    if (n && n->type() == scene::SceneNode::Type::InstancedMesh && count >= 0) {
        static_cast<scene::InstancedMeshNode*>(n)->setInstanceCount(static_cast<size_t>(count));
    }
    return ev::undefined();
}

}  // namespace

Value takeInstances(Value self, std::span<const Value> args, const char* fn, bool matrices) {
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, fn, {scene::SceneNode::Type::InstancedMesh});
    std::vector<float> held;
    const float* data = nullptr;
    size_t count = 0;
    if (!args.empty() && !ev::isNull(args[0]) && !ev::isUndefined(args[0])) {
        if (auto ta = ev::typedArrayInfo(args[0]); ta.data && ta.elementKind == ev::elements::Float32) {
            data = reinterpret_cast<const float*>(ta.data);
            count = ta.elementCount;
        } else {
            if (!ev::isObject(args[0]) || !readFloatVector(args[0], held))
                return ev::throwTypeError(std::string(fn) + ": expected a Float32Array or an array of numbers");
            data = held.data();
            count = held.size();
        }
    }
    const bool rows = matrices && count % 16 == 0;
    if (!rows && count % 9 != 0)
        return ev::throwRangeError(std::string(fn) + ": " + std::to_string(count) + " numbers are not whole instances (" +
                                   (matrices ? "16 each, a transform and a colour, or " : "") +
                                   "9 each: position, quaternion, scale, variant)");
    if (!n) return self;
    auto* im = static_cast<scene::InstancedMeshNode*>(n);
    const float none = 0.0f;
    if (count == 0) im->setInstances(&none, 0);
    else if (rows) im->setInstances(data, count / 16);
    else im->setInstancesFromPosQuatScale(data, count / 9);
    return self;
}

void requireNodeType(const scene::SceneNode* n, const char* fn, std::initializer_list<scene::SceneNode::Type> kinds) {
    if (!n || std::find(kinds.begin(), kinds.end(), n->type()) != kinds.end()) return;
    std::string msg = std::string(fn) + ": this node is of type '" + nodeTypeName(n->type()) + "', and it works on ";
    const char* sep = "";
    for (auto k : kinds) {
        msg += std::string(sep) + "'" + nodeTypeName(k) + "'";
        sep = ", ";
    }
    ev::throwTypeError(msg);
}

void requireSkinnedMesh(scene::SceneNode* n, const char* fn) {
    if (n && !(n->type() == scene::SceneNode::Type::Mesh && static_cast<scene::MeshNode*>(n)->asSkinnedMesh()))
        ev::throwTypeError(std::string(fn) + ": this node is of type '" + nodeTypeName(n) + "', and it works on 'skinnedMesh'");
}

bool givenOptions(std::span<const Value> args, const char* fn, const char* takes) {
    if (args.empty() || ev::isUndefined(args[0]) || ev::isNull(args[0])) return false;
    if (ev::isBool(args[0]) && !ev::toBool(args[0])) return false;
    if (!ev::isObject(args[0]) || hostIsArray(args[0]))
        ev::throwTypeError(std::string(fn) + ": expected " + takes + ", or null");
    return true;
}

bromath::Vec3 requireVec3(Value v, const char* fn, const char* what) {
    std::vector<double> d;
    if (!readSceneDoubles(v, d) || d.size() < 3 || !std::isfinite(d[0]) || !std::isfinite(d[1]) || !std::isfinite(d[2]))
        ev::throwTypeError(std::string(fn) + ": " + what + " is [x, y, z], three finite numbers");
    return {static_cast<float>(d[0]), static_cast<float>(d[1]), static_cast<float>(d[2])};
}

void installSceneNodeCoreMethods(ev::ClassBinding<HostSceneNodeCell>& sn) {
    sn.prop<&HostSceneNodeCell::getIdNum>("id");
    sn.rawProp("name",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            return ev::fromUtf8(n ? n->name() : std::string{});
        },
        [](Value self, std::span<const Value> args) -> Value {
            if (args.empty() || ev::isUndefined(args[0]) || ev::isNull(args[0])) return ev::undefined();
            if (ev::isSymbol(args[0])) return ev::throwTypeError("Cannot convert a Symbol value to a string");
            if (auto* n = unwrapSceneNode(self)) n->setName(ev::toUtf8(args[0]));
            return ev::undefined();
        });
    sn.prop<&HostSceneNodeCell::getVisible, &HostSceneNodeCell::setVisibleProp>("visible");

    sn.prop<&HostSceneNodeCell::getX, &HostSceneNodeCell::setX>("x");
    sn.prop<&HostSceneNodeCell::getY, &HostSceneNodeCell::setY>("y");
    sn.prop<&HostSceneNodeCell::getZ, &HostSceneNodeCell::setZ>("z");
    sn.prop<&HostSceneNodeCell::getRotX, &HostSceneNodeCell::setRotX>("rotationX");
    sn.prop<&HostSceneNodeCell::getRotY, &HostSceneNodeCell::setRotY>("rotationY");
    sn.prop<&HostSceneNodeCell::getRotZ, &HostSceneNodeCell::setRotZ>("rotationZ");
    sn.prop<&HostSceneNodeCell::getRotX, &HostSceneNodeCell::setRotX>("rx");
    sn.prop<&HostSceneNodeCell::getRotY, &HostSceneNodeCell::setRotY>("ry");
    sn.prop<&HostSceneNodeCell::getRotZ, &HostSceneNodeCell::setRotZ>("rz");
    sn.prop<&HostSceneNodeCell::getScaleX, &HostSceneNodeCell::setScaleX>("scaleX");
    sn.prop<&HostSceneNodeCell::getScaleY, &HostSceneNodeCell::setScaleY>("scaleY");
    sn.prop<&HostSceneNodeCell::getScaleZ, &HostSceneNodeCell::setScaleZ>("scaleZ");

    sn.rawProp("position",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n) return ev::undefined();
            const auto& p = n->position();
            return makeSceneNumArray({p.x, p.y, p.z});
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && !args.empty()) n->setPosition(requireVec3(args[0], "position", "the value"));
            return ev::undefined();
        });
    sn.rawProp("rotation",
        [](Value self, std::span<const Value>) -> Value {
            return ev::fromDouble(readAxis(unwrapSceneNode(self), VecPropKind::Rot, 2));
        },
        [](Value self, std::span<const Value> args) -> Value {
            if (args.empty()) return ev::undefined();
            if (ev::isNumber(args[0])) {
                writeAxis(unwrapSceneNode(self), VecPropKind::Rot, 2, ev::toDouble(args[0]));
                return ev::undefined();
            }
            return setQuatOrEuler(unwrapSceneNode(self), args);
        });
    sn.rawProp("quaternion",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n) return ev::undefined();
            const auto& r = n->rotation();
            return makeSceneNumArray({r.x, r.y, r.z, r.w});
        },
        [](Value self, std::span<const Value> args) -> Value {
            return setQuatOrEuler(unwrapSceneNode(self), args);
        });
    sn.rawProp("scale",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n) return ev::undefined();
            const auto& s = n->scale();
            return makeSceneNumArray({s.x, s.y, s.z});
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n || args.empty()) return ev::undefined();
            if (ev::isNumber(args[0])) {
                double s = ev::toDouble(args[0]);
                requireFinite({s}, "scale");
                n->setScale(static_cast<float>(s), static_cast<float>(s), static_cast<float>(s));
                return ev::undefined();
            }
            std::vector<double> v;
            if (!readSceneDoubles(args[0], v) || v.empty())
                return ev::throwTypeError("scale: the value is a number or [x, y, z]");
            const double sx = v[0], sy = v.size() > 1 ? v[1] : 1.0, sz = v.size() > 2 ? v[2] : 1.0;
            requireFinite({sx, sy, sz}, "scale");
            n->setScale(static_cast<float>(sx), static_cast<float>(sy), static_cast<float>(sz));
            return ev::undefined();
        });

    sn.rawProp("origin",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n || !n->hasOrigin()) return ev::null();
            const auto& o = n->origin();
            return makeSceneNumArray({o[0], o[1], o[2]});
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* c = unwrapSceneNodeCell(self);
            auto* n = c ? c->node() : nullptr;
            if (!n) return ev::undefined();
            if (args.empty() || ev::isNull(args[0]) || ev::isUndefined(args[0])) {
                n->clearOrigin();
                return ev::undefined();
            }
            std::vector<double> v;
            if (!readSceneDoubles(args[0], v) || v.size() < 3)
                return ev::throwTypeError("origin: the value is [x, y, z], or null for none");
            requireFinite({v[0], v[1], v[2]}, "origin");
            n->setOrigin(v[0], v[1], v[2]);
            if (auto* g = c->graph()) n->rebaseOrigin(g->cameraOrigin());
            return ev::undefined();
        });

    sn.rawProp("worldPosition", [](Value self, std::span<const Value>) -> Value {
        auto* n = unwrapSceneNode(self);
        if (!n) return makeEmptyArray();
        const auto p = n->localToWorld({0.0f, 0.0f, 0.0f});
        return makeSceneNumArray({p.x, p.y, p.z});
    });
    sn.rawProp("worldMatrix", [](Value self, std::span<const Value>) -> Value {
        auto* n = unwrapSceneNode(self);
        if (!n) return makeEmptyArray();
        const auto& m = n->worldMatrix();
        return hostArrayOf(16, [&m](size_t i) {
            return ev::fromDouble(m.at(static_cast<int>(i % 4), static_cast<int>(i / 4)));
        });
    });
    sn.rawProp("parent", [](Value self, std::span<const Value>) -> Value {
        auto* c = unwrapSceneNodeCell(self);
        auto* n = c ? c->node() : nullptr;
        if (!n || !n->parent()) return ev::null();
        return wrapSceneNodeValue(n->parent(), c->graph());
    });
    sn.rawProp("children", [](Value self, std::span<const Value>) -> Value {
        auto* c = unwrapSceneNodeCell(self);
        auto* n = c ? c->node() : nullptr;
        if (!n) return makeEmptyArray();
        std::vector<scene::SceneNode*> list;
        list.reserve(n->children().size());
        for (auto* ch : n->children()) {
            if (ch) list.push_back(ch);
        }
        scene::SceneGraph* g = c->graph();
        return hostArrayOf(list.size(), [&list, g](size_t i) {
            return wrapSceneNodeValue(list[i], g);
        });
    });
    sn.prop<&HostSceneNodeCell::getChildCountNum>("childCount");
    sn.rawProp("type", [](Value self, std::span<const Value>) -> Value {
        const char* t = nodeTypeName(unwrapSceneNode(self));
        return t ? ev::fromUtf8(t) : ev::undefined();
    });

    auto addFn = [](Value self, std::span<const Value> args) -> Value {
        if (args.empty() || ev::isUndefined(args[0])) return ev::throwTypeError("child is required");
        auto* p = unwrapSceneNode(self);
        if (!unwrapSceneNodeCell(args[0])) return ev::throwTypeError("addChild: child is not a scene node");
        auto* ch = unwrapSceneNode(args[0]);
        if (p && ch) p->addChild(ch);
        return self;
    };
    auto removeFn = [](Value self, std::span<const Value> args) -> Value {
        if (args.empty() || ev::isUndefined(args[0])) return ev::throwTypeError("child is required");
        auto* p = unwrapSceneNode(self);
        auto* ch = unwrapSceneNode(args[0]);
        if (p && ch) p->removeChild(ch);
        return ev::undefined();
    };
    sn.rawMethod("add", 1, addFn);
    sn.rawMethod("addChild", 1, addFn);
    sn.rawMethod("remove", 1, removeFn);
    sn.rawMethod("removeChild", 1, removeFn);
    sn.rawMethod("destroy", 0, [](Value self, std::span<const Value>) -> Value {
        if (auto* c = unwrapSceneNodeCell(self)) {
            auto* g = c->graph();
            auto* n = c->node();
            if (g && n) g->destroyNode(n);
        }
        return ev::undefined();
    });

    sn.rawMethod("setPosition", 3, nodeSetPosition);
    sn.rawMethod("setRotation", 4, nodeSetRotation);
    sn.rawMethod("setScale", 3, nodeSetScale);
    sn.rawMethod("lookAt", 2, nodeLookAt);
    sn.rawMethod("localToWorld", 3, nodeLocalToWorld);
    sn.rawMethod("worldToLocal", 3, nodeWorldToLocal);

    bindMeshBoolProp<&scene::MeshNode::hookStill, &scene::MeshNode::setHookStill,
                     &scene::InstancedMeshNode::hookStill, &scene::InstancedMeshNode::setHookStill>(sn, "hookStill");
    bindMeshBoolProp<&scene::MeshNode::shadowOnly, &scene::MeshNode::setShadowOnly,
                     &scene::InstancedMeshNode::shadowOnly, &scene::InstancedMeshNode::setShadowOnly>(sn, "shadowOnly");
    bindMeshBoolProp<&scene::MeshNode::alphaToCoverage, &scene::MeshNode::setAlphaToCoverage,
                     &scene::InstancedMeshNode::alphaToCoverage, &scene::InstancedMeshNode::setAlphaToCoverage>(sn, "alphaToCoverage");
    bindMeshBoolProp<&scene::MeshNode::probed, &scene::MeshNode::setProbed,
                     &scene::InstancedMeshNode::probed, &scene::InstancedMeshNode::setProbed>(sn, "probed");
    bindMeshBoolProp<&scene::MeshNode::fleeting, &scene::MeshNode::setFleeting,
                     &scene::InstancedMeshNode::fleeting, &scene::InstancedMeshNode::setFleeting>(sn, "fleeting");
    bindMeshBoolProp<&scene::MeshNode::restless, &scene::MeshNode::setRestless,
                     &scene::InstancedMeshNode::restless, &scene::InstancedMeshNode::setRestless>(sn, "restless");
    bindMeshBoolProp<&scene::MeshNode::receivesShadow, &scene::MeshNode::setReceivesShadow,
                     &scene::InstancedMeshNode::receivesShadow, &scene::InstancedMeshNode::setReceivesShadow>(sn, "receivesShadow");
    sn.prop<&HostSceneNodeCell::getFollowInstances, &HostSceneNodeCell::setFollowInstances>("followInstances");
    sn.prop<&HostSceneNodeCell::getCastsShadow, &HostSceneNodeCell::setCastsShadow>("castsShadow");
    sn.rawProp("rays",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            auto r = scene::MeshNode::Rays::All;
            if (n && n->type() == scene::SceneNode::Type::Mesh) r = static_cast<scene::MeshNode*>(n)->rays();
            return ev::fromUtf8(r == scene::MeshNode::Rays::None ? "none" : r == scene::MeshNode::Rays::Only ? "only" : "all");
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && !args.empty() && n->type() == scene::SceneNode::Type::Mesh)
                static_cast<scene::MeshNode*>(n)->setRays(raysOf(ev::toUtf8(args[0])));
            return ev::undefined();
        });
    sn.rawProp("shadowRange",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            auto r = scene::ShadowRange::All;
            if (n && n->type() == scene::SceneNode::Type::Mesh) r = static_cast<scene::MeshNode*>(n)->shadowRange();
            else if (n && n->type() == scene::SceneNode::Type::InstancedMesh)
                r = static_cast<scene::InstancedMeshNode*>(n)->shadowRange();
            return ev::fromUtf8(r == scene::ShadowRange::Near ? "near"
                                : r == scene::ShadowRange::Far ? "far" : "all");
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n || args.empty()) return ev::undefined();
            auto r = shadowRangeOf(ev::toUtf8(args[0]));
            if (n->type() == scene::SceneNode::Type::Mesh) static_cast<scene::MeshNode*>(n)->setShadowRange(r);
            else if (n->type() == scene::SceneNode::Type::InstancedMesh)
                static_cast<scene::InstancedMeshNode*>(n)->setShadowRange(r);
            return ev::undefined();
        });

    bindMeshFloatProp<&scene::MeshNode::metallic, &scene::MeshNode::setMetallic,
                      &scene::InstancedMeshNode::metallic, &scene::InstancedMeshNode::setMetallic>(sn, "metallic");
    bindMeshFloatProp<&scene::MeshNode::roughness, &scene::MeshNode::setRoughness,
                      &scene::InstancedMeshNode::roughness, &scene::InstancedMeshNode::setRoughness>(sn, "roughness");
    bindMeshFloatProp<&scene::MeshNode::emissive, &scene::MeshNode::setEmissive,
                      &scene::InstancedMeshNode::emissive, &scene::InstancedMeshNode::setEmissive>(sn, "emissive");
    bindMeshFloatProp<&scene::MeshNode::cullMargin, &scene::MeshNode::setCullMargin,
                      &scene::InstancedMeshNode::cullMargin, &scene::InstancedMeshNode::setCullMargin>(sn, "cullMargin");

    sn.prop<&HostSceneNodeCell::getDrawOrderNum, &HostSceneNodeCell::setDrawOrderNum>("drawOrder");

    sn.rawMethod("setMaterial", 1, nodeSetMaterial);
    sn.rawMethod("setLodMeshes", 1, nodeSetLodMeshes);
    sn.rawMethod("updateMesh", 2, nodeUpdateMesh);
    sn.prop<&HostSceneNodeCell::getLodCountNum>("lodCount");
    sn.prop<&HostSceneNodeCell::getLodLevelNum>("lodLevel");

    sn.rawMethod("setVisibilityRange", 3, [](Value self, std::span<const Value> args) -> Value {
        if (auto* n = unwrapSceneNode(self)) {
            float begin = args.empty() ? 0.0f : static_cast<float>(ev::toDouble(args[0]));
            float end = args.size() < 2 ? 0.0f : static_cast<float>(ev::toDouble(args[1]));
            float margin = (args.size() >= 3 && ev::toBool(args[2])) ? static_cast<float>(ev::toDouble(args[2])) : 0.0f;
            n->setVisibilityRange(begin, end, margin);
        }
        return self;
    });
    sn.rawMethod("clearVisibilityRange", 0, [](Value self, std::span<const Value>) -> Value {
        if (auto* n = unwrapSceneNode(self)) n->clearVisibilityRange();
        return self;
    });
    sn.rawProp("visibilityRange",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n || !n->hasVisibilityRange()) return ev::null();
            ev::ObjectBuilder b;
            b.set("begin", ev::fromDouble(n->visibilityRangeBegin()));
            b.set("end", ev::fromDouble(n->visibilityRangeEnd()));
            b.set("margin", ev::fromDouble(n->visibilityRangeMargin()));
            return b.get();
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n) return ev::undefined();
            if (args.empty() || !ev::toBool(args[0]) || !ev::isObject(args[0])) {
                n->clearVisibilityRange();
                return ev::undefined();
            }
            const ev::Persistent opts(args[0]);
            auto readOr = [&](const char* k) -> float {
                Value v = ev::getProperty(opts.get(), k);
                return ev::toBool(v) ? static_cast<float>(ev::toDouble(v)) : 0.0f;
            };
            n->setVisibilityRange(readOr("begin"), readOr("end"), readOr("margin"));
            return ev::undefined();
        });

    sn.rawMethod("setInstanceTransform", 2, nodeSetInstanceTransform);
    sn.rawMethod("setInstanceColor", 2, nodeSetInstanceColor);
    sn.rawMethod("setInstanceCount", 1, nodeSetInstanceCount);
    sn.rawMethod("setInstances", 1, [](Value self, std::span<const Value> args) -> Value {
        return takeInstances(self, args, "setInstances", true);
    });
    sn.rawMethod("setInstancesFromTransforms", 1, [](Value self, std::span<const Value> args) -> Value {
        return takeInstances(self, args, "setInstancesFromTransforms", false);
    });
    sn.prop<&HostSceneNodeCell::getInstanceCountNum>("instanceCount");
}

}  // namespace bro::bronze_host
