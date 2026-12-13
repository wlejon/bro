#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_bro_namespaces.h"
#include "embed/embed_bind.h"

#include <bromath/spatial_hash.h>
#include <bromath/rng.h>
#include <bromath/smoother.h>

#include <limits>
#include <memory>
#include <span>
#include <vector>

namespace bro::bronze_host {

namespace {

// ============================================================================
// SpatialHash3D
// ============================================================================
struct HostSpatialHash3D {
    bromath::SpatialHash3D sh;
    explicit HostSpatialHash3D(float cs) : sh(cs) {}
    double cellSizeGet() const noexcept { return sh.cellSize(); }
    double sizeGet() const noexcept { return static_cast<double>(sh.size()); }
    double maxRadiusGet() const noexcept { return sh.maxRadius(); }
    int32_t nearestFast(std::optional<double> x, std::optional<double> y,
                        std::optional<double> z, std::optional<double> maxR) const noexcept {
        return sh.nearest({static_cast<float>(x.value_or(0.0)),
                           static_cast<float>(y.value_or(0.0)),
                           static_cast<float>(z.value_or(0.0))},
                          static_cast<float>(maxR.value_or(std::numeric_limits<double>::infinity())));
    }
};

static HostClass g_spatialHashClass;

static HostSpatialHash3D* getSpatialHash(Value v) {
    return static_cast<HostSpatialHash3D*>(g_spatialHashClass.unwrap(v));
}

static Value spatialHashCtor(Value, std::span<const Value> a) {
    float cs = 1.0f;
    if (!a.empty() && ev::isNumber(a[0])) {
        cs = static_cast<float>(ev::toDouble(a[0]));
    }
    return g_spatialHashClass.createInstance(std::make_unique<HostSpatialHash3D>(cs));
}

// An entry id: a number whose integer part fits int32. A NaN, an infinity or
// anything outside that range would otherwise wrap (or be undefined
// behaviour in the cast) and alias some other entry, so it is a RangeError.
static int32_t spatialHashId(Value v, const char* method) {
    const double d = ev::toDouble(v);
    if (!(d > -2147483649.0 && d < 2147483648.0)) {
        ev::throwRangeError(std::string("SpatialHash3D.") + method +
                            ": id must be a number in the int32 range");
    }
    return static_cast<int32_t>(d);
}

static void decorateSpatialHashProto(ObjectBuilder& proto) {
    proto.def("reset", 1, [](Value thisVal, std::span<const Value> a) -> Value {
        auto* h = getSpatialHash(thisVal);
        if (!h) return ev::throwTypeError("SpatialHash3D.reset: invalid this");
        float cs = (!a.empty() && ev::isNumber(a[0])) ? static_cast<float>(ev::toDouble(a[0])) : 1.0f;
        h->sh.reset(cs);
        return thisVal;
    });

    proto.def("clear", 0, [](Value thisVal, std::span<const Value>) -> Value {
        auto* h = getSpatialHash(thisVal);
        if (!h) return ev::throwTypeError("SpatialHash3D.clear: invalid this");
        h->sh.clear();
        return thisVal;
    });

    proto.def("insert", 4, [](Value thisVal, std::span<const Value> a) -> Value {
        auto* h = getSpatialHash(thisVal);
        if (!h) return ev::throwTypeError("SpatialHash3D.insert: invalid this");
        if (a.size() >= 4) {
            float x = static_cast<float>(ev::toDouble(a[0]));
            float y = static_cast<float>(ev::toDouble(a[1]));
            float z = static_cast<float>(ev::toDouble(a[2]));
            h->sh.insert({x, y, z}, spatialHashId(a[3], "insert"));
        }
        return thisVal;
    });

    proto.def("insertSphere", 5, [](Value thisVal, std::span<const Value> a) -> Value {
        auto* h = getSpatialHash(thisVal);
        if (!h) return ev::throwTypeError("SpatialHash3D.insertSphere: invalid this");
        if (a.size() >= 5) {
            float x = static_cast<float>(ev::toDouble(a[0]));
            float y = static_cast<float>(ev::toDouble(a[1]));
            float z = static_cast<float>(ev::toDouble(a[2]));
            float r = static_cast<float>(ev::toDouble(a[3]));
            h->sh.insert(bromath::Sphere{{x, y, z}, r}, spatialHashId(a[4], "insertSphere"));
        }
        return thisVal;
    });

    proto.def("remove", 1, [](Value thisVal, std::span<const Value> a) -> Value {
        auto* h = getSpatialHash(thisVal);
        if (!h) return ev::throwTypeError("SpatialHash3D.remove: invalid this");
        if (!a.empty()) {
            h->sh.remove(spatialHashId(a[0], "remove"));
        }
        return thisVal;
    });

    auto radiusQueryFn = [](Value thisVal, std::span<const Value> a) -> Value {
        auto* h = getSpatialHash(thisVal);
        if (!h) return ev::throwTypeError("SpatialHash3D query: invalid this");
        float x = a.size() > 0 ? static_cast<float>(ev::toDouble(a[0])) : 0.0f;
        float y = a.size() > 1 ? static_cast<float>(ev::toDouble(a[1])) : 0.0f;
        float z = a.size() > 2 ? static_cast<float>(ev::toDouble(a[2])) : 0.0f;
        float radius = a.size() > 3 ? static_cast<float>(ev::toDouble(a[3])) : 0.0f;
        std::vector<int32_t> ids;
        h->sh.radiusQuery({x, y, z}, radius, ids);
        return hostArrayOf(ids.size(), [&ids](size_t i) -> Value {
            return ev::fromDouble(ids[i]);
        });
    };
    proto.def("radiusQuery", 4, radiusQueryFn);
    proto.def("queryRadius", 4, radiusQueryFn);

    proto.def("queryAABB", 6, [](Value thisVal, std::span<const Value> a) -> Value {
        auto* h = getSpatialHash(thisVal);
        if (!h) return ev::throwTypeError("SpatialHash3D.queryAABB: invalid this");
        float minX = a.size() > 0 ? static_cast<float>(ev::toDouble(a[0])) : 0.0f;
        float minY = a.size() > 1 ? static_cast<float>(ev::toDouble(a[1])) : 0.0f;
        float minZ = a.size() > 2 ? static_cast<float>(ev::toDouble(a[2])) : 0.0f;
        float maxX = a.size() > 3 ? static_cast<float>(ev::toDouble(a[3])) : 0.0f;
        float maxY = a.size() > 4 ? static_cast<float>(ev::toDouble(a[4])) : 0.0f;
        float maxZ = a.size() > 5 ? static_cast<float>(ev::toDouble(a[5])) : 0.0f;
        std::vector<int32_t> ids;
        bromath::AABB3 box{{minX, minY, minZ}, {maxX, maxY, maxZ}};
        h->sh.queryAABB(box, ids);
        return hostArrayOf(ids.size(), [&ids](size_t i) -> Value {
            return ev::fromDouble(ids[i]);
        });
    });
}

// ============================================================================
// Rng
// ============================================================================
struct HostRng {
    uint64_t state = 0;
    explicit HostRng(uint64_t s) : state(s) {}
    double float01Fast() noexcept { return bromath::randFloat01(state); }
    double signedFast() noexcept { return bromath::randSigned(state); }
    double rangeFast(std::optional<double> lo, std::optional<double> hi) noexcept {
        return bromath::randRange(state, static_cast<float>(lo.value_or(0.0)),
                                  static_cast<float>(hi.value_or(1.0)));
    }
    int32_t intFast(std::optional<double> lo, std::optional<double> hi) noexcept {
        return bromath::randInt(state, satCast<int>(lo.value_or(0.0)), satCast<int>(hi.value_or(0.0)));
    }
    double uint32Fast() noexcept {
        return static_cast<double>(static_cast<uint32_t>(bromath::splitmix64(state) >> 32));
    }
    double normalFast() noexcept { return bromath::randNormal(state); }
};

static HostClass g_rngClass;

static HostRng* getRng(Value v) {
    return static_cast<HostRng*>(g_rngClass.unwrap(v));
}

static Value rngCtor(Value, std::span<const Value> a) {
    uint64_t seed = 0;
    if (!a.empty() && ev::isNumber(a[0])) {
        seed = satCast<uint64_t>(ev::toDouble(a[0]));
    }
    return g_rngClass.createInstance(std::make_unique<HostRng>(seed));
}

static void decorateRngProto(ObjectBuilder& proto) {
    proto.def("reseed", 1, [](Value thisVal, std::span<const Value> a) -> Value {
        auto* r = getRng(thisVal);
        if (!r) return ev::throwTypeError("Rng.reseed: invalid this");
        uint64_t seed = (!a.empty() && ev::isNumber(a[0])) ? satCast<uint64_t>(ev::toDouble(a[0])) : 0;
        r->state = seed;
        return thisVal;
    });

    proto.def("gaussian2D", 1, [](Value thisVal, std::span<const Value> a) -> Value {
        auto* r = getRng(thisVal);
        float sigma = !a.empty() ? static_cast<float>(ev::toDouble(a[0])) : 1.0f;
        bromath::Vec2 v = r ? bromath::randGaussian2D(r->state, sigma) : bromath::Vec2{0, 0};
        ObjectBuilder o;
        o.set("x", ev::fromDouble(v.x));
        o.set("y", ev::fromDouble(v.y));
        return o.get();
    });

    proto.def("inUnitDisc", 0, [](Value thisVal, std::span<const Value>) -> Value {
        auto* r = getRng(thisVal);
        bromath::Vec2 v = r ? bromath::randInUnitDisc(r->state) : bromath::Vec2{0, 0};
        ObjectBuilder o;
        o.set("x", ev::fromDouble(v.x));
        o.set("y", ev::fromDouble(v.y));
        return o.get();
    });

    proto.def("inUnitSphere", 0, [](Value thisVal, std::span<const Value>) -> Value {
        auto* r = getRng(thisVal);
        bromath::Vec3 v = r ? bromath::randInUnitSphere(r->state) : bromath::Vec3{0, 0, 0};
        ObjectBuilder o;
        o.set("x", ev::fromDouble(v.x));
        o.set("y", ev::fromDouble(v.y));
        o.set("z", ev::fromDouble(v.z));
        return o.get();
    });

    proto.def("onUnitSphere", 0, [](Value thisVal, std::span<const Value>) -> Value {
        auto* r = getRng(thisVal);
        bromath::Vec3 v = r ? bromath::randOnUnitSphere(r->state) : bromath::Vec3{0, 0, 0};
        ObjectBuilder o;
        o.set("x", ev::fromDouble(v.x));
        o.set("y", ev::fromDouble(v.y));
        o.set("z", ev::fromDouble(v.z));
        return o.get();
    });
}

// ============================================================================
// Smoother
// ============================================================================
struct HostSmoother {
    bromath::Smoother s;
    double currentGet() const noexcept { return s.current; }
    double targetGet() const noexcept { return s.target; }
    double coeffGet() const noexcept { return s.coeff; }
    double tickFast() noexcept { return bromath::smootherTick(s); }
    double tickNFast(std::optional<double> n) noexcept {
        return bromath::smootherTickN(s, satCast<int>(n.value_or(1.0)));
    }
};

static HostClass g_smootherClass;

static HostSmoother* getSmoother(Value v) {
    return static_cast<HostSmoother*>(g_smootherClass.unwrap(v));
}

static Value smootherCtor(Value, std::span<const Value> a) {
    auto hs = std::make_unique<HostSmoother>();
    if (a.size() >= 2 && ev::isNumber(a[0]) && ev::isNumber(a[1])) {
        float timeMs = static_cast<float>(ev::toDouble(a[0]));
        float sr = static_cast<float>(ev::toDouble(a[1]));
        bromath::smootherSetTime(hs->s, timeMs, sr);
    }
    return g_smootherClass.createInstance(std::move(hs));
}

static void decorateSmootherProto(ObjectBuilder& proto) {
    proto.def("setTime", 2, [](Value thisVal, std::span<const Value> a) -> Value {
        auto* sm = getSmoother(thisVal);
        if (!sm) return ev::throwTypeError("Smoother.setTime: invalid this");
        if (a.size() >= 2) {
            float timeMs = static_cast<float>(ev::toDouble(a[0]));
            float sr = static_cast<float>(ev::toDouble(a[1]));
            bromath::smootherSetTime(sm->s, timeMs, sr);
        }
        return thisVal;
    });

    proto.def("reset", 1, [](Value thisVal, std::span<const Value> a) -> Value {
        auto* sm = getSmoother(thisVal);
        if (!sm) return ev::throwTypeError("Smoother.reset: invalid this");
        float val = !a.empty() ? static_cast<float>(ev::toDouble(a[0])) : 0.0f;
        bromath::smootherReset(sm->s, val);
        return thisVal;
    });

    proto.def("setTarget", 1, [](Value thisVal, std::span<const Value> a) -> Value {
        auto* sm = getSmoother(thisVal);
        if (!sm) return ev::throwTypeError("Smoother.setTarget: invalid this");
        float t = !a.empty() ? static_cast<float>(ev::toDouble(a[0])) : 0.0f;
        bromath::smootherTarget(sm->s, t);
        return thisVal;
    });
}

} // namespace

void installMathGlobals() {
    ev::bindClass<HostSpatialHash3D, &g_spatialHashClass>(g_spatialHashClass, "SpatialHash3D")
        .rawCtor(1, spatialHashCtor)
        .prop<&HostSpatialHash3D::cellSizeGet>("cellSize")
        .prop<&HostSpatialHash3D::sizeGet>("size")
        .prop<&HostSpatialHash3D::maxRadiusGet>("maxRadius")
        .method<&HostSpatialHash3D::nearestFast>("nearest", 4)
        .decorate(decorateSpatialHashProto)
        .install();

    ev::bindClass<HostRng, &g_rngClass>(g_rngClass, "Rng")
        .rawCtor(1, rngCtor)
        .method<&HostRng::float01Fast>("float01")
        .method<&HostRng::signedFast>("signed")
        .method<&HostRng::rangeFast>("range", 2)
        .method<&HostRng::intFast>("int", 2)
        .method<&HostRng::uint32Fast>("uint32")
        .method<&HostRng::normalFast>("normal")
        .decorate(decorateRngProto)
        .install();

    ev::bindClass<HostSmoother, &g_smootherClass>(g_smootherClass, "Smoother")
        .rawCtor(2, smootherCtor)
        .prop<&HostSmoother::currentGet>("current")
        .prop<&HostSmoother::targetGet>("target")
        .prop<&HostSmoother::coeffGet>("coeff")
        .method<&HostSmoother::tickFast>("tick")
        .method<&HostSmoother::tickNFast>("tickN", 1)
        .decorate(decorateSmootherProto)
        .install();
}

Value getSpatialHashConstructor() {
    return g_spatialHashClass.constructor();
}

Value getRngConstructor() {
    return g_rngClass.constructor();
}

Value getSmootherConstructor() {
    return g_smootherClass.constructor();
}

} // namespace bro::bronze_host
