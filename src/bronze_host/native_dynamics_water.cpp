// bro.dynamics' water: World.setWater, setSkin and how high it stands (docs/dynamics-api.js).
#include "bronze_host/native_dynamics_internal.h"

#include <cmath>
#include <cstdint>
#include <vector>

namespace bro::bronze_host::dynamics_detail {

namespace ev = bronze::embed;
using bro::dynamics::World;

void HostDynamicsWorld::setWater(ev::Value o) {
    World::Water water;
    if (!ev::isNull(o) && !ev::isUndefined(o)) {
        if (!ev::isObject(o)) ev::throwTypeError("bro.dynamics: setWater: an object, or null for none");
        ev::Persistent op(o);
        water.height = readNumProp(op.get(), "height", 0);
        water.density = readNumProp(op.get(), "density", 1000);
        readVec3d(ev::getProperty(op.get(), "flow"), water.flow);
        ev::Persistent list(ev::getProperty(op.get(), "waves"));
        const bool given = !ev::isUndefined(list.get()) && !ev::isNull(list.get());
        if (given && !ev::isArray(list.get())) ev::throwTypeError("bro.dynamics: setWater: waves is an array of { length, height, toward, phase }");
        const auto many = given ? static_cast<std::uint32_t>(ev::toDouble(ev::getProperty(list.get(), "length"))) : 0u;
        if (many > 64) ev::throwRangeError("bro.dynamics: setWater: 64 waves at most");
        double all = water.height + water.flow[0] + water.flow[1] + water.flow[2];
        for (std::uint32_t i = 0; i < many; i++) {
            ev::Persistent one(ev::getElement(list.get(), i));
            if (!ev::isObject(one.get())) ev::throwTypeError("bro.dynamics: setWater: a wave is { length, height, toward, phase }");
            World::Wave w;
            w.length = readNumProp(one.get(), "length", w.length);
            w.height = readNumProp(one.get(), "height", w.height);
            w.phase = readNumProp(one.get(), "phase", 0);
            if (const ev::Value t = ev::getProperty(one.get(), "toward"); !ev::isUndefined(t)) {
                const std::vector<float> to = readF32List(t, "setWater");
                if (to.size() != 2) ev::throwRangeError("bro.dynamics: setWater: a wave goes toward [x, z]");
                w.toward[0] = to[0];
                w.toward[1] = to[1];
            }
            if (!(w.length > 0) || !(w.height >= 0) || !(std::abs(w.toward[0]) + std::abs(w.toward[1]) > 0))
                ev::throwRangeError("bro.dynamics: setWater: a wave's length is over 0, its height 0 or more, and it goes somewhere");
            all += w.length + w.height + w.toward[0] + w.toward[1] + w.phase;
            water.waves.push_back(w);
        }
        ev::Persistent wakes(ev::getProperty(op.get(), "wakes"));
        if (!ev::isUndefined(wakes.get()) && !ev::isNull(wakes.get())) {
            if (!ev::isObject(wakes.get())) ev::throwTypeError("bro.dynamics: setWater: wakes is { size, cell, at, follow }");
            water.wakes.size = readNumProp(wakes.get(), "size", 64);
            water.wakes.cell = readNumProp(wakes.get(), "cell", water.wakes.cell);
            const double follow = readNumProp(wakes.get(), "follow", -1);
            if (follow >= 0) water.wakes.follow = static_cast<std::uint32_t>(follow);
            if (const ev::Value a = ev::getProperty(wakes.get(), "at"); !ev::isUndefined(a)) {
                const std::vector<float> xz = readF32List(a, "setWater");
                if (xz.size() != 2) ev::throwRangeError("bro.dynamics: setWater: wakes: at is [x, z]");
                water.wakes.at[0] = xz[0];
                water.wakes.at[1] = xz[1];
            }
            if (!(water.wakes.size > 0) || !(water.wakes.cell > 0) || water.wakes.size / water.wakes.cell > 1024)
                ev::throwRangeError("bro.dynamics: setWater: wakes: size and cell are over 0, the size at most 1024 cells");
            all += water.wakes.size + water.wakes.cell + water.wakes.at[0] + water.wakes.at[1];
        }
        if (!std::isfinite(all) || !(water.density > 0) || !std::isfinite(water.density))
            ev::throwRangeError("bro.dynamics: setWater: its numbers are finite, density over 0");
    }
    if (World* w = worldOf(worldId)) w->setWater(water);
}

double HostDynamicsWorld::waterHeight(double x, double z) {
    const World* w = worldOf(worldId);
    return w ? w->waterHeight(x, z) : -INFINITY;
}

ev::Value HostDynamicsWorld::waterHeights(ev::Value places) {
    const std::vector<float> xz = readF32List(places, "waterHeights");
    if (xz.size() % 2) ev::throwRangeError("bro.dynamics: waterHeights: x and z of each place");
    std::vector<float> out(xz.size() / 2);
    if (const World* w = worldOf(worldId)) for (std::size_t i = 0; i < out.size(); i++) out[i] = static_cast<float>(w->waterHeight(xz[2 * i], xz[2 * i + 1]));
    return makeF32Array(out);
}

double HostDynamicsWorld::waterIn(int32_t body) {
    const World* w = worldOf(worldId);
    if (w && (body < 0 || !w->hasBody(static_cast<std::uint32_t>(body)))) ev::throwRangeError("bro.dynamics: waterIn: there is no such body");
    return w ? w->waterIn(static_cast<std::uint32_t>(body)) : 0;
}

void HostDynamicsWorld::setWaterIn(int32_t body, double volume) {
    World* w = worldOf(worldId);
    if (!w) return;
    if (body < 0 || !w->hasBody(static_cast<std::uint32_t>(body))) ev::throwRangeError("bro.dynamics: setWaterIn: there is no such body");
    if (!(volume >= 0) || !std::isfinite(volume)) ev::throwRangeError("bro.dynamics: setWaterIn: the volume is in m^3, 0 or more");
    if (!w->setWaterIn(static_cast<std::uint32_t>(body), volume)) ev::throwRangeError("bro.dynamics: setWaterIn: the body has no skin that is open (setSkin)");
}

ev::Value HostDynamicsWorld::waterMesh(ev::Value o) {
    double at[2] = {0, 0}, size = 200, cell = 0.3;
    if (!ev::isNull(o) && !ev::isUndefined(o)) {
        if (!ev::isObject(o)) ev::throwTypeError("bro.dynamics: waterMesh: { at: [x, z], size, cell }");
        ev::Persistent op(o);
        size = readNumProp(op.get(), "size", size);
        cell = readNumProp(op.get(), "cell", cell);
        if (const ev::Value a = ev::getProperty(op.get(), "at"); !ev::isUndefined(a)) {
            const std::vector<float> xz = readF32List(a, "waterMesh");
            if (xz.size() != 2) ev::throwRangeError("bro.dynamics: waterMesh: at is [x, z]");
            at[0] = xz[0];
            at[1] = xz[1];
        }
    }
    if (!(size > 0) || !(cell > 0) || !std::isfinite(at[0] + at[1] + size + cell) || size / cell > 1e5)
        ev::throwRangeError("bro.dynamics: waterMesh: size and cell are over 0, the size at most 100000 cells");
    World::WaterMesh mesh;
    if (World* w = worldOf(worldId)) mesh = w->waterMesh(at[0], at[1], size, cell);
    ev::ObjectBuilder out;
    out.set("positions", makeF32Array(mesh.positions));
    out.set("normals", makeF32Array(mesh.normals));
    ev::Value faces = ev::createTypedArray(ev::elements::Uint32, static_cast<std::uint32_t>(mesh.indices.size()));
    if (!mesh.indices.empty()) ev::fillTypedArray(faces, {reinterpret_cast<const std::uint8_t*>(mesh.indices.data()), mesh.indices.size() * sizeof(std::uint32_t)});
    out.set("indices", faces);
    return out.build();
}

void HostDynamicsWorld::setSkin(int32_t body, ev::Value mesh) {
    World* w = worldOf(worldId);
    if (!w) return;
    if (body < 0 || !w->hasBody(static_cast<std::uint32_t>(body))) ev::throwRangeError("bro.dynamics: setSkin: there is no such body");
    std::vector<float> xyz;
    std::vector<std::int32_t> faces;
    if (!ev::isNull(mesh) && !ev::isUndefined(mesh)) {
        if (!ev::isObject(mesh)) ev::throwTypeError("bro.dynamics: setSkin: { positions, indices }, or null for the body's shapes");
        ev::Persistent m(mesh);
        xyz = readF32List(ev::getProperty(m.get(), "positions"), "setSkin");
        faces = readI32List(ev::getProperty(m.get(), "indices"), "setSkin");
        if (faces.empty() || xyz.size() % 3) ev::throwRangeError("bro.dynamics: setSkin: positions is x y z a point, indices three a face");
    }
    if (!w->setSkin(static_cast<std::uint32_t>(body), xyz.data(), xyz.size() / 3, faces.data(), faces.size()))
        ev::throwRangeError("bro.dynamics: setSkin: indices are three a face, of points there are, and the faces hold some room");
}

}  // namespace bro::bronze_host::dynamics_detail
