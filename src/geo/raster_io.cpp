// GeoTIFFs: decoded by broimage, written here.

#include "geo/raster.h"

#include "util/parallel.h"

#include <broimage/geotiff.h>
#include <miniz.h>

#include <algorithm>
#include <cstring>

namespace bro::geo {

void Raster::size(uint32_t width, uint32_t height, uint32_t count, float fill) {
    if (!width || !height || !count) fail("a raster needs a width, a height and a band");
    if (static_cast<double>(width) * height * count > 4e9) fail("the raster would be larger than 16 GB");
    w = width, h = height, bands = count;
    v.assign(cells() * bands, fill);
}

Raster Raster::like(uint32_t count, float fill) const {
    Raster out;
    out.name = name;
    out.epsg = epsg;
    std::copy(m, m + 6, out.m);
    out.size(w, h, count, fill);
    return out;
}

Pt Raster::pixel(Pt p) const {
    const double det = m[1] * m[5] - m[2] * m[4], x = p.x - m[0], y = p.y - m[3];
    if (det == 0) return {kNaN, kNaN};
    return {(x * m[5] - y * m[2]) / det, (y * m[1] - x * m[4]) / det};
}

void Raster::setBox(const Box& b) {
    m[0] = b.x0, m[1] = (b.x1 - b.x0) / w, m[2] = 0;
    m[3] = b.y1, m[4] = 0, m[5] = (b.y0 - b.y1) / h;
}

Box Raster::box() const {
    Box b;
    for (const double x : {0.0, static_cast<double>(w)})
        for (const double y : {0.0, static_cast<double>(h)}) b.add(place(x, y));
    return b;
}

Pt Raster::cell(double row) const {
    const double x = std::hypot(m[1], m[4]), y = std::hypot(m[2], m[5]);
    if (!geographic()) return {x, y};
    const double lat = place(w / 2.0, row).y;
    return {x * kRad * kEarth * std::max(1e-6, std::cos(lat * kRad)), y * kRad * kEarth};
}

namespace {

RasterInfo infoOf(const broimage::GeoTiffInfo& g) {
    RasterInfo i;
    i.w = static_cast<uint32_t>(g.width), i.h = static_cast<uint32_t>(g.height);
    i.bands = static_cast<uint32_t>(g.channels), i.bits = static_cast<uint32_t>(g.bits_per_sample);
    i.tileW = static_cast<uint32_t>(g.tile_width), i.tileH = static_cast<uint32_t>(g.tile_height);
    i.epsg = g.epsg;
    i.type = g.sample_format == 3 ? "float" : g.sample_format == 2 ? "int" : "uint";
    if (g.model_transform.size() >= 16) {
        const auto& t = g.model_transform;
        const double m[6] = {t[3], t[0], t[1], t[7], t[4], t[5]};
        std::copy(m, m + 6, i.m);
        i.placed = true;
    } else if (g.has_pixel_scale && g.tiepoints.size() >= 6) {
        const auto& t = g.tiepoints;
        const double m[6] = {t[3] - t[0] * g.pixel_scale[0], g.pixel_scale[0], 0, t[4] + t[1] * g.pixel_scale[1], 0, -g.pixel_scale[1]};
        std::copy(m, m + 6, i.m);
        i.placed = true;
    }
    return i;
}

Raster rasterOf(const broimage::RasterF32& f, uint32_t x, uint32_t y) {
    const RasterInfo i = infoOf(f.info);
    Raster r;
    r.epsg = i.placed ? i.epsg : 0;
    std::copy(i.m, i.m + 6, r.m);
    const Pt corner = r.place(x, y);
    r.m[0] = corner.x, r.m[3] = corner.y;
    r.size(static_cast<uint32_t>(f.width), static_cast<uint32_t>(f.height), static_cast<uint32_t>(f.channels));
    const size_t n = r.cells(), c = r.bands;
    const auto none = static_cast<float>(f.info.nodata);
    const bool marked = f.info.has_nodata;
    for (size_t b = 0; b < c; ++b) {
        float* out = r.band(static_cast<uint32_t>(b));
        for (size_t k = 0; k < n; ++k) {
            const float s = f.samples[k * c + b];
            if (!marked || s != none) out[k] = s;
        }
    }
    return r;
}

broimage::RasterWindow windowOf(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (x > 0x7FFFFFFFu || y > 0x7FFFFFFFu || w > 0x7FFFFFFFu || h > 0x7FFFFFFFu) fail("the window is outside the raster");
    return {static_cast<int>(x), static_cast<int>(y), static_cast<int>(w), static_cast<int>(h)};
}

}  // namespace

RasterInfo rasterInfo(const std::string& path) {
    broimage::GeoTiffInfo g;
    std::string err;
    if (!broimage::read_geotiff_info_file(path, g, &err)) fail("the GeoTIFF could not be read: " + err);
    return infoOf(g);
}
RasterInfo rasterInfo(std::span<const uint8_t> b) {
    broimage::GeoTiffInfo g;
    std::string err;
    if (!broimage::read_geotiff_info_memory(b.data(), b.size(), g, &err)) fail("the GeoTIFF could not be read: " + err);
    return infoOf(g);
}
Raster readRaster(const std::string& path, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    broimage::RasterF32 f;
    std::string err;
    if (!broimage::decode_geotiff_file_f32(path, f, windowOf(x, y, w, h), &err)) fail("the GeoTIFF could not be read: " + err);
    return rasterOf(f, x, y);
}
Raster readRaster(std::span<const uint8_t> b, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    broimage::RasterF32 f;
    std::string err;
    if (!broimage::decode_geotiff_memory_f32(b.data(), b.size(), f, windowOf(x, y, w, h), &err)) fail("the GeoTIFF could not be read: " + err);
    return rasterOf(f, x, y);
}

// ---- writing -------------------------------------------------------------------------

namespace {

class TiffBytes {
public:
    explicit TiffBytes(bool big = false) : big_(big) {}
    std::vector<uint8_t> b;

