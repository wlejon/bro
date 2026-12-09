// bro.dynamics kernel field queries: the field's function (sampleField*), or with
// { surface: 'collision' } the surface its bodies collide with.

#include "bronze_host/native_dynamics_internal.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_typed_array.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host::dynamics_detail {

namespace {

using bro::dynamics::World;

// A point given as [x, z] (a plane's) or [x, y, z].
void readPoint(ev::Value a, double coords[3]) {
    if (!ev::isObject(a)) return;
    ev::Persistent ap(a);
    const uint32_t len = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(ap.get(), "length"))));
    if (len >= 3) {
        coords[0] = ev::toDouble(ev::getElement(ap.get(), 0));
        coords[1] = ev::toDouble(ev::getElement(ap.get(), 1));
        coords[2] = ev::toDouble(ev::getElement(ap.get(), 2));
    } else if (len >= 2) {
        coords[0] = ev::toDouble(ev::getElement(ap.get(), 0));
        coords[2] = ev::toDouble(ev::getElement(ap.get(), 1));
    }
}

// Whether options ask for the collision surface ({ surface: 'collision' };
// 'function', the default, is the kernel itself).
bool wantsCollision(const std::optional<ev::Value>& opts, const char* what) {
    if (!opts.has_value() || !ev::isObject(*opts)) return false;
    ev::Value s = ev::getProperty(*opts, "surface");
    if (ev::isUndefined(s) || ev::isNull(s)) return false;
    const std::string v = ev::isString(s) ? ev::toUtf8(s) : std::string();
    if (v == "collision") return true;
    if (v == "function") return false;
    ev::throwTypeError(std::string("bro.dynamics: ") + what + ": surface must be 'function' or 'collision'");
    return false;
}

ev::Value vec3(const float n[3]) {
    ev::ArrayBuilder arr;
    arr.push(static_cast<double>(n[0]));
    arr.push(static_cast<double>(n[1]));
    arr.push(static_cast<double>(n[2]));
    return arr.build();
}

}  // namespace

double HostDynamicsWorld::sampleField(int32_t body, ev::Value a, std::optional<ev::Value> b,
                                      std::optional<ev::Value> opts) {
    World* w = worldOf(worldId);
    if (!w) return 0.0;
    double coords[3] = {0, 0, 0};
    std::optional<ev::Value> options = opts;
    if (b.has_value() && ev::isNumber(*b)) {
        coords[0] = ev::toDouble(a);
        coords[2] = ev::toDouble(*b);
    } else {
        readPoint(a, coords);
        if (b.has_value() && ev::isObject(*b)) options = b;
    }
    if (wantsCollision(options, "sampleField")) {
        float n[3];
        return w->sampleFieldContact(rawId(body), coords, n);
    }
    return w->sampleField(rawId(body), coords);
}

ev::Value HostDynamicsWorld::sampleFieldNormal(int32_t body, ev::Value at, std::optional<ev::Value> stepOrOpts) {
    float n[3] = {0, 1, 0};
    World* w = worldOf(worldId);
    if (!w) return vec3(n);
    double coords[3] = {0, 0, 0};
    readPoint(at, coords);
    double step = 0.5;
    if (stepOrOpts.has_value() && ev::isNumber(*stepOrOpts)) {
        step = ev::toDouble(*stepOrOpts);
    } else if (stepOrOpts.has_value() && ev::isObject(*stepOrOpts)) {
        ev::Value s = ev::getProperty(*stepOrOpts, "step");
        if (ev::isNumber(s)) step = ev::toDouble(s);
        if (wantsCollision(stepOrOpts, "sampleFieldNormal")) {
            (void)w->sampleFieldContact(rawId(body), coords, n);
            return vec3(n);
        }
    }
    w->sampleFieldNormal(rawId(body), coords, step, n);
    return vec3(n);
}

