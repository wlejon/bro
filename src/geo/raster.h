#pragma once

// Grids of numbers laid on the Earth: elevations, satellite bands, classes. Bands
// are 32-bit floats one after another, a row after a row from the top, with NaN
// where there is no value.

#include "geo/features.h"

#include <functional>

namespace bro::geo {

struct Raster {
    std::string name;
    uint32_t w = 0, h = 0, bands = 1;
    int epsg = 4326;
    /// Place of a pixel's corner: x = m0 + col*m1 + row*m2, y = m3 + col*m4 + row*m5.
    double m[6] = {0, 1, 0, 0, 0, -1};
    std::vector<float> v;

    void size(uint32_t width, uint32_t height, uint32_t count, float fill = std::numeric_limits<float>::quiet_NaN());
    /// The same place, size and system, with other bands.
    Raster like(uint32_t count, float fill = std::numeric_limits<float>::quiet_NaN()) const;
    size_t cells() const { return size_t{w} * h; }
    float* band(uint32_t b) { return v.data() + cells() * b; }
    const float* band(uint32_t b) const { return v.data() + cells() * b; }
    float at(uint32_t b, uint32_t x, uint32_t y) const { return v[cells() * b + size_t{w} * y + x]; }

    Pt place(double col, double row) const { return {m[0] + col * m[1] + row * m[2], m[3] + col * m[4] + row * m[5]}; }
    /// Columns and rows, whole at pixels' corners; NaN when the grid has no area.
    Pt pixel(Pt p) const;
    void setBox(const Box& b);
    Box box() const;
    bool upright() const { return m[2] == 0 && m[4] == 0 && m[1] > 0 && m[5] < 0; }
    bool geographic() const { return epsg == 4326 || epsg == 4269 || epsg == 4258 || epsg == 4277; }
    /// Metres (or the plane's units) across and down one pixel of a row.
    Pt cell(double row) const;
};

// ---- files (raster_io.cpp) ---------------------------------------------------------

struct RasterInfo {
    uint32_t w = 0, h = 0, bands = 0, bits = 0, tileW = 0, tileH = 0;
    int epsg = 0;
    double m[6] = {0, 1, 0, 0, 0, -1};
    bool placed = false;
    const char* type = "";  // "uint", "int" or "float"
};
RasterInfo rasterInfo(const std::string& path);
RasterInfo rasterInfo(std::span<const uint8_t> bytes);
/// `x`, `y`, `w`, `h`: the window to read, all of it when `w` is 0.
Raster readRaster(const std::string& path, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
Raster readRaster(std::span<const uint8_t> bytes, uint32_t x, uint32_t y, uint32_t w, uint32_t h);

enum class Store : uint8_t { Float32, Int16, Uint16, Uint8 };
/// A cloud-optimized GeoTIFF: tiles of 256 pixels, deflated, with overviews of a
/// half, a quarter and so on ahead of them. Whole-number types keep NaN as their
/// least value (Uint8, Uint16: 0), which the file names as "no data".
std::vector<uint8_t> writeRaster(const Raster& r, Store store, bool overviews);

/// One tile of a TIFF as its directory describes it, for files read in parts.
struct TiffTile {
    uint32_t w = 0, h = 0, samples = 1, bits = 32, format = 3, compression = 1, predictor = 1, fillOrder = 1;
    bool big = false;  // big-endian
};
/// Decodes a tile into `out` with its corner at pixel (`x`, `y`), from sample 0 to
/// band `band` on. `none` becomes NaN.
void tileInto(Raster& out, std::span<const uint8_t> bytes, const TiffTile& t, int64_t x, int64_t y, uint32_t band, double none);

// ---- grids from grids (raster_ops.cpp) ------------------------------------------------

enum class Pick : uint8_t { Nearest, Bilinear, Cubic, Average, Mode };
bool pickOf(std::string_view name, Pick& out);
/// A band's value at a fractional pixel (0.5 is the first one's middle).
float sample(const Raster& r, uint32_t band, double col, double row, Pick pick);

struct WarpOptions {
    int epsg = 0;       // 0: the raster's own
    Box box;            // empty: all of the raster
    double step = 0;    // the size of a pixel; 0: about as fine as it was
    uint32_t w = 0, h = 0;
    Pick pick = Pick::Bilinear;
};
/// The raster on an upright grid of another system, place or fineness.
Raster warp(const Raster& r, const WarpOptions& o);

enum class Join : uint8_t { First, Last, Least, Most, Mean, Feather };
bool joinOf(std::string_view name, Join& out);
/// One raster of several, on the first one's system and fineness. Feather weighs
/// each by the distance from its edge, so that seams fade.
Raster mosaic(std::span<const Raster* const> rasters, Join join, Pick pick);

/// Map algebra: arithmetic, comparison (1 or 0), `&&`, `||`, `!`, `a ? b : c`, and
/// abs, sqrt, exp, log, log10, pow, min, max, floor, ceil, round, sin, cos, tan,
/// atan2, clamp, isnan over named grids of one size. NaN in, NaN out.
struct Named {
    std::string name;
    const float* v;
};
void calculate(const std::string& expression, std::span<const Named> names, size_t count, float* out);

/// The features with `count`, `sum`, `mean`, `min`, `max` and `std` of the pixels
/// whose middles are in each; a polygon smaller than a pixel has the one it is in.
/// The layer is in the raster's system.
Layer zones(const Raster& r, uint32_t band, const Layer& l, const std::string& prefix);
/// Burns features into a band: `value(feature)`, later ones over earlier ones.
void burn(Raster& r, uint32_t band, const Layer& l, const std::function<float(size_t)>& value);
/// `take(row, from, to)` for each run of pixels whose middles are in the feature's
/// polygons.
void polygonRows(const Raster& r, const Layer& l, size_t f, const std::function<void(uint32_t, uint32_t, uint32_t)>& take);
/// A polygon for each patch of equal values, with `value`. Patches of fewer than
/// `least` pixels are left out.
Layer patches(const Raster& r, uint32_t band, uint32_t least);

// ---- the shape of the land (terrain.cpp) -----------------------------------------------

/// Lit from `azimuth` (clockwise from north) at `altitude` degrees, 0 to 1.
/// `soft` adds light from around it, so that ridges along the light show too.
Raster hillshade(const Raster& r, double azimuth, double altitude, double steep, bool soft);
Raster slope(const Raster& r, double steep);   // degrees
Raster aspect(const Raster& r);                // clockwise from north, the way down; NaN where flat

/// 1 for what is seen from a place `eye` metres above the ground, for things
/// `target` metres high, to `reach` metres; the Earth's curve and the air's
/// bending of light are counted.
Raster viewshed(const Raster& r, Pt from, double eye, double target, double reach);

struct Drainage {
    Raster filled;                // without the hollows water would stand in
    std::vector<uint8_t> way;     // of eight neighbours, clockwise from east; 8: off the grid, 9: no value
    std::vector<uint32_t> order;  // the cells from the highest down, every cell before the one it drains to
};
Drainage drainage(const Raster& r);
/// Cells upstream of each, itself among them.
Raster flow(const Raster& r, const Drainage& d);
/// The number (from 1) of the outlet each cell drains to, NaN for none. Outlets
/// are moved to the strongest flow within `snap` cells.
Raster watersheds(const Raster& r, const Drainage& d, const Raster& flow, std::span<const Pt> outlets, uint32_t snap);
/// The basins of every way off the grid of more than `least` cells.
Raster basins(const Raster& r, const Drainage& d, const Raster& flow, double least);
/// Streams where more than `least` cells drain, as lines from junction to junction
/// with `order` (Strahler's) and `cells`.
Layer streams(const Raster& r, const Drainage& d, const Raster& flow, double least);

/// Triangles that are nowhere further than `error` from the grid's heights, for
/// drawing in 3D: x east, y up, z south, in metres about `origin`.
struct TerrainMesh {
    std::vector<float> positions, normals, uvs;
    std::vector<uint32_t> indices;
    Pt origin;
    float low = 0, high = 0;
};
struct MeshOptions {
    double error = 1, steep = 1;
    double skirt = 0;    // metres of wall below the edges
    uint32_t most = 1025;  // samples along a side, a power of two and one
};
TerrainMesh terrainMesh(const Raster& r, const MeshOptions& o);

}  // namespace bro::geo
