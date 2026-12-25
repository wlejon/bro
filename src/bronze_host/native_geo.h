#pragma once

// bro.geo: the native half, on `__bro_geo` for js/geo.js. Layers and files are
// in native_geo.cpp, geometry in native_geo_ops.cpp, projections, paths and
// tiles in native_geo_draw.cpp; rasters, networks and finished maps in
// src/geo/bind. All of it is over src/geo.

#include "bronze_host/host_builder.h"
#include "geo/locate.h"

#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {

/// The install of the deferred group (host_js_modules.cpp).
void installGeoModule();

/// What a GeoLayer in script holds. Its geometry does not change, so what is
/// worked out from it stays.
struct GeoLayer {
    explicit GeoLayer(geo::Layer from) : l(std::move(from)) {}
    geo::Layer l;

    const geo::BoxTree& tree() { return where().tree(); }
    geo::Locator& where() {
        if (!where_) where_ = std::make_unique<geo::Locator>(l);
        return *where_;
    }

private:
    std::unique_ptr<geo::Locator> where_;
};

Value makeGeoLayer(geo::Layer l);
/// Argument `i` as a layer, or a TypeError.
GeoLayer& geoLayerAt(std::span<const Value> a, size_t i);
/// An array of layers, or one.
std::vector<const geo::Layer*> geoLayersAt(std::span<const Value> a, size_t i);
/// [x, y], { lon, lat } or { x, y }.
geo::Pt geoPointAt(std::span<const Value> a, size_t i);
/// [x0, y0, x1, y1]; an empty box for undefined and null.
geo::Box geoBoxAt(std::span<const Value> a, size_t i);
std::string geoTextAt(std::span<const Value> a, size_t i);
/// An array of numbers or a typed array, copied; NaN for what is not a number.
std::vector<double> geoNumbersAt(std::span<const Value> a, size_t i);
/// The bytes of a typed array, an ArrayBuffer or a string, copied.
std::vector<uint8_t> geoBytesAt(std::span<const Value> a, size_t i);
/// Bytes that are gzipped, unpacked; others as they are.
void geoUnzip(std::vector<uint8_t>& bytes);
Value geoFloat64(const std::vector<double>& v);
Value geoPair(geo::Pt p);  // [x, y], or null for NaN

void installGeoOps(ObjectBuilder& geo);
void installGeoDraw(ObjectBuilder& geo);

}  // namespace bro::bronze_host
