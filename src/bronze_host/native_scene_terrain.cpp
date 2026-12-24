// native_scene_terrain.cpp — Terrain binding onto `bro.terrain.Terrain` + `globalThis.Terrain`.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_values.h"
#include "scene/nodes/terrain_manager.h"

#include <cmath>
#include <cstring>

namespace bro::bronze_host {
namespace {

HostTerrainCell* unwrapTerrain(Value self) {
    return static_cast<HostTerrainCell*>(g_terrainClass.unwrap(self));
}

template <typename T>
bool readNumberList(Value v, std::vector<T>& out) {
    out.clear();
    auto ta = ev::typedArrayInfo(v);
    if (ta.data) {
        out.reserve(ta.elementCount);
        if (ta.elementKind == ev::elements::Float64) {
            const auto* p = reinterpret_cast<const double*>(ta.data);
            for (size_t i = 0; i < ta.elementCount; ++i) out.push_back(static_cast<T>(p[i]));
            return true;
        }
        if (ta.elementKind == ev::elements::Float32) {
            const auto* p = reinterpret_cast<const float*>(ta.data);
            for (size_t i = 0; i < ta.elementCount; ++i) out.push_back(static_cast<T>(p[i]));
            return true;
        }
        if (ta.elementKind == ev::elements::Int32) {
            const auto* p = reinterpret_cast<const int32_t*>(ta.data);
            for (size_t i = 0; i < ta.elementCount; ++i) out.push_back(static_cast<T>(p[i]));
            return true;
        }
    }
    if (!ev::isObject(v)) return false;
    const ev::Persistent arr(v);
    Value lenV = ev::getProperty(arr.get(), "length");
    if (!ev::isNumber(lenV)) return false;
    const int32_t len = std::max(0, satCast<int32_t>(ev::toDouble(lenV)));
    out.reserve(static_cast<size_t>(len));
    for (int32_t i = 0; i < len; ++i) {
        out.push_back(static_cast<T>(ev::toDouble(ev::getElement(arr.get(), static_cast<uint32_t>(i)))));
    }
    return true;
}

template <typename T>
Value makeNumArray(std::initializer_list<T> vals) {
    ev::ArrayBuilder ab;
    for (T x : vals) ab.push(ev::fromDouble(static_cast<double>(x)));
    return ab.get();
}

void readFloatOpt(Value obj, const char* key, float& dst) {
    Value v = ev::getProperty(obj, key);
    if (ev::isNumber(v)) dst = static_cast<float>(ev::toDouble(v));
}

void readIntOpt(Value obj, const char* key, int32_t& dst) {
    Value v = ev::getProperty(obj, key);
    if (ev::isNumber(v)) dst = satCast<int32_t>(ev::toDouble(v));
}

void applyTerrainConfig(Value cfgIn, scene::TerrainConfig& cfg) {
    if (!ev::isObject(cfgIn)) return;
    const ev::Persistent obj(cfgIn);

    std::vector<int32_t> chunkSz;
    if (readNumberList(ev::getProperty(obj.get(), "chunkSize"), chunkSz) && chunkSz.size() >= 3) {
        cfg.chunkSizeX = chunkSz[0];
        cfg.chunkSizeY = chunkSz[1];
        cfg.chunkSizeZ = chunkSz[2];
    }

    readFloatOpt(obj.get(), "cellSize", cfg.cellSize);
    readIntOpt(obj.get(), "loadRadius", cfg.loadRadius);
    readIntOpt(obj.get(), "unloadRadius", cfg.unloadRadius);
    readIntOpt(obj.get(), "maxLoadsPerUpdate", cfg.maxLoadsPerUpdate);
    readIntOpt(obj.get(), "seed", cfg.seed);

    Value noiseV = ev::getProperty(obj.get(), "noise");
    if (ev::isObject(noiseV)) {
        const ev::Persistent noise(noiseV);
        readFloatOpt(noise.get(), "frequency", cfg.noiseFrequency);
        readIntOpt(noise.get(), "octaves", cfg.noiseOctaves);
        readFloatOpt(noise.get(), "gain", cfg.noiseGain);
        readFloatOpt(noise.get(), "lacunarity", cfg.noiseLacunarity);
    }

    readIntOpt(obj.get(), "baseHeight", cfg.baseHeight);
    readIntOpt(obj.get(), "heightAmplitude", cfg.heightAmplitude);
    readIntOpt(obj.get(), "seaLevel", cfg.seaLevel);
    readIntOpt(obj.get(), "meshMode", cfg.meshMode);
    readFloatOpt(obj.get(), "terraceStep", cfg.terraceStep);
    readFloatOpt(obj.get(), "continentFrequency", cfg.continentFrequency);
    readFloatOpt(obj.get(), "continentMin", cfg.continentMin);
    readFloatOpt(obj.get(), "continentMax", cfg.continentMax);
    readFloatOpt(obj.get(), "mountainFrequency", cfg.mountainFrequency);
    readFloatOpt(obj.get(), "mountainAmplitude", cfg.mountainAmplitude);
    readIntOpt(obj.get(), "mountainOctaves", cfg.mountainOctaves);
    readIntOpt(obj.get(), "lodLevels", cfg.lodLevelCount);
    readIntOpt(obj.get(), "lodScaleFactor", cfg.lodScaleFactor);
    readFloatOpt(obj.get(), "planetRadius", cfg.planetRadius);

    std::vector<double> originV;
    if (readNumberList(ev::getProperty(obj.get(), "origin"), originV) && originV.size() >= 3) {
        cfg.origin = {static_cast<float>(originV[0]), static_cast<float>(originV[1]),
                      static_cast<float>(originV[2])};
    }

    std::vector<float> paletteV;
    if (readNumberList(ev::getProperty(obj.get(), "palette"), paletteV) && !paletteV.empty()) {
        cfg.palette = std::move(paletteV);
    }
}

bool requireArgs(std::span<const Value> args, std::initializer_list<const char*> names, const char* method) {
    size_t i = 0;
    for (const char* name : names) {
        if (i >= args.size() || ev::isUndefined(args[i])) {
            ev::throwTypeError(std::string("bro.terrain.Terrain.prototype.") + method + ": " + name + " is required");
            return false;
        }
        ++i;
    }
    return true;
}

Value terrainUpdate(Value self, std::span<const Value> args) {
    if (!requireArgs(args, {"x", "y", "z"}, "update")) return ev::undefined();
    auto* c = unwrapTerrain(self);
    if (!c || !c->mgr()) return ev::fromDouble(0);
    return ev::fromDouble(c->mgr()->update(
        static_cast<float>(ev::toDouble(args[0])),
        static_cast<float>(ev::toDouble(args[1])),
        static_cast<float>(ev::toDouble(args[2]))));
}

Value terrainRaycast(Value self, std::span<const Value> args) {
    if (!requireArgs(args, {"origin", "direction"}, "raycast")) return ev::undefined();
    auto* c = unwrapTerrain(self);
    if (!c || !c->mgr()) return ev::null();

    std::vector<double> origin, direction;
    if (!readNumberList(args[0], origin) || origin.size() < 3 ||
        !readNumberList(args[1], direction) || direction.size() < 3) {
        return ev::throwTypeError("raycast: origin and direction are [x, y, z]");
    }
    bromath::Vec3 o{static_cast<float>(origin[0]), static_cast<float>(origin[1]), static_cast<float>(origin[2])};
    bromath::Vec3 d{static_cast<float>(direction[0]), static_cast<float>(direction[1]), static_cast<float>(direction[2])};
    float dist = (args.size() > 2 && !ev::isUndefined(args[2]))
                     ? static_cast<float>(ev::toDouble(args[2]))
                     : 1000.0f;
    auto hit = c->mgr()->raycast(o, d, dist);
    if (!hit.hit) return ev::null();

    ev::ObjectBuilder res;
    res.set("hit", true);
    res.set("distance", hit.distance);
    res.set("position", makeNumArray({hit.worldPos[0], hit.worldPos[1], hit.worldPos[2]}));
    res.set("normal", makeNumArray({hit.normal[0], hit.normal[1], hit.normal[2]}));
    res.set("chunk", makeNumArray({hit.chunk.x, hit.chunk.z}));
    res.set("voxel", makeNumArray({hit.localX, hit.localY, hit.localZ}));
    res.set("material", static_cast<int32_t>(hit.material));
    return res.get();
}

Value terrainSetVoxel(Value self, std::span<const Value> args) {
    if (!requireArgs(args, {"wx", "wy", "wz", "material"}, "setVoxel")) return ev::undefined();
    auto* c = unwrapTerrain(self);
    if (!c || !c->mgr()) return ev::fromBool(false);
    return ev::fromBool(c->mgr()->setVoxel(
        static_cast<float>(ev::toDouble(args[0])),
        static_cast<float>(ev::toDouble(args[1])),
        static_cast<float>(ev::toDouble(args[2])),
        static_cast<uint8_t>(satCast<int32_t>(ev::toDouble(args[3])))));
}

Value terrainGetVoxel(Value self, std::span<const Value> args) {
    if (!requireArgs(args, {"wx", "wy", "wz"}, "getVoxel")) return ev::undefined();
    auto* c = unwrapTerrain(self);
    if (!c || !c->mgr()) return ev::fromDouble(0);
    return ev::fromDouble(c->mgr()->getVoxel(
        static_cast<float>(ev::toDouble(args[0])),
        static_cast<float>(ev::toDouble(args[1])),
        static_cast<float>(ev::toDouble(args[2]))));
}

Value terrainConfigure(Value self, std::span<const Value> args) {
    if (!requireArgs(args, {"config"}, "configure")) return ev::undefined();
    auto* c = unwrapTerrain(self);
    if (!c || !c->mgr()) return ev::undefined();
    scene::TerrainConfig cfg;
    applyTerrainConfig(args[0], cfg);
    c->mgr()->configure(cfg);
    return ev::undefined();
}

Value terrainInvalidateRegion(Value self, std::span<const Value> args) {
    if (!requireArgs(args, {"x0", "z0", "x1", "z1"}, "invalidateRegion")) return ev::undefined();
    auto* c = unwrapTerrain(self);
    if (c && c->mgr()) {
        c->mgr()->invalidateRegion(
            static_cast<float>(ev::toDouble(args[0])),
            static_cast<float>(ev::toDouble(args[1])),
            static_cast<float>(ev::toDouble(args[2])),
            static_cast<float>(ev::toDouble(args[3])));
    }
    return ev::undefined();
}

Value terrainSetHeightSource(Value self, std::span<const Value> args) {
    if (!requireArgs(args, {"fn"}, "setHeightSource")) return ev::undefined();
    auto* c = unwrapTerrain(self);
    if (!c || !c->mgr()) return ev::undefined();

    Value jsFn = args[0];
    if (!ev::isFunction(jsFn)) {
        c->heightSource.set(ev::undefined());
        c->hasHeightSource = false;
        c->mgr()->setHeightSource(nullptr);
        return ev::undefined();
    }

    c->heightSource.set(jsFn);
    c->hasHeightSource = true;
    c->mgr()->setHeightSource([c](int cx, int cz, int lod, float* padded,
                                  int paddedW, int paddedH, float cellSize,
                                  float worldX0, float worldZ0) -> bool {
        if (!c->hasHeightSource || !ev::isFunction(c->heightSource.get())) return false;

        const size_t totalFloats = static_cast<size_t>(paddedW) * static_cast<size_t>(paddedH);
        ev::Persistent paddedViewP(makeFloat32Array(padded, totalFloats));
        Value paddedView = paddedViewP.get();
        Value callback = c->heightSource.get();

        Value callArgs[9] = {
            ev::fromDouble(cx), ev::fromDouble(cz), ev::fromDouble(lod),
            paddedView, ev::fromDouble(paddedW), ev::fromDouble(paddedH),
            ev::fromDouble(cellSize), ev::fromDouble(worldX0), ev::fromDouble(worldZ0),
        };

        auto r = ev::call(callback, ev::undefined(), callArgs);
        if (r.thrown) return false;
        if (ev::isBool(r.value) && !ev::toBool(r.value)) return false;

        if (ev::isTypedArray(r.value)) {
            auto info = ev::typedArrayInfo(r.value);
            if (info.data) {
                size_t count = std::min<size_t>(totalFloats, info.byteLength / sizeof(float));
                std::memcpy(padded, info.data, count * sizeof(float));
                return true;
            }
        }

        auto info = ev::typedArrayInfo(paddedViewP.get());
        if (info.data) {
            std::memcpy(padded, info.data, totalFloats * sizeof(float));
            return true;
        }
        return false;
    });
    return ev::undefined();
}

Value terrainHeightAt(Value self, std::span<const Value> args, const char* methodName) {
    if (!requireArgs(args, {"x", "z"}, methodName)) return ev::undefined();
    auto* c = unwrapTerrain(self);
    if (!c || !c->mgr()) return ev::fromDouble(0.0);
    const bromath::Vec3 origin{static_cast<float>(ev::toDouble(args[0])), 1000.0f,
                               static_cast<float>(ev::toDouble(args[1]))};
    const bromath::Vec3 dir{0.0f, -1.0f, 0.0f};
    auto hit = c->mgr()->raycast(origin, dir, 2000.0f);
    return ev::fromDouble(hit.hit ? hit.worldPos[1] : 0.0);
}

Value terrainNormalAt(Value self, std::span<const Value> args) {
    if (!requireArgs(args, {"x", "z"}, "normalAt")) return ev::undefined();
    auto* c = unwrapTerrain(self);
    if (!c || !c->mgr()) return makeNumArray({0.0, 1.0, 0.0});
    const bromath::Vec3 origin{static_cast<float>(ev::toDouble(args[0])), 1000.0f,
                               static_cast<float>(ev::toDouble(args[1]))};
    const bromath::Vec3 dir{0.0f, -1.0f, 0.0f};
    auto hit = c->mgr()->raycast(origin, dir, 2000.0f);
    if (hit.hit) return makeNumArray({hit.normal[0], hit.normal[1], hit.normal[2]});
    return makeNumArray({0.0, 1.0, 0.0});
}

Value terrainSplat(Value self, std::span<const Value> args) {
    if (!requireArgs(args, {"x", "z", "radius", "layer"}, "splat")) return ev::undefined();
    auto* c = unwrapTerrain(self);
    if (c && c->mgr()) {
        const float x = static_cast<float>(ev::toDouble(args[0]));
        const float z = static_cast<float>(ev::toDouble(args[1]));
        const float r = static_cast<float>(ev::toDouble(args[2]));
        const uint8_t layer = static_cast<uint8_t>(satCast<int32_t>(ev::toDouble(args[3])));
        for (float dx = -r; dx <= r; dx += 1.0f) {
            for (float dz = -r; dz <= r; dz += 1.0f) {
                if (dx * dx + dz * dz <= r * r) {
                    c->mgr()->setVoxel(x + dx, 0.0f, z + dz, layer);
                }
            }
        }
    }
    return ev::undefined();
}

}  // namespace

Value createTerrainValue(scene::SceneGraph* g, Value opts) {
    if (!g) return ev::null();
    scene::TerrainConfig cfg;
    applyTerrainConfig(opts, cfg);
    auto cell = std::make_unique<HostTerrainCell>();
    cell->token = g->livenessToken();
    cell->manager = std::make_unique<scene::TerrainManager>(*g);
    cell->manager->configure(cfg);
    return g_terrainClass.createInstance(std::move(cell));
}

void installTerrainApi(Value broRoot) {
    ev::Persistent ns(ensureBroSubNamespace(broRoot, "terrain"));

    ev::Persistent ctor(
        ev::bindClass<HostTerrainCell>(true)
            .rawCtor(0, [](Value, std::span<const Value>) -> Value {
                return ev::throwTypeError(
                    "bro.terrain.Terrain is not constructible: instances come from the natives that return one");
            })
            .rawProp("chunkCount", [](Value self, std::span<const Value>) -> Value {
                auto* c = unwrapTerrain(self);
                return ev::fromDouble((c && c->mgr()) ? c->mgr()->chunkCount() : 0);
            })
            .rawProp("triangleCount", [](Value self, std::span<const Value>) -> Value {
                auto* c = unwrapTerrain(self);
                return ev::fromDouble((c && c->mgr()) ? c->mgr()->totalTriangles() : 0);
            })
            .rawProp("vertexCount", [](Value self, std::span<const Value>) -> Value {
                auto* c = unwrapTerrain(self);
                return ev::fromDouble((c && c->mgr()) ? c->mgr()->totalVertices() : 0);
            })
            .rawProp("farDistance", [](Value self, std::span<const Value>) -> Value {
                auto* c = unwrapTerrain(self);
                return ev::fromDouble((c && c->mgr()) ? c->mgr()->farDistance() : 1000.0);
            })
            .rawProp("planetRadius", [](Value self, std::span<const Value>) -> Value {
                auto* c = unwrapTerrain(self);
                return ev::fromDouble((c && c->mgr()) ? c->mgr()->config().planetRadius : 0.0);
            })
            .rawProp("origin", [](Value self, std::span<const Value>) -> Value {
                auto* c = unwrapTerrain(self);
                if (!c || !c->mgr()) return makeNumArray({0.0, 0.0, 0.0});
                const auto& o = c->mgr()->config().origin;
                return makeNumArray({o.x, o.y, o.z});
            })
            .rawProp("layers", [](Value self, std::span<const Value>) -> Value {
                auto* c = unwrapTerrain(self);
                return ev::fromDouble((c && c->mgr()) ? static_cast<int32_t>(c->mgr()->config().palette.size() / 4) : 0);
            })
            .rawMethod("update", 3, terrainUpdate)
            .rawMethod("raycast", 3, terrainRaycast)
            .rawMethod("setVoxel", 4, terrainSetVoxel)
            .rawMethod("getVoxel", 3, terrainGetVoxel)
            .rawMethod("rebuild", 0, [](Value self, std::span<const Value>) -> Value {
                if (auto* c = unwrapTerrain(self); c && c->mgr()) c->mgr()->rebuildDirty();
                return ev::undefined();
            })
            .rawMethod("configure", 1, terrainConfigure)
            .rawMethod("invalidateRegion", 4, terrainInvalidateRegion)
            .rawMethod("setHeightSource", 1, terrainSetHeightSource)
            .rawMethod("heightAt", 2, [](Value self, std::span<const Value> a) -> Value {
                return terrainHeightAt(self, a, "heightAt");
            })
            .rawMethod("normalAt", 2, terrainNormalAt)
            .rawMethod("elevation", 2, [](Value self, std::span<const Value> a) -> Value {
                return terrainHeightAt(self, a, "elevation");
            })
            .rawMethod("splat", 4, terrainSplat)
            .rawMethod("destroy", 0, [](Value self, std::span<const Value>) -> Value {
                if (auto* c = unwrapTerrain(self); c && c->manager) {
                    c->heightSource.set(ev::undefined());
                    c->hasHeightSource = false;
                    c->manager->clear();
                    c->manager.reset();
                }
                return ev::undefined();
            })
            .install()
            .constructor());

    ns.set(ev::setProperty(ns.get(), "Terrain", ctor.get()));
}

}  // namespace bro::bronze_host
