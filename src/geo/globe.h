#pragma once

// What needs the whole globe and not a flat piece of it: polygons over a pole or
// larger than a hemisphere, buffers of any place, datums that drift with their
// continents, and archives of tiles.

#include "geo/formats.h"
#include "geo/overlay.h"

#include <functional>

namespace bro::geo {

/// Rings on the globe, each with the inside on its left, as polygons in longitude
/// and latitude: cut at the antimeridian, and closed along a pole they go around.
/// The inside may be most of the globe.
Rings foldRings(const Rings& rings);
/// A layer's polygons so, taken by their direction as GeoJSON says: outlines
/// counterclockwise as seen from above, holes clockwise. What covers a hemisphere or
/// more comes in two halves. Lines are cut at the antimeridian.
Layer fold(const Layer& l);

/// All within `metres` of each feature (shrunk when negative), anywhere on the
/// globe, cut at the antimeridian. Up to 15,000 km from a feature's middle.
Layer globeBuffer(const Layer& l, double metres, int quarter);

/// The layer in another system, with the drift between NAD83(2011), ETRS89, GDA94,
/// GDA2020 and WGS84 (as ITRF2014) at a date, a year such as 2026.5.
Layer reprojectAt(const Layer& l, int to, double year);
Pt reprojectAt(Pt p, int from, int to, double year);

struct TilesetOptions {
    int minZoom = 0, maxZoom = 14;
    int extent = 4096;
    double margin = 1.0 / 64;
    double detail = 1;       // tile units to lose when simplifying; 0 keeps every vertex
    uint32_t most = 100000;  // features of a layer in a tile; those after are left out
    std::string name;
    std::string metadata;    // more members of the JSON object, without its braces
};
/// Layers in longitude and latitude as a PMTiles archive of vector tiles.
/// `told(share)` hears how far it is.
Bytes writePmTiles(std::span<const Layer* const> layers, const TilesetOptions& o, const std::function<void(double)>& told = nullptr);
/// Tiles by id, in order, as they are to be in the archive (gzipped or not).
struct TileBytes {
    uint64_t id;
    Bytes bytes;
};
Bytes packPmTiles(std::vector<TileBytes> tiles, PmHeader about, const std::string& metadataJson);

}  // namespace bro::geo
