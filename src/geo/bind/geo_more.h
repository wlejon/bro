#pragma once

// bro.geo's rasters, networks, labels, globes and tilesets for script: more members
// of `__bro_geo`, used by js/geo_raster.js, js/geo_net.js and js/geo_map.js. Built
// into bro_bronze_host.

#include "bronze_host/native_geo.h"
#include "geo/raster.h"
#include "office/archive.h"

namespace bro::bronze_host {

/// Adds the natives to `__bro_geo`, before any of its scripts run.
void installGeoMore(ObjectBuilder& geo);
/// Runs their scripts, after js/geo.js and js/geo_view.js.
void runGeoMore();

void installGeoRaster(ObjectBuilder& geo);
void installGeoNet(ObjectBuilder& geo);
void installGeoMap(ObjectBuilder& geo);
void installGeoMesh(ObjectBuilder& geo);

Value makeGeoRaster(geo::Raster r);
geo::Raster& geoRasterAt(std::span<const Value> a, size_t i);
/// An array of strings, or one.
std::vector<std::string> geoTextsAt(std::span<const Value> a, size_t i);
/// The file at a path, or bytes.
std::unique_ptr<office::ByteSource> geoSourceAt(std::span<const Value> a, size_t i);

}  // namespace bro::bronze_host
