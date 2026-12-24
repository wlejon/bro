// native_scene_tile_objects.cpp — TileWorld object kinds and placements
// mounted onto `TileWorld` via installTileWorldObjectMethods.

#include "bronze_host/native_scene_internal.h"
#include "scene/nodes/tile_world.h"
#include "broimage/decode.h"
#include <bromesh/api.h>
#include <bromesh/mesh_data.h>
#include <cmath>
#include <string>

namespace bro::bronze_host {
namespace {

HostTileWorldCell* unwrapTW(Value self) {
    return static_cast<HostTileWorldCell*>(g_tileWorldClass.unwrap(self));
}

scene::TileWorld* twOf(Value self) {
    auto* c = unwrapTW(self);
    return (c && c->tileWorld()) ? c->tileWorld() : nullptr;
}

scene::TileWorld::ObjectStyle parseObjectStyle(Value styleVal) {
    scene::TileWorld::ObjectStyle style;
    if (!ev::isObject(styleVal)) return style;
    const ev::Persistent s(styleVal);

    Value colV = ev::getProperty(s.get(), "color");
    if (ev::isObject(colV)) {
        const ev::Persistent col(colV);
        for (uint32_t i = 0; i < 4; ++i) {
            Value el = ev::getElement(col.get(), i);
            if (ev::isNumber(el)) style.color[i] = static_cast<float>(ev::toDouble(el));
        }
    }
    auto num = [&](const char* key, float& out) {
        Value v = ev::getProperty(s.get(), key);
        if (ev::isNumber(v) && std::isfinite(ev::toDouble(v))) out = static_cast<float>(ev::toDouble(v));
    };
    auto flag = [&](const char* key, bool& out) {
        Value v = ev::getProperty(s.get(), key);
        if (ev::isBool(v)) out = ev::toBool(v);
        else if (ev::isNumber(v)) out = ev::toDouble(v) != 0.0;
    };
    auto count = [&](const char* key, int& out) {
        Value v = ev::getProperty(s.get(), key);
        if (ev::isNumber(v) && ev::toDouble(v) >= 1.0) out = satCast<int>(ev::toDouble(v));
    };
    num("roughness", style.roughness);
    num("metallic", style.metallic);
    num("alphaCutoff", style.alphaCutoff);
    flag("doubleSided", style.doubleSided);
    flag("castsShadow", style.castsShadow);
    count("atlasColumns", style.atlasCols);
    count("atlasRows", style.atlasRows);

    Value tex = ev::getProperty(s.get(), "texture");
    if (ev::isString(tex)) {
        broimage::Image img;
        std::string err;
        if (broimage::decode_file(readableAssetPath(ev::toUtf8(tex)), img, &err) &&
            img.width > 0 && img.height > 0) {
            style.texWidth = img.width;
            style.texHeight = img.height;
            style.texPixels = std::move(img.pixels);
        }
    }
    return style;
}

scene::TileWorld::ObjectPlacement parsePlacement(Value optsIn) {
    scene::TileWorld::ObjectPlacement p;
    if (!ev::isObject(optsIn)) return p;
    const ev::Persistent o(optsIn);

    auto numOr = [&](const char* key, float def) {
        Value v = ev::getProperty(o.get(), key);
        return (ev::isNumber(v) && std::isfinite(ev::toDouble(v))) ? static_cast<float>(ev::toDouble(v)) : def;
    };
    p.yaw = numOr("yaw", 0.0f);
    Value scaleV = ev::getProperty(o.get(), "scale");
    p.scale = (ev::isNumber(scaleV) && std::isfinite(ev::toDouble(scaleV)))
                  ? static_cast<float>(ev::toDouble(scaleV))
                  : 1.0f;
    p.yOffset = numOr("yOffset", 0.0f);
    p.offsetX = numOr("offsetX", 0.0f);
    p.offsetZ = numOr("offsetZ", 0.0f);
    Value varV = ev::getProperty(o.get(), "variant");
    if (ev::isNumber(varV)) p.variant = satCast<int32_t>(ev::toDouble(varV));

    Value colV = ev::getProperty(o.get(), "color");
    if (auto ta = ev::typedArrayInfo(colV); ta.data) {
        const size_t n = std::min<size_t>(ta.elementCount, 4);
        for (size_t i = 0; i < n; ++i) {
            double c = 1.0;
            if (ta.elementKind == ev::elements::Float64) c = reinterpret_cast<const double*>(ta.data)[i];
            else if (ta.elementKind == ev::elements::Float32) c = reinterpret_cast<const float*>(ta.data)[i];
            else if (ta.elementKind == ev::elements::Int32) c = reinterpret_cast<const int32_t*>(ta.data)[i];
            if (std::isfinite(c)) p.color[i] = static_cast<float>(c);
        }
    } else if (ev::isObject(colV)) {
        const ev::Persistent col(colV);
        Value lenV = ev::getProperty(col.get(), "length");
        if (ev::isNumber(lenV)) {
            const uint32_t n = std::min<uint32_t>(4u, static_cast<uint32_t>(std::max(0, satCast<int32_t>(ev::toDouble(lenV)))));
            if (n >= 3) {
                for (uint32_t i = 0; i < n; ++i) {
                    Value el = ev::getElement(col.get(), i);
                    if (ev::isNumber(el) && std::isfinite(ev::toDouble(el))) p.color[i] = static_cast<float>(ev::toDouble(el));
                }
            }
        }
    }
    return p;
}

Value addObjectKind(Value self, std::span<const Value> args) {
    auto* w = twOf(self);
    const auto* md = args.empty() ? nullptr : bromesh::api::meshDataOf(args[0]);
    if (!md) return ev::throwTypeError("addObjectKind: mesh is not a Mesh (bro.mesh)");
    if (!w) return ev::fromDouble(-1);
    // Copy MeshData before reading JS `style` in case property access triggers GC.
    bromesh::MeshData meshCopy(*md);
    Value styleVal = args.size() > 1 ? args[1] : ev::undefined();
    return ev::fromDouble(w->addObjectKind(std::move(meshCopy), parseObjectStyle(styleVal)));
}

Value replaceObjectKind(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0]))
        return ev::throwTypeError("bro.tile_world.TileWorld.prototype.replaceObjectKind: kind is required");
    if (args.size() < 2 || ev::isUndefined(args[1]) || ev::isNull(args[1]))
        return ev::throwTypeError("bro.tile_world.TileWorld.prototype.replaceObjectKind: mesh is required");
    auto* w = twOf(self);
    const auto* md = bromesh::api::meshDataOf(args[1]);
    if (!md) return ev::throwTypeError("replaceObjectKind: mesh is not a Mesh (bro.mesh)");
    if (!w) return ev::fromBool(false);
    int32_t kind = satCast<int32_t>(ev::toDouble(args[0]));
    bromesh::MeshData meshCopy(*md);
    if (args.size() < 3 || ev::isUndefined(args[2]) || ev::isNull(args[2])) {
        return ev::fromBool(w->replaceObjectKind(kind, std::move(meshCopy), nullptr));
    }
    const auto style = parseObjectStyle(args[2]);
    return ev::fromBool(w->replaceObjectKind(kind, std::move(meshCopy), &style));
}

