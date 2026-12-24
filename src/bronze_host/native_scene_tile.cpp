// native_scene_tile.cpp — TileWorld core binding onto `bro.tile_world.TileWorld`
// and `globalThis.TileWorld`.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_values.h"
#include "scene/nodes/tile_world.h"
#include "scene/scene_node.h"
#include "tile/serialize.h"
#include "tile/pathfind.h"
#include "tile/region.h"
#include "util/asset_path.h"
#include "broimage/decode.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace bro::bronze_host {
namespace {

HostTileWorldCell* unwrapTW(Value self) {
    return static_cast<HostTileWorldCell*>(g_tileWorldClass.unwrap(self));
}

scene::TileWorld* twOf(Value self) {
    auto* c = unwrapTW(self);
    return (c && c->tileWorld()) ? c->tileWorld() : nullptr;
}

template <typename IntT>
void readIntSequence(Value vIn, std::vector<IntT>& out, size_t maxLen) {
    out.clear();
    if (auto ta = ev::typedArrayInfo(vIn); ta.data) {
        size_t n = std::min<size_t>(ta.elementCount, maxLen);
        out.resize(n);
        for (size_t i = 0; i < n; ++i) {
            double val = 0.0;
            if (ta.elementKind == ev::elements::Int32) val = reinterpret_cast<const int32_t*>(ta.data)[i];
            else if (ta.elementKind == ev::elements::Uint8 || ta.elementKind == ev::elements::Uint8Clamped)
                val = ta.data[i];
            else if (ta.elementKind == ev::elements::Uint32) val = reinterpret_cast<const uint32_t*>(ta.data)[i];
            else if (ta.elementKind == ev::elements::Float32) val = reinterpret_cast<const float*>(ta.data)[i];
            else if (ta.elementKind == ev::elements::Float64) val = reinterpret_cast<const double*>(ta.data)[i];
            else if (ta.elementKind == ev::elements::Uint16) val = reinterpret_cast<const uint16_t*>(ta.data)[i];
            else if (ta.elementKind == ev::elements::Int16) val = reinterpret_cast<const int16_t*>(ta.data)[i];
            else if (ta.elementKind == ev::elements::Int8) val = reinterpret_cast<const int8_t*>(ta.data)[i];
            out[i] = satCast<IntT>(val);
        }
        return;
    }
    if (auto ab = ev::arrayBufferInfo(vIn); ab.data && sizeof(IntT) == 1) {
        size_t n = std::min<size_t>(ab.byteLength, maxLen);
        out.resize(n);
        std::memcpy(out.data(), ab.data, n);
        return;
    }
    if (!ev::isObject(vIn)) return;
    const ev::Persistent v(vIn);
    Value lenVal = ev::getProperty(v.get(), "length");
    uint32_t len = 0;
    if (ev::isNumber(lenVal) && lengthWithin(ev::toDouble(lenVal), static_cast<uint32_t>(maxLen), len)) {
        out.resize(len);
        for (uint32_t i = 0; i < len; ++i) {
            Value el = ev::getElement(v.get(), i);
            out[i] = ev::isNumber(el) ? satCast<IntT>(ev::toDouble(el)) : 0;
        }
    }
}

scene::TileWorldConfig parseTileConfig(Value optsIn) {
    scene::TileWorldConfig cfg;
    if (!ev::isObject(optsIn)) return cfg;
    const ev::Persistent opts(optsIn);

    auto intOpt = [&](const char* k, int& dst) {
        Value v = ev::getProperty(opts.get(), k);
        if (ev::isNumber(v)) dst = satCast<int>(ev::toDouble(v));
    };
    auto fltOpt = [&](const char* k, float& dst) {
        Value v = ev::getProperty(opts.get(), k);
        if (ev::isNumber(v)) dst = static_cast<float>(ev::toDouble(v));
    };
    intOpt("width", cfg.width);
    intOpt("height", cfg.height);
    fltOpt("cellSize", cfg.cellSize);
    fltOpt("heightStep", cfg.heightStep);
    intOpt("chunkSize", cfg.chunkSize);
    intOpt("baseLevel", cfg.baseLevel);
    fltOpt("aoStrength", cfg.aoStrength);
    intOpt("atlasColumns", cfg.atlasColumns);
    intOpt("atlasRows", cfg.atlasRows);
    intOpt("cliffCell", cfg.cliffCell);
    fltOpt("atlasInset", cfg.atlasInset);

    Value topo = ev::getProperty(opts.get(), "topology");
    if (ev::isString(topo) && ev::toUtf8(topo) == "hex") cfg.topology = tile::Topology::Hex;

    const ev::Persistent layers(ev::getProperty(opts.get(), "layers"));
    if (ev::isObject(layers.get())) {
        Value lenVal = ev::getProperty(layers.get(), "length");
        uint32_t len = 0;
        if (ev::isNumber(lenVal) && lengthWithin(ev::toDouble(lenVal), kMaxHostListLength, len)) {
            std::vector<std::string> names;
            for (uint32_t i = 0; i < len; ++i) {
                Value el = ev::getElement(layers.get(), i);
                if (ev::isString(el)) names.emplace_back(ev::toUtf8(el));
            }
            if (!names.empty()) cfg.layers = std::move(names);
        }
    }

    std::vector<float> originV;
    if (readFloatVector(ev::getProperty(opts.get(), "origin"), originV) && originV.size() >= 3) {
        cfg.origin = {originV[0], originV[1], originV[2]};
    }

    readFloatVector(ev::getProperty(opts.get(), "palette"), cfg.palette);

    Value atlas = ev::getProperty(opts.get(), "atlas");
    if (ev::isString(atlas)) {
        broimage::Image img;
        std::string err;
        if (broimage::decode_file(readableAssetPath(ev::toUtf8(atlas)), img, &err) &&
            img.width > 0 && img.height > 0) {
            cfg.atlasWidth = img.width;
            cfg.atlasHeight = img.height;
            cfg.atlasPixels = std::move(img.pixels);
        }
    } else {
        Value px = ev::getProperty(opts.get(), "atlasPixels");
        readIntSequence(px, cfg.atlasPixels, static_cast<size_t>(kMaxHostBufferBytes));
        if (!cfg.atlasPixels.empty()) {
            Value aw = ev::getProperty(opts.get(), "atlasWidth");
            Value ah = ev::getProperty(opts.get(), "atlasHeight");
            cfg.atlasWidth = ev::isNumber(aw) ? satCast<int>(ev::toDouble(aw)) : 0;
            cfg.atlasHeight = ev::isNumber(ah) ? satCast<int>(ev::toDouble(ah)) : 0;
        }
    }

    readIntSequence(ev::getProperty(opts.get(), "tileAtlas"), cfg.tileAtlas, kMaxHostListLength);

    const ev::Persistent autos(ev::getProperty(opts.get(), "autotiles"));
    if (ev::isObject(autos.get())) {
        Value lenVal = ev::getProperty(autos.get(), "length");
        uint32_t len = 0;
        if (ev::isNumber(lenVal) && lengthWithin(ev::toDouble(lenVal), kMaxHostListLength, len)) {
            for (uint32_t i = 0; i < len; ++i) {
                const ev::Persistent e(ev::getElement(autos.get(), i));
                if (!ev::isObject(e.get())) continue;
                scene::TileWorldConfig::AutotileRule rule;
                Value idVal = ev::getProperty(e.get(), "id");
                if (ev::isNumber(idVal)) rule.id = satCast<uint16_t>(ev::toDouble(idVal));
                Value lVal = ev::getProperty(e.get(), "layer");
                if (ev::isNumber(lVal)) rule.layer = satCast<int>(ev::toDouble(lVal));
                Value mode = ev::getProperty(e.get(), "mode");
                if (ev::isString(mode)) {
                    std::string m = ev::toUtf8(mode);
                    if (m == "edge") rule.mode = scene::TileWorldConfig::AutotileMode::Edge;
                    else if (m == "wang") rule.mode = scene::TileWorldConfig::AutotileMode::Wang;
                    else rule.mode = scene::TileWorldConfig::AutotileMode::Blob47;
                }
                Value famv = ev::getProperty(e.get(), "family");
                if (ev::isString(famv) && ev::toUtf8(famv) == "nonEmpty") {
                    rule.family = scene::TileWorldConfig::AutotileFamily::NonEmpty;
                }
                readIntSequence(ev::getProperty(e.get(), "cells"), rule.cells, kMaxHostListLength);
                cfg.autotiles.push_back(std::move(rule));
            }
        }
    }

    const ev::Persistent ovs(ev::getProperty(opts.get(), "overlays"));
    if (ev::isObject(ovs.get())) {
        Value lenVal = ev::getProperty(ovs.get(), "length");
        uint32_t len = 0;
        if (ev::isNumber(lenVal) && lengthWithin(ev::toDouble(lenVal), kMaxHostListLength, len)) {
            cfg.overlays.resize(len);
            for (uint32_t i = 0; i < len; ++i) {
                const ev::Persistent e(ev::getElement(ovs.get(), i));
                if (!ev::isObject(e.get())) continue;
                Value op = ev::getProperty(e.get(), "opacity");
                if (ev::isNumber(op)) cfg.overlays[i].opacity = static_cast<float>(ev::toDouble(op));
                Value ac = ev::getProperty(e.get(), "alphaCutoff");
                if (ev::isNumber(ac)) cfg.overlays[i].alphaCutoff = static_cast<float>(ev::toDouble(ac));
            }
        }
    }

    const ev::Persistent anims(ev::getProperty(opts.get(), "animations"));
    if (ev::isObject(anims.get())) {
        Value lenVal = ev::getProperty(anims.get(), "length");
        uint32_t len = 0;
        if (ev::isNumber(lenVal) && lengthWithin(ev::toDouble(lenVal), kMaxHostListLength, len)) {
            for (uint32_t i = 0; i < len; ++i) {
                const ev::Persistent e(ev::getElement(anims.get(), i));
                if (!ev::isObject(e.get())) continue;
                scene::TileWorldConfig::TileAnimation an;
                Value idVal = ev::getProperty(e.get(), "id");
                if (ev::isNumber(idVal)) an.id = satCast<uint16_t>(ev::toDouble(idVal));
                Value fpsVal = ev::getProperty(e.get(), "fps");
                an.fps = ev::isNumber(fpsVal) ? static_cast<float>(ev::toDouble(fpsVal)) : 4.0f;
                readIntSequence(ev::getProperty(e.get(), "frames"), an.frames, kMaxHostListLength);
                cfg.animations.push_back(std::move(an));
            }
        }
    }
    return cfg;
}

bool validateTileConfig(const scene::TileWorldConfig& cfg) {
    if (cfg.width < 1 || cfg.height < 1) return false;
    if (cfg.width > 16384 || cfg.height > 16384) return false;
    if (static_cast<int64_t>(cfg.width) * static_cast<int64_t>(cfg.height) > 16777216LL) return false;
    return cfg.chunkSize >= 1;
}

bool requireArgs(std::span<const Value> args, std::initializer_list<const char*> names, const char* method) {
    size_t i = 0;
    for (const char* name : names) {
        if (i >= args.size() || ev::isUndefined(args[i])) {
            ev::throwTypeError(std::string("bro.tile_world.TileWorld.prototype.") + method + ": " + name + " is required");
            return false;
        }
        ++i;
    }
    return true;
}

Value twPickTile(Value self, std::span<const Value> args) {
    if (!requireArgs(args, {"worldX", "worldZ"}, "pickTile")) return ev::undefined();
    auto* w = twOf(self);
    if (!w) return ev::null();
    const double wx = ev::toDouble(args[0]);
    const double wz = ev::toDouble(args[1]);
    int outX = 0, outY = 0;
    if (!w->worldToCell(static_cast<float>(wx), static_cast<float>(wz), outX, outY)) return ev::null();
    float outYPos = 0.0f;
    w->sampleHeight(static_cast<float>(wx), static_cast<float>(wz), outYPos);

    ev::ObjectBuilder res;
    res.set("tileX", outX);
    res.set("tileY", outY);
    res.set("layer", 0);
    res.set("tileId", static_cast<int32_t>(w->tile(outX, outY, 0)));
    ev::ArrayBuilder pos;
    pos.push(ev::fromDouble(wx));
    pos.push(ev::fromDouble(outYPos));
    pos.push(ev::fromDouble(wz));
    res.set("worldPosition", pos.get());
    return res.get();
}

Value twFindPath(Value self, std::span<const Value> args) {
    if (!requireArgs(args, {"startX", "startY", "endX", "endY"}, "findPath")) return ev::undefined();
    auto* w = twOf(self);
    const int32_t sx = satCast<int32_t>(ev::toDouble(args[0]));
    const int32_t sy = satCast<int32_t>(ev::toDouble(args[1]));
    const int32_t ex = satCast<int32_t>(ev::toDouble(args[2]));
    const int32_t ey = satCast<int32_t>(ev::toDouble(args[3]));

    uint32_t blockMask = 0;
    bool allowDiag = false;
    std::vector<float> costs;
    if (args.size() > 4 && ev::isObject(args[4])) {
        const ev::Persistent opts(args[4]);
        Value bm = ev::getProperty(opts.get(), "blockMask");
        if (ev::isNumber(bm)) blockMask = static_cast<uint32_t>(static_cast<int64_t>(ev::toDouble(bm)));
        Value ad = ev::getProperty(opts.get(), "allowDiagonal");
        if (ev::isBool(ad)) allowDiag = ev::toBool(ad);
        readFloatVector(ev::getProperty(opts.get(), "costs"), costs);
    }

    std::vector<bro::tile::Cell> path;
    if (w && w->grid()) {
        bro::tile::PassFn pass = [blockMask](const bro::tile::TileGrid& g, bro::tile::Cell cell) {
            if (g.tile(0, cell) == 0) return false;
            if (blockMask != 0 && (g.flags(cell) & blockMask) != 0) return false;
            return true;
        };
        bro::tile::CostFn costFn = nullptr;
        if (!costs.empty()) {
            costFn = [&costs](const bro::tile::TileGrid& g, bro::tile::Cell, bro::tile::Cell to) -> float {
                uint32_t tid = g.tile(0, to);
                return tid < costs.size() ? std::max(1.0f, costs[tid]) : 1.0f;
            };
        }
        path = bro::tile::aStar(*w->grid(), {sx, sy}, {ex, ey}, pass, costFn,
                                allowDiag ? bro::tile::Conn::Vertex : bro::tile::Conn::Edge);
    }

    ev::ObjectBuilder arr(hostArrayOf(path.size(), [&path](size_t i) {
        ev::ObjectBuilder cell;
        cell.set("x", path[i].x);
        cell.set("y", path[i].y);
        return cell.get();
    }));
    arr.set("reachable", !path.empty());
    arr.set("totalCost", path.empty() ? 0.0 : static_cast<double>(path.size() - 1));
    return arr.get();
}

Value twComputeRegions(Value self, std::span<const Value> args) {
    if (!requireArgs(args, {"layer"}, "computeRegions")) return ev::undefined();
    auto* w = twOf(self);
    if (!w || !w->grid()) return makeEmptyArray();
    int32_t layer = satCast<int32_t>(ev::toDouble(args[0]));
    auto comps = bro::tile::components(*w->grid(), [layer](const bro::tile::TileGrid& g, bro::tile::Cell c) {
        return g.tile(layer, c) != 0;
    }, bro::tile::Conn::Edge);

    return hostArrayOf(comps.size(), [&comps](size_t i) {
        const auto& comp = comps[i];
        ev::ObjectBuilder reg;
        reg.set("regionId", static_cast<int32_t>(i));
        reg.set("tiles", hostArrayOf(comp.size(), [&comp](size_t j) {
            ev::ArrayBuilder pair;
            pair.push(ev::fromDouble(comp[j].x));
            pair.push(ev::fromDouble(comp[j].y));
            return pair.get();
        }));
        reg.set("area", static_cast<int32_t>(comp.size()));
        return reg.get();
    });
}

Value twRaycastCell(Value self, std::span<const Value> args) {
    auto* w = twOf(self);
    std::vector<float> orig, dir;
    if (args.size() < 2 || !readFloatVector(args[0], orig) || orig.size() < 3 ||
        !readFloatVector(args[1], dir) || dir.size() < 3) {
        return ev::throwTypeError("raycastCell: origin and direction are [x, y, z]");
    }
    if (!w) return ev::null();
    float maxDist = (args.size() > 2 && !ev::isUndefined(args[2]))
                        ? static_cast<float>(ev::toDouble(args[2]))
                        : 1e6f;
    auto hit = w->raycastCell({orig[0], orig[1], orig[2]}, {dir[0], dir[1], dir[2]}, maxDist);
    if (!hit.hit) return ev::null();

    ev::ObjectBuilder res;
    res.set("x", hit.x);
    res.set("y", hit.y);
    res.set("distance", hit.distance);
    res.set("side", hit.side);
    ev::ArrayBuilder cell;
    cell.push(ev::fromDouble(hit.x));
    cell.push(ev::fromDouble(hit.y));
    res.set("cell", cell.get());
    ev::ArrayBuilder pt;
    pt.push(ev::fromDouble(hit.point[0]));
    pt.push(ev::fromDouble(hit.point[1]));
    pt.push(ev::fromDouble(hit.point[2]));
    res.set("point", pt.get());
    return res.get();
}

Value twSyncNavGrid(Value self, std::span<const Value> args) {
    auto* tw = twOf(self);
    if (!tw || args.empty() || !ev::isObject(args[0])) return ev::fromDouble(0);
    const ev::Persistent ng(args[0]);
    const ev::Persistent addFn(ev::getProperty(ng.get(), "addObstacle"));
    if (!ev::isFunction(addFn.get())) return ev::fromDouble(0);

    uint32_t mask = 0;
    double padding = 0.0;
    if (args.size() > 1 && ev::isObject(args[1])) {
        const ev::Persistent opts(args[1]);
        Value bm = ev::getProperty(opts.get(), "blockMask");
        if (ev::isNumber(bm)) mask = static_cast<uint32_t>(static_cast<int64_t>(ev::toDouble(bm)));
        Value pad = ev::getProperty(opts.get(), "padding");
        if (ev::isNumber(pad)) padding = ev::toDouble(pad);
    }

    int32_t blocked = 0;
    const int w = tw->width();
    const int h = tw->height();
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (!tw->isWalkable(x, y, mask)) {
                float px = 0.f, pz = 0.f;
                tw->cellCenterWorldXZ(x, y, px, pz);
                ev::ObjectBuilder box;
                box.set("cx", px);
                box.set("cz", pz);
                box.set("hw", 0.49);
                box.set("hd", 0.49);
                Value callArgs[2] = {box.get(), ev::fromDouble(padding)};
                ev::call(addFn.get(), ng.get(), std::span<const Value>(callArgs, 2));
                ++blocked;
            }
        }
    }
    return ev::fromDouble(blocked);
}