    void u16(uint32_t v) { put(v, 2); }
    void u32(uint64_t v) { put(v, 4); }
    void f64(double v) {
        uint64_t bits;
        std::memcpy(&bits, &v, 8);
        put(bits, 8);
    }
    void put(uint64_t v, int n) {
        for (int i = 0; i < n; ++i) b.push_back(static_cast<uint8_t>(v >> 8 * (big_ ? n - 1 - i : i)));
    }

private:
    bool big_;
};

// A directory's entries, whose longer values follow it.
struct Directory {
    struct Entry {
        uint32_t tag, type;
        uint64_t count;
        TiffBytes value;
    };
    bool big = false;
    std::vector<Entry> entries;  // in order of their tags

    TiffBytes& add(uint32_t tag, uint32_t type, uint64_t count) {
        entries.push_back({tag, type, count, TiffBytes(big)});
        return entries.back().value;
    }
    void shorts(uint32_t tag, std::initializer_list<uint32_t> v) {
        TiffBytes& b = add(tag, 3, v.size());
        for (const uint32_t x : v) b.u16(x);
    }
    void repeated(uint32_t tag, uint32_t v, uint32_t n) {
        TiffBytes& b = add(tag, 3, n);
        for (uint32_t i = 0; i < n; ++i) b.u16(v);
    }
    void longs(uint32_t tag, const std::vector<uint64_t>& v) {
        TiffBytes& b = add(tag, 4, v.size());
        for (const uint64_t x : v) b.u32(x);
    }
    void doubles(uint32_t tag, std::initializer_list<double> v) {
        TiffBytes& b = add(tag, 12, v.size());
        for (const double x : v) b.f64(x);
    }
    size_t bytes() const {
        size_t n = 2 + entries.size() * 12 + 4;
        for (const Entry& e : entries)
            if (e.value.b.size() > 4) n += e.value.b.size() + (e.value.b.size() & 1);
        return n;
    }
    void write(TiffBytes& out, uint64_t next) const {
        uint64_t far = out.b.size() + 2 + entries.size() * 12 + 4;
        out.u16(static_cast<uint32_t>(entries.size()));
        for (const Entry& e : entries) {
            out.u16(e.tag);
            out.u16(e.type);
            out.u32(e.count);
            if (e.value.b.size() > 4) {
                out.u32(far);
                far += e.value.b.size() + (e.value.b.size() & 1);
            } else {
                std::vector<uint8_t> v = e.value.b;
                v.resize(4);
                out.b.insert(out.b.end(), v.begin(), v.end());
            }
        }
        out.u32(next);
        for (const Entry& e : entries) {
            if (e.value.b.size() <= 4) continue;
            out.b.insert(out.b.end(), e.value.b.begin(), e.value.b.end());
            if (e.value.b.size() & 1) out.b.push_back(0);
        }
    }
};

Raster halved(const Raster& r) {
    Raster o;
    o.epsg = r.epsg;
    o.size((r.w + 1) / 2, (r.h + 1) / 2, r.bands);
    util::parallelFor(size_t{o.h} * r.bands, 8, [&](size_t job) {
        const auto b = static_cast<uint32_t>(job / o.h), y = static_cast<uint32_t>(job % o.h);
        for (uint32_t x = 0; x < o.w; ++x) {
            float sum = 0;
            int n = 0;
            for (uint32_t k = 0; k < 4; ++k) {
                const uint32_t sx = x * 2 + (k & 1), sy = y * 2 + (k >> 1);
                if (sx >= r.w || sy >= r.h) continue;
                const float s = r.at(b, sx, sy);
                if (!std::isnan(s)) sum += s, ++n;
            }
            if (n) o.band(b)[size_t{o.w} * y + x] = sum / static_cast<float>(n);
        }
    });
    return o;
}

constexpr uint32_t kTile = 256;

std::vector<uint8_t> packTile(const Raster& r, Store store, uint32_t band, uint32_t tx, uint32_t ty) {
    const size_t size = store == Store::Float32 ? 4 : store == Store::Uint8 ? 1 : 2;
    std::vector<uint8_t> raw(size_t{kTile} * kTile * size);
    for (uint32_t y = 0; y < kTile; ++y)
        for (uint32_t x = 0; x < kTile; ++x) {
            const uint32_t sx = tx * kTile + x, sy = ty * kTile + y;
            const float s = sx < r.w && sy < r.h ? r.at(band, sx, sy) : std::numeric_limits<float>::quiet_NaN();
            uint8_t* to = raw.data() + (size_t{y} * kTile + x) * size;
            if (store == Store::Float32) std::memcpy(to, &s, 4);
            else if (store == Store::Uint8) *to = std::isnan(s) ? 0 : static_cast<uint8_t>(std::clamp(std::round(s), 0.0f, 255.0f));
            else if (store == Store::Uint16) {
                const uint16_t k = std::isnan(s) ? uint16_t{0} : static_cast<uint16_t>(std::clamp(std::round(s), 0.0f, 65535.0f));
                std::memcpy(to, &k, 2);
            } else {
                const int16_t k = std::isnan(s) ? int16_t{-32768} : static_cast<int16_t>(std::clamp(std::round(s), -32767.0f, 32767.0f));
                std::memcpy(to, &k, 2);
            }
        }
    mz_ulong n = mz_compressBound(static_cast<mz_ulong>(raw.size()));
    std::vector<uint8_t> out(n);
    if (mz_compress2(out.data(), &n, raw.data(), static_cast<mz_ulong>(raw.size()), 6) != 0) fail("a tile could not be compressed");
    out.resize(n);
    return out;
}

}  // namespace

std::vector<uint8_t> writeRaster(const Raster& r, Store store, bool overviews) {
    std::vector<Raster> smaller;
    if (overviews)
        for (const Raster* last = &r; last->w > kTile || last->h > kTile;) {
            Raster half = halved(*last);
            smaller.push_back(std::move(half));
            last = &smaller.back();
            if (smaller.size() > 24) break;
        }
    std::vector<const Raster*> levels{&r};
    for (const Raster& s : smaller) levels.push_back(&s);

    std::vector<std::vector<std::vector<uint8_t>>> tiles(levels.size());
    for (size_t k = 0; k < levels.size(); ++k) {
        const Raster& l = *levels[k];
        const uint32_t across = (l.w + kTile - 1) / kTile, down = (l.h + kTile - 1) / kTile;
        tiles[k].resize(size_t{across} * down * l.bands);
        util::parallelFor(tiles[k].size(), 1, [&](size_t i) {
            const size_t plane = size_t{across} * down;
            tiles[k][i] = packTile(l, store, static_cast<uint32_t>(i / plane), static_cast<uint32_t>(i % plane % across), static_cast<uint32_t>(i % plane / across));
        });
    }
    const auto directory = [&](size_t k, uint64_t dataAt) {
        const Raster& l = *levels[k];
        Directory d;
        if (k) d.longs(254, {1});
        d.longs(256, {l.w});
        d.longs(257, {l.h});
        d.repeated(258, store == Store::Float32 ? 32 : store == Store::Uint8 ? 8 : 16, l.bands);
        d.shorts(259, {8});  // deflate
        d.shorts(262, {1});
        d.shorts(277, {l.bands});
        d.shorts(284, {l.bands > 1 ? 2u : 1u});  // a band after another
        d.shorts(322, {kTile});
        d.shorts(323, {kTile});
        std::vector<uint64_t> at, bytes;
        for (const auto& t : tiles[k]) {
            at.push_back(dataAt);
            bytes.push_back(t.size());
            dataAt += t.size();
        }
        d.longs(324, at);
        d.longs(325, bytes);
        if (l.bands > 1) d.repeated(338, 0, l.bands - 1);
        d.repeated(339, store == Store::Float32 ? 3 : store == Store::Int16 ? 2 : 1, l.bands);
        if (k == 0) {
            if (r.m[2] == 0 && r.m[4] == 0) {
                d.doubles(33550, {r.m[1], -r.m[5], 0});
                d.doubles(33922, {0, 0, 0, r.m[0], r.m[3], 0});
            } else d.doubles(34264, {r.m[1], r.m[2], 0, r.m[0], r.m[4], r.m[5], 0, r.m[3], 0, 0, 0, 0, 0, 0, 0, 1});
            if (r.epsg) {
                const bool lonLat = r.geographic();
                d.shorts(34735, {1, 1, 0, 3, 1024, 0, 1, lonLat ? 2u : 1u, 1025, 0, 1, 1, lonLat ? 2048u : 3072u, 0, 1, static_cast<uint32_t>(r.epsg)});
            }
        }
        const std::string none = store == Store::Float32 ? "nan" : store == Store::Int16 ? "-32768" : "0";
        TiffBytes& text = d.add(42113, 2, none.size() + 1);
        for (const char c : none) text.b.push_back(static_cast<uint8_t>(c));
        text.b.push_back(0);
        return d;
    };
    // Sizes do not hang on where the data is, so the directories are laid out
    // first, and the data of the smallest overview comes right after them.
    std::vector<uint64_t> at(levels.size()), data(levels.size());
    uint64_t end = 8;
    for (size_t k = 0; k < levels.size(); ++k) {
        at[k] = end;
        end += directory(k, 0).bytes();
    }
    for (size_t k = levels.size(); k-- > 0;) {
        data[k] = end;
        for (const auto& t : tiles[k]) end += t.size();
    }
    if (end > 0xFFFFFFF0ull) fail("the GeoTIFF would be larger than 4 GB");
    TiffBytes out;
    out.b.reserve(static_cast<size_t>(end));
    out.b = {'I', 'I', 42, 0, 8, 0, 0, 0};
    for (size_t k = 0; k < levels.size(); ++k) directory(k, data[k]).write(out, k + 1 < levels.size() ? at[k + 1] : 0);
    for (size_t k = levels.size(); k-- > 0;)
        for (const auto& t : tiles[k]) out.b.insert(out.b.end(), t.begin(), t.end());
    return std::move(out.b);
}

// ---- a tile on its own -----------------------------------------------------------------

void tileInto(Raster& out, std::span<const uint8_t> bytes, const TiffTile& t, int64_t x, int64_t y, uint32_t band, double none) {
    if (!t.w || !t.h || t.w > 65536 || t.h > 65536 || !t.samples || t.samples > 4096) fail("the TIFF's tiles are of no size that is read");
    Directory d;
    d.big = t.big;
    d.longs(256, {t.w});
    d.longs(257, {t.h});
    d.repeated(258, t.bits, t.samples);
    d.shorts(259, {t.compression});
    d.shorts(262, {1});
    d.shorts(266, {t.fillOrder});
    d.longs(273, {0});  // one strip
    d.shorts(277, {t.samples});
    d.longs(278, {t.h});
    d.longs(279, {bytes.size()});
    d.shorts(284, {1});
    d.shorts(317, {t.predictor});
    d.repeated(339, t.format, t.samples);
    const uint64_t at = 8 + d.bytes();
    d.entries[6].value.b.clear();
    d.entries[6].value.u32(at);
    TiffBytes file(t.big);
    file.b = t.big ? std::vector<uint8_t>{'M', 'M'} : std::vector<uint8_t>{'I', 'I'};
    file.u16(42);
    file.u32(8);
    d.write(file, 0);
    file.b.insert(file.b.end(), bytes.begin(), bytes.end());
    broimage::RasterF32 f;
    std::string err;
    if (!broimage::decode_geotiff_memory_f32(file.b.data(), file.b.size(), f, {}, &err)) fail("a tile of the GeoTIFF could not be read: " + err);
    const auto gap = static_cast<float>(none);
    for (uint32_t s = 0; s < t.samples && band + s < out.bands; ++s) {
        float* to = out.band(band + s);
        for (uint32_t r = 0; r < t.h; ++r) {
            const int64_t oy = y + r;
            if (oy < 0 || oy >= out.h) continue;
            for (uint32_t c = 0; c < t.w; ++c) {
                const int64_t ox = x + c;
                if (ox < 0 || ox >= out.w) continue;
                const float k = f.samples[(size_t{r} * t.w + c) * t.samples + s];
                to[static_cast<size_t>(oy) * out.w + static_cast<size_t>(ox)] = k == gap ? std::numeric_limits<float>::quiet_NaN() : k;
            }
        }
    }
}

}  // namespace bro::geo