Value removeObjectKind(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0]))
        return ev::throwTypeError("bro.tile_world.TileWorld.prototype.removeObjectKind: kind is required");
    auto* w = twOf(self);
    return ev::fromBool(w && w->removeObjectKind(satCast<int32_t>(ev::toDouble(args[0]))));
}

Value hasObjectKind(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0]))
        return ev::throwTypeError("bro.tile_world.TileWorld.prototype.hasObjectKind: kind is required");
    auto* w = twOf(self);
    return ev::fromBool(w && w->hasObjectKind(satCast<int32_t>(ev::toDouble(args[0]))));
}

Value addObject(Value self, std::span<const Value> args) {
    auto* w = twOf(self);
    if (args.size() < 3) return ev::throwTypeError("addObject: expected (kind, x, y, opts)");
    if (!w) return ev::fromDouble(-1);
    const int32_t kind = satCast<int32_t>(ev::toDouble(args[0]));
    const int32_t x = satCast<int32_t>(ev::toDouble(args[1]));
    const int32_t y = satCast<int32_t>(ev::toDouble(args[2]));
    return ev::fromDouble(w->addObject(kind, x, y, parsePlacement(args.size() > 3 ? args[3] : ev::undefined())));
}

Value replaceObject(Value self, std::span<const Value> args) {
    auto* w = twOf(self);
    if (args.size() < 4) return ev::throwTypeError("replaceObject: expected (kind, index, x, y, opts)");
    if (!w) return ev::fromBool(false);
    const int32_t kind = satCast<int32_t>(ev::toDouble(args[0]));
    const int32_t index = satCast<int32_t>(ev::toDouble(args[1]));
    const int32_t x = satCast<int32_t>(ev::toDouble(args[2]));
    const int32_t y = satCast<int32_t>(ev::toDouble(args[3]));
    return ev::fromBool(w->replaceObject(kind, index, x, y, parsePlacement(args.size() > 4 ? args[4] : ev::undefined())));
}

Value removeObject(Value self, std::span<const Value> args) {
    if (args.size() < 2 || ev::isUndefined(args[1]))
        return ev::throwTypeError("bro.tile_world.TileWorld.prototype.removeObject: index is required");
    auto* w = twOf(self);
    if (!w) return ev::fromBool(false);
    return ev::fromBool(w->removeObject(satCast<int32_t>(ev::toDouble(args[0])), satCast<int32_t>(ev::toDouble(args[1]))));
}

}  // namespace

void installTileWorldObjectMethods(ev::ClassBinding<HostTileWorldCell>& cls) {
    cls.rawMethod("addObjectKind", 2, addObjectKind)
       .rawMethod("replaceObjectKind", 3, replaceObjectKind)
       .rawMethod("removeObjectKind", 1, removeObjectKind)
       .rawMethod("hasObjectKind", 1, hasObjectKind)
       .rawMethod("addObject", 4, addObject)
       .rawMethod("replaceObject", 5, replaceObject)
       .rawMethod("removeObject", 2, removeObject);
}

}  // namespace bro::bronze_host