Value twToNavGrid(Value self, std::span<const Value> args) {
    const ev::Persistent selfP(self);
    const ev::Persistent optsP(args.empty() ? ev::undefined() : args[0]);
    auto* tw = twOf(selfP.get());
    if (!tw) return ev::null();

    auto broG = ev::globalValue("bro");
    if (!broG.found || !ev::isObject(broG.value)) return ev::null();
    const ev::Persistent ai(ev::getProperty(broG.value, "ai"));
    if (!ev::isObject(ai.get())) return ev::null();
    const ev::Persistent game(ev::getProperty(ai.get(), "game"));
    if (!ev::isObject(game.get())) return ev::null();
    const ev::Persistent createFn(ev::getProperty(game.get(), "createNavGrid"));
    if (!ev::isFunction(createFn.get())) return ev::null();

    float minX = 0, minZ = 0, maxX = 0, maxZ = 0;
    tw->worldBounds(minX, minZ, maxX, maxZ);
    ev::ObjectBuilder desc;
    desc.set("minX", minX);
    desc.set("minZ", minZ);
    desc.set("maxX", maxX);
    desc.set("maxZ", maxZ);
    desc.set("cellSize", 1.0);
    Value arg = desc.get();
    auto ngRes = ev::call(createFn.get(), game.get(), std::span<const Value>(&arg, 1));
    if (ngRes.thrown || !ev::isObject(ngRes.value)) return ev::null();

    const ev::Persistent ng(ngRes.value);
    Value syncArgs[2] = {ng.get(), optsP.get()};
    twSyncNavGrid(selfP.get(), std::span<const Value>(syncArgs, 2));
    return ng.get();
}

