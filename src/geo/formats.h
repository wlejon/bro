#pragma once

// Map files read into layers and written from them. Readers take the bytes and
// throw a std::runtime_error saying what is wrong; none opens a file.

#include "geo/features.h"

namespace bro::geo {

using Bytes = std::vector<uint8_t>;
using View = std::span<const uint8_t>;

/// GeoJSON: any object of it, or a sequence of them (a line each).
Layer readGeoJson(std::string_view text);
/// A layer for each object.
std::vector<Layer> readTopoJson(std::string_view text);
/// `digits` after the point, or as many as it takes when negative.
std::string writeGeoJson(const Layer& l, int digits);
void putGeometry(std::string& out, const Layer& l, size_t f, int digits);
/// With `grid` steps across the layers' box, or none for 0.
std::string writeTopoJson(std::span<const Layer* const> layers, int grid);
/// A property as JSON.
void putJson(std::string& out, const Cell& c);

Layer readKml(std::string_view text);
/// Waypoints, routes and tracks, those there are.
std::vector<Layer> readGpx(std::string_view text);
std::string writeKml(const Layer& l);
std::string writeGpx(const Layer& l);

/// One geometry after another, with `;`, `,` or space between; `SRID=n;` is read.
Layer readWkt(std::string_view text);
/// ISO or PostGIS's extended WKB: one geometry after another.
Layer readWkb(View bytes);
std::string writeWkt(const Layer& l, size_t f, int digits);
void writeWkb(Bytes& out, const Layer& l, size_t f);

/// `prj` puts it in WGS84 when it is a system without a code; `encoding` is the
/// .cpg's text (UTF-8 and the Windows and Latin pages for western Europe).
Layer readShapefile(View shp, View dbf, std::string_view prj, std::string_view encoding);
struct Shapefile {
    Bytes shp, shx, dbf;
    std::string prj;
};
/// The features of one kind: the first feature's, when a layer mixes them.
Shapefile writeShapefile(const Layer& l);

Layer readFlatGeobuf(View bytes);
Bytes writeFlatGeobuf(const Layer& l);

/// A vector tile's layers, their coordinates 0 to 1 across the tile, y down.
std::vector<Layer> readTile(View bytes);
/// Such coordinates as longitudes and latitudes.
void placeTile(Layer& l, int z, uint32_t x, uint32_t y);
/// The tile of layers in longitude and latitude; empty bytes when nothing is in it.
Bytes writeTile(std::span<const Layer* const> layers, int z, uint32_t x, uint32_t y, int extent, double margin);

// ---- PMTiles (version 3) --------------------------------------------------------

struct PmHeader {
    uint64_t rootAt = 0, rootBytes = 0, metaAt = 0, metaBytes = 0, leafAt = 0, leafBytes = 0, dataAt = 0, dataBytes = 0;
    uint8_t inner = 0, tiles = 0, type = 0, minZoom = 0, maxZoom = 0, centerZoom = 0;  // 1: not compressed, 2: gzip
    double box[4] = {}, center[2] = {};
};
PmHeader readPmHeader(View bytes);
struct PmEntry {
    uint64_t id, at;
    uint32_t bytes, run;  // run 0: a leaf directory
};
std::vector<PmEntry> readPmDirectory(View plain);
uint64_t pmTileId(int z, uint32_t x, uint32_t y);
/// The entry a tile is in, or null.
const PmEntry* findPmEntry(const std::vector<PmEntry>& dir, uint64_t id);

}  // namespace bro::geo