ev::Value HostDynamicsWorld::sampleFieldBatch(int32_t body, ev::Value coordsVal, ev::Value outVal,
                                              std::optional<ev::Value> opts) {
    World* w = worldOf(worldId);
    if (!w) return outVal;
    // { grid: { origin: [x0, z0], cell, nx } } with coords null: out.length points of a grid,
    // nx along x a row, rows along z, made here rather than in a script's loop.
    ev::Value gridVal = ev::undefined();
    if (opts.has_value() && ev::isObject(*opts)) gridVal = ev::getProperty(*opts, "grid");
    const bool gridded = (ev::isNull(coordsVal) || ev::isUndefined(coordsVal)) && ev::isObject(gridVal);
    if ((!gridded && !ev::isTypedArray(coordsVal)) || !ev::isTypedArray(outVal)) {
        ev::throwTypeError("bro.dynamics: sampleFieldBatch requires TypedArrays (coords, out), or coords null and opts.grid");
    }
    const auto oi = ev::typedArrayInfo(outVal);
    if (!oi.data || oi.elementCount == 0) return outVal;
    const std::size_t count = oi.elementCount;

    std::vector<double> coordsD;
    const double* coordsPtr = nullptr;
    if (gridded) {
        const ev::Value org = ev::getProperty(gridVal, "origin");
        const double x0 = ev::toDouble(ev::getElement(org, 0)), z0 = ev::toDouble(ev::getElement(org, 1));
        const double cell = ev::toDouble(ev::getProperty(gridVal, "cell"));
        const auto nx = static_cast<std::size_t>(ev::toDouble(ev::getProperty(gridVal, "nx")));
        if (!(cell > 0) || nx == 0) ev::throwRangeError("bro.dynamics: sampleFieldBatch: grid needs cell > 0 and nx > 0");
        coordsD.resize(count * 2);
        for (std::size_t i = 0; i < count; ++i) {
            coordsD[2 * i] = x0 + static_cast<double>(i % nx) * cell;
            coordsD[2 * i + 1] = z0 + static_cast<double>(i / nx) * cell;
        }
        coordsPtr = coordsD.data();
    }
    const auto ci = ev::typedArrayInfo(coordsVal);   // (empty for a grid's null)
    if (!gridded && !ci.data) return outVal;
    const std::size_t dims = gridded ? 2 : ci.elementCount / count;
    if (dims != 2 && dims != 3) {
        ev::throwRangeError("bro.dynamics: sampleFieldBatch: coords length must be 2*out.length or 3*out.length");
    }

    if (gridded) {
    } else if (ci.elementKind == ev::elements::Float64) {
        coordsPtr = reinterpret_cast<const double*>(ci.data);
    } else if (ci.elementKind == ev::elements::Float32) {
        coordsD.resize(count * dims);
        const auto* src = reinterpret_cast<const float*>(ci.data);
        for (std::size_t i = 0; i < count * dims; ++i) coordsD[i] = static_cast<double>(src[i]);
        coordsPtr = coordsD.data();
    } else {
        ev::throwTypeError("bro.dynamics: sampleFieldBatch: coords must be Float64Array or Float32Array");
    }

    const bool collision = wantsCollision(opts, "sampleFieldBatch");
    // { normals }: a Float32Array of 3 a point, for the collision surface's normals.
    float* normals = nullptr;
    if (collision && opts.has_value()) {
        ev::Value nv = ev::getProperty(*opts, "normals");
        if (!ev::isUndefined(nv) && !ev::isNull(nv)) {
            if (!ev::isTypedArray(nv)) ev::throwTypeError("bro.dynamics: sampleFieldBatch: normals must be a Float32Array");
            const auto ni = ev::typedArrayInfo(nv);
            if (ni.elementKind != ev::elements::Float32 || ni.elementCount < count * 3) {
                ev::throwRangeError("bro.dynamics: sampleFieldBatch: normals must be a Float32Array of 3*out.length");
            }
            normals = reinterpret_cast<float*>(ni.data);
        }
    }
    const auto run = [&](double* dst) {
        if (collision) w->sampleFieldContactBatch(rawId(body), coordsPtr, count, dst, normals);
        else w->sampleFieldBatch(rawId(body), coordsPtr, count, dst);
    };
    if (oi.elementKind == ev::elements::Float64) {
        run(reinterpret_cast<double*>(oi.data));
    } else if (oi.elementKind == ev::elements::Float32) {
        std::vector<double> tmp(count);
        run(tmp.data());
        auto* dst = reinterpret_cast<float*>(oi.data);
        for (std::size_t i = 0; i < count; ++i) dst[i] = static_cast<float>(tmp[i]);
    } else {
        ev::throwTypeError("bro.dynamics: sampleFieldBatch: out must be Float64Array or Float32Array");
    }
    return outVal;
}

}  // namespace bro::bronze_host::dynamics_detail