Value twLoad(Value self, std::span<const Value> args) {
    if (!requireArgs(args, {"data"}, "load")) return ev::undefined();
    auto* w = twOf(self);
    if (!w) return ev::fromBool(false);

    std::vector<uint8_t> bytes;
    if (auto ta = ev::typedArrayInfo(args[0]); ta.data && ta.byteLength > 0) {
        bytes.assign(ta.data, ta.data + ta.byteLength);
    } else if (auto ab = ev::arrayBufferInfo(args[0]); ab.data && ab.byteLength > 0) {
        bytes.assign(ab.data, ab.data + ab.byteLength);
    }
    else if (!ev::typedArrayInfo(args[0]).data) {
        return ev::throwTypeError("load: expected the bytes save() gave, a typed array or an ArrayBuffer");
    }
    auto grid = bro::tile::deserialize(bytes);
    if (!grid) return ev::fromBool(false);
    w->loadGrid(std::move(*grid));
    return ev::fromBool(true);
}

Value twSetShadeMap(Value self, std::span<const Value> args) {
    auto* w = twOf(self);
    if (!w || args.empty() || ev::isNull(args[0]) || ev::isUndefined(args[0])) return ev::undefined();
    if (auto ta = ev::typedArrayInfo(args[0]); ta.data) {
        if (ta.elementKind == ev::elements::Float32) {
            w->setShadeMap(reinterpret_cast<const float*>(ta.data), static_cast<uint32_t>(ta.elementCount));
            return ev::undefined();
        }
        if (ta.elementKind == ev::elements::Uint8) {
            w->setShadeMap(ta.data, static_cast<uint32_t>(ta.elementCount));
            return ev::undefined();
        }
    }
    std::vector<float> vals;
    if (!readFloatVector(args[0], vals) || vals.empty())
        return ev::throwTypeError("setShadeMap: expected a Float32Array, Uint8Array or array of numbers");
    w->setShadeMap(vals.data(), static_cast<uint32_t>(vals.size()));
    return ev::undefined();
}

}  // namespace

Value createTileWorldValue(scene::SceneGraph* g, Value opts) {
    if (!g) return ev::null();
    scene::TileWorldConfig cfg = parseTileConfig(opts);
    if (!validateTileConfig(cfg)) return ev::null();
    auto cell = std::make_unique<HostTileWorldCell>();
    cell->token = g->livenessToken();
    cell->world = std::make_unique<scene::TileWorld>(*g);
    cell->world->configure(std::move(cfg));
    return g_tileWorldClass.createInstance(std::move(cell));
}

void installTileWorldApi(Value broRoot) {
    ev::Persistent ns(ensureBroSubNamespace(broRoot, "tile_world"));

    auto cls = ev::bindClass<HostTileWorldCell>(true);
    cls.rawCtor(0, [](Value, std::span<const Value>) -> Value {
            return ev::throwTypeError(
                "bro.tile_world.TileWorld is not constructible: instances come from the natives that return one");
        })
       .rawProp("node", [](Value self, std::span<const Value>) -> Value {
            auto* c = unwrapTW(self);
            if (!c || !c->tileWorld()) return ev::null();
            return wrapSceneNodeValue(c->tileWorld()->rootNode(), c->graph());
        })
       .rawProp("width", [](Value self, std::span<const Value>) -> Value {
            auto* w = twOf(self);
            return ev::fromDouble(w ? w->width() : 0);
        })
       .rawProp("height", [](Value self, std::span<const Value>) -> Value {
            auto* w = twOf(self);
            return ev::fromDouble(w ? w->height() : 0);
        })
       .rawProp("chunkCount", [](Value self, std::span<const Value>) -> Value {
            auto* w = twOf(self);
            return ev::fromDouble(w ? w->chunkCount() : 0);
        })
       .rawProp("chunks", [](Value self, std::span<const Value>) -> Value {
            auto* w = twOf(self);
            return ev::fromDouble(w ? w->chunkCount() : 0);
        })
       .rawProp("vertexCount", [](Value self, std::span<const Value>) -> Value {
            auto* w = twOf(self);
            return ev::fromDouble(w ? w->totalVertices() : 0);
        })
       .rawProp("triangleCount", [](Value self, std::span<const Value>) -> Value {
            auto* w = twOf(self);
            return ev::fromDouble(w ? w->totalTriangles() : 0);
        })
       .rawMethod("setTile", 4, [](Value self, std::span<const Value> a) -> Value {
            if (auto* w = twOf(self); w && a.size() >= 3) {
                int32_t layer = (a.size() > 3 && !ev::isUndefined(a[3])) ? satCast<int32_t>(ev::toDouble(a[3])) : 0;
                w->setTile(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])),
                           static_cast<uint16_t>(satCast<int32_t>(ev::toDouble(a[2]))), layer);
            }
            return ev::undefined();
        })
       .rawMethod("getTile", 3, [](Value self, std::span<const Value> a) -> Value {
            auto* w = twOf(self);
            if (!w || a.size() < 2) return ev::fromDouble(0);
            int32_t layer = (a.size() > 2 && !ev::isUndefined(a[2])) ? satCast<int32_t>(ev::toDouble(a[2])) : 0;
            return ev::fromDouble(w->tile(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])), layer));
        })
       .rawMethod("fillTile", 6, [](Value self, std::span<const Value> a) -> Value {
            if (auto* w = twOf(self); w && a.size() >= 5) {
                int32_t layer = (a.size() > 5 && !ev::isUndefined(a[5])) ? satCast<int32_t>(ev::toDouble(a[5])) : 0;
                w->fillTile(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])),
                            satCast<int32_t>(ev::toDouble(a[2])), satCast<int32_t>(ev::toDouble(a[3])),
                            static_cast<uint16_t>(satCast<int32_t>(ev::toDouble(a[4]))), layer);
            }
            return ev::undefined();
        })
       .rawMethod("fillRect", 6, [](Value self, std::span<const Value> a) -> Value {
            if (auto* w = twOf(self); w && a.size() >= 6) {
                int32_t layer = satCast<int32_t>(ev::toDouble(a[0]));
                int32_t x = satCast<int32_t>(ev::toDouble(a[1]));
                int32_t y = satCast<int32_t>(ev::toDouble(a[2]));
                int32_t rw = satCast<int32_t>(ev::toDouble(a[3]));
                int32_t rh = satCast<int32_t>(ev::toDouble(a[4]));
                int32_t tileId = satCast<int32_t>(ev::toDouble(a[5]));
                if (rw > 0 && rh > 0) {
                    auto farEdge = [](int32_t o, int32_t n) {
                        return static_cast<int32_t>(std::min<int64_t>(int64_t{o} + n - 1, std::numeric_limits<int32_t>::max()));
                    };
                    w->fillTile(x, y, farEdge(x, rw), farEdge(y, rh), static_cast<uint16_t>(tileId), layer);
                }
            }
            return ev::undefined();
        })
       .rawMethod("setElevation", 3, [](Value self, std::span<const Value> a) -> Value {
            if (auto* w = twOf(self); w && a.size() >= 3)
                w->setElevation(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])),
                                satCast<int32_t>(ev::toDouble(a[2])));
            return ev::undefined();
        })
       .rawMethod("getElevation", 2, [](Value self, std::span<const Value> a) -> Value {
            auto* w = twOf(self);
            return ev::fromDouble((w && a.size() >= 2)
                ? w->elevation(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1]))) : 0);
        })
       .rawMethod("fillElevation", 5, [](Value self, std::span<const Value> a) -> Value {
            if (auto* w = twOf(self); w && a.size() >= 5)
                w->fillElevation(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])),
                                 satCast<int32_t>(ev::toDouble(a[2])), satCast<int32_t>(ev::toDouble(a[3])),
                                 satCast<int32_t>(ev::toDouble(a[4])));
            return ev::undefined();
        })
       .rawMethod("setFlag", 4, [](Value self, std::span<const Value> a) -> Value {
            if (auto* w = twOf(self); w && a.size() >= 3)
                w->setFlag(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])),
                           static_cast<uint32_t>(static_cast<int64_t>(ev::toDouble(a[2]))),
                           a.size() > 3 ? ev::toBool(a[3]) : false);
            return ev::undefined();
        })
       .rawMethod("hasFlag", 3, [](Value self, std::span<const Value> a) -> Value {
            auto* w = twOf(self);
            return ev::fromBool(w && a.size() >= 3 &&
                w->hasFlag(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])),
                           static_cast<uint32_t>(static_cast<int64_t>(ev::toDouble(a[2])))));
        })
       .rawMethod("setTint", 6, [](Value self, std::span<const Value> a) -> Value {
            if (auto* w = twOf(self); w && a.size() >= 5) {
                float alpha = (a.size() > 5 && !ev::isUndefined(a[5])) ? static_cast<float>(ev::toDouble(a[5])) : 1.0f;
                w->setTint(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])),
                           static_cast<float>(ev::toDouble(a[2])), static_cast<float>(ev::toDouble(a[3])),
                           static_cast<float>(ev::toDouble(a[4])), alpha);
            }
            return ev::undefined();
        })
       .rawMethod("fillTint", 8, [](Value self, std::span<const Value> a) -> Value {
            if (auto* w = twOf(self); w && a.size() >= 7) {
                float alpha = (a.size() > 7 && !ev::isUndefined(a[7])) ? static_cast<float>(ev::toDouble(a[7])) : 1.0f;
                w->fillTint(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])),
                            satCast<int32_t>(ev::toDouble(a[2])), satCast<int32_t>(ev::toDouble(a[3])),
                            static_cast<float>(ev::toDouble(a[4])), static_cast<float>(ev::toDouble(a[5])),
                            static_cast<float>(ev::toDouble(a[6])), alpha);
            }
            return ev::undefined();
        })
       .rawMethod("getTint", 2, [](Value self, std::span<const Value> a) -> Value {
            auto* w = twOf(self);
            uint32_t packed = 0xFFFFFFFFu;
            if (w && a.size() >= 2)
                packed = w->tintAt(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])));
            ev::ObjectBuilder res;
            res.set("r", ((packed >> 24) & 0xFF) / 255.0);
            res.set("g", ((packed >> 16) & 0xFF) / 255.0);
            res.set("b", ((packed >>  8) & 0xFF) / 255.0);
            res.set("a", ( packed        & 0xFF) / 255.0);
            return res.get();
        })
       .rawMethod("worldToCell", 2, [](Value self, std::span<const Value> a) -> Value {
            auto* w = twOf(self);
            if (!w || a.size() < 2) return ev::null();
            int cx = 0, cy = 0;
            if (!w->worldToCell(static_cast<float>(ev::toDouble(a[0])), static_cast<float>(ev::toDouble(a[1])), cx, cy))
                return ev::null();
            ev::ObjectBuilder res;
            res.set("x", cx);
            res.set("y", cy);
            return res.get();
        })
       .rawMethod("cellCenterWorldXZ", 2, [](Value self, std::span<const Value> a) -> Value {
            auto* w = twOf(self);
            if (!w || a.size() < 2) return ev::null();
            float px = 0, pz = 0;
            w->cellCenterWorldXZ(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])), px, pz);
            ev::ObjectBuilder res;
            res.set("x", px);
            res.set("z", pz);
            return res.get();
        })
       .rawMethod("worldBounds", 0, [](Value self, std::span<const Value>) -> Value {
            auto* w = twOf(self);
            if (!w) return ev::null();
            float minX = 0, minZ = 0, maxX = 0, maxZ = 0;
            w->worldBounds(minX, minZ, maxX, maxZ);
            ev::ObjectBuilder res;
            res.set("minX", minX);
            res.set("minZ", minZ);
            res.set("maxX", maxX);
            res.set("maxZ", maxZ);
            return res.get();
        })
       .rawMethod("sampleHeight", 2, [](Value self, std::span<const Value> a) -> Value {
            auto* w = twOf(self);
            if (!w || a.size() < 2) return ev::null();
            float y = 0;
            if (!w->sampleHeight(static_cast<float>(ev::toDouble(a[0])), static_cast<float>(ev::toDouble(a[1])), y))
                return ev::null();
            return ev::fromDouble(y);
        })
       .rawMethod("raycastCell", 3, twRaycastCell)
       .rawMethod("isWalkable", 3, [](Value self, std::span<const Value> a) -> Value {
            auto* w = twOf(self);
            if (!w || a.size() < 2) return ev::fromBool(false);
            uint32_t mask = (a.size() > 2 && ev::isNumber(a[2]))
                                ? static_cast<uint32_t>(static_cast<int64_t>(ev::toDouble(a[2])))
                                : 0;
            return ev::fromBool(w->isWalkable(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])), mask));
        })
       .rawMethod("toNavGrid", 1, twToNavGrid)
       .rawMethod("syncNavGrid", 2, twSyncNavGrid)
       .rawMethod("clearLayer", 1, [](Value self, std::span<const Value> a) -> Value {
            if (!requireArgs(a, {"layer"}, "clearLayer")) return ev::undefined();
            if (auto* w = twOf(self)) {
                w->fillTile(0, 0, w->width() - 1, w->height() - 1, 0, satCast<int32_t>(ev::toDouble(a[0])));
            }
            return ev::undefined();
        })
       .rawMethod("pickTile", 2, twPickTile)
       .rawMethod("findPath", 5, twFindPath)
       .rawMethod("computeRegions", 1, twComputeRegions)
       .rawMethod("setOrigin", 3, [](Value self, std::span<const Value> a) -> Value {
            if (!requireArgs(a, {"x", "y", "z"}, "setOrigin")) return ev::undefined();
            if (auto* w = twOf(self)) {
                w->setOrigin(static_cast<float>(ev::toDouble(a[0])),
                             static_cast<float>(ev::toDouble(a[1])),
                             static_cast<float>(ev::toDouble(a[2])));
            }
            return ev::undefined();
        })
       .rawMethod("advance", 1, [](Value self, std::span<const Value> a) -> Value {
            if (!requireArgs(a, {"dtMs"}, "advance")) return ev::undefined();
            auto* w = twOf(self);
            return ev::fromBool(w && w->advance(ev::toDouble(a[0])));
        })
       .rawMethod("clearObjects", 1, [](Value self, std::span<const Value> a) -> Value {
            if (auto* w = twOf(self)) {
                w->clearObjects((!a.empty() && !ev::isUndefined(a[0])) ? satCast<int32_t>(ev::toDouble(a[0])) : -1);
            }
            return ev::undefined();
        })
       .rawMethod("objectCount", 1, [](Value self, std::span<const Value> a) -> Value {
            if (!requireArgs(a, {"kind"}, "objectCount")) return ev::undefined();
            auto* w = twOf(self);
            return ev::fromDouble(w ? w->objectCount(satCast<int32_t>(ev::toDouble(a[0]))) : 0);
        })
       .rawMethod("rebuildObjects", 0, [](Value self, std::span<const Value>) -> Value {
            if (auto* w = twOf(self)) w->rebuildObjects();
            return ev::undefined();
        })
       .rawMethod("rebuild", 0, [](Value self, std::span<const Value>) -> Value {
            if (auto* w = twOf(self)) w->rebuildDirty();
            return ev::undefined();
        })
       .rawMethod("rebuildAll", 0, [](Value self, std::span<const Value>) -> Value {
            if (auto* w = twOf(self)) w->rebuildAll();
            return ev::undefined();
        })
       .rawMethod("configure", 1, [](Value self, std::span<const Value> a) -> Value {
            const ev::Persistent selfP(self);
            if (auto* w = twOf(selfP.get()); w && !a.empty() && ev::isObject(a[0])) {
                scene::TileWorldConfig cfg = parseTileConfig(a[0]);
                if (validateTileConfig(cfg)) w->configure(std::move(cfg));
            }
            return selfP.get();
        })
       .rawMethod("save", 0, [](Value self, std::span<const Value>) -> Value {
            auto* w = twOf(self);
            if (!w || !w->grid()) return makeUint8Array(nullptr, 0);
            return makeUint8Array(bro::tile::serialize(*w->grid()));
        })
       .rawMethod("load", 1, twLoad)
       .rawMethod("setShade", 3, [](Value self, std::span<const Value> a) -> Value {
            if (auto* w = twOf(self); w && a.size() >= 3) {
                w->setShade(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])),
                            static_cast<float>(ev::toDouble(a[2])));
            }
            return ev::undefined();
        })
       .rawMethod("fillShade", 5, [](Value self, std::span<const Value> a) -> Value {
            if (auto* w = twOf(self); w && a.size() >= 5) {
                w->fillShade(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1])),
                             satCast<int32_t>(ev::toDouble(a[2])), satCast<int32_t>(ev::toDouble(a[3])),
                             static_cast<float>(ev::toDouble(a[4])));
            }
            return ev::undefined();
        })
       .rawMethod("setShadeMap", 1, twSetShadeMap)
       .rawMethod("getShade", 2, [](Value self, std::span<const Value> a) -> Value {
            auto* w = twOf(self);
            return ev::fromDouble((w && a.size() >= 2)
                ? w->shadeAt(satCast<int32_t>(ev::toDouble(a[0])), satCast<int32_t>(ev::toDouble(a[1]))) : 1.0);
        })
       .rawMethod("destroy", 0, [](Value self, std::span<const Value>) -> Value {
            if (auto* c = unwrapTW(self); c && c->world) {
                c->world->clear();
                c->world.reset();
            }
            return ev::undefined();
        });

    installTileWorldObjectMethods(cls);
    installTileWorldOpsMethods(cls);

    ev::Persistent ctor(cls.install().constructor());
    ns.set(ev::setProperty(ns.get(), "TileWorld", ctor.get()));
}

}  // namespace bro::bronze_host
