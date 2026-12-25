#include "pdf/read/shading.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>

namespace bro::pdf::read {

namespace {

using gfx::Color;
using gfx::Point;

/// A shading's colours: by a parameter through its function, or by components.
class Colours {
public:
    Colours(Document& doc, const Object& shading, ColorSpaceRef space, const Rendering& how)
        : space_(std::move(space)), function_(Function::load(doc, shading.dict()["Function"])), how_(how) {
        if (function_ && function_->outputs() < space_->components) function_ = nullptr;
    }
    const Function* function() const { return function_.get(); }
    int components() const { return function_ ? 1 : space_->components; }
    Color of(const float* in) const {
        if (!function_) return space_->rgb(in, how_);
        float out[kMostComponents] = {};
        (*function_)(in, out);
        return space_->rgb(out, how_);
    }

private:
    ColorSpaceRef space_;
    FunctionRef function_;
    Rendering how_;
};

/// A picture over (part of) the clip, `step` pixels to each of its own.
struct Sheet {
    gfx::IRect at;
    int step = 1, w = 0, h = 0;
    std::shared_ptr<Bytes> rgba;

    Sheet(const gfx::IRect& clip, int64_t most) : at(clip) {
        while (int64_t{at.width()} * at.height() / step / step > most) ++step;
        w = std::max(1, (at.width() + step - 1) / step);
        h = std::max(1, (at.height() + step - 1) / step);
        rgba = std::make_shared<Bytes>(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, uint8_t{0});
    }
    Point pixel(int x, int y) const {
        return {static_cast<float>(at.left) + (static_cast<float>(x) + 0.5f) * static_cast<float>(step),
                static_cast<float>(at.top) + (static_cast<float>(y) + 0.5f) * static_cast<float>(step)};
    }
    void put(int x, int y, const Color& c) {
        uint8_t* p = rgba->data() + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4;
        const auto byte = [](float v) { return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255 + 0.5f); };
        p[0] = byte(c.r);
        p[1] = byte(c.g);
        p[2] = byte(c.b);
        p[3] = byte(c.a);
    }
    gfx::ShaderRef shader(const gfx::Matrix& fromPixels) const {
        const float s = static_cast<float>(step);
        return gfx::Shader::picture(gfx::Image::wrap(rgba->data(), w, h, false, rgba), gfx::Tile::None, gfx::Tile::None,
                                    {step > 1 ? gfx::Sampling::Filter::Linear : gfx::Sampling::Filter::Nearest, false},
                                    fromPixels * gfx::Matrix{s, 0, 0, s, static_cast<float>(at.left), static_cast<float>(at.top)});
    }
};

struct Vertex {
    Point at;
    Color color;
    float t = 0;
};

/// Triangles whose corners' colours, or parameters, run into one another.
class Mesh {
public:
    Mesh(Document& doc, const Object& shading, const Colours& colours, const gfx::Matrix& toPixels, Sheet& sheet)
        : doc_(doc), colours_(colours), toPixels_(toPixels), sheet_(sheet), data_(doc.bytes(shading)) {
        const std::vector<double> d = doc.numbers(shading.dict()["Decode"]);
        for (const double v : d) decode_.push_back(static_cast<float>(v));
        const size_t need = 4 + 2 * static_cast<size_t>(colours.components());
        while (decode_.size() < need) decode_.push_back(static_cast<float>(decode_.size() & 1));
        xyBits_ = std::clamp(doc.at(shading, "BitsPerCoordinate").integer(16), 1, 32);
        colorBits_ = std::clamp(doc.at(shading, "BitsPerComponent").integer(8), 1, 16);
        flagBits_ = std::clamp(doc.at(shading, "BitsPerFlag").integer(8), 2, 8);
        if (colours.function()) {
            table_.resize(256);
            for (size_t i = 0; i < 256; ++i) {
                const float t = decode_[4] + (decode_[5] - decode_[4]) * static_cast<float>(i) / 255;
                table_[i] = colours.of(&t);
            }
        }
    }

    void freeTriangles() {
        Vertex a, b, c;
        while (more()) {
            const uint32_t flag = bits(flagBits_) & 3;
            Vertex v = vertex();
            bit_ = (bit_ + 7) & ~size_t{7};
            if (flag == 0) {
                a = v;
                bits(flagBits_);
                b = vertex();
                bit_ = (bit_ + 7) & ~size_t{7};
                bits(flagBits_);
                c = vertex();
                bit_ = (bit_ + 7) & ~size_t{7};
            } else {
                if (flag == 1) a = b;
                b = c;
                c = v;
            }
            triangle(a, b, c);
        }
    }
    void lattice(int across) {
        if (across < 2 || across > 1 << 20) return;
        std::vector<Vertex> above, row;
        while (more()) {
            row.clear();
            for (int i = 0; i < across && more(); ++i) {
                row.push_back(vertex());
                bit_ = (bit_ + 7) & ~size_t{7};
            }
            if (row.size() < static_cast<size_t>(across)) return;
            for (size_t i = 0; !above.empty() && i + 1 < row.size(); ++i) {
                triangle(above[i], above[i + 1], row[i]);
                triangle(above[i + 1], row[i], row[i + 1]);
            }
            above.swap(row);
        }
    }
    void patches(bool tensor) {
        std::array<Point, 16> p{}, old{};
        std::array<Vertex, 4> c{}, was{};
        bool first = true;
        while (more()) {
            uint32_t flag = bits(flagBits_) & 3;
            if (first) flag = 0;
            first = false;
            size_t from = 0, colour = 0;
            if (flag) {
                for (size_t i = 0; i < 4; ++i) p[i] = old[(flag * 3 + i) % 12];
                c[0] = was[flag];
                c[1] = was[(flag + 1) % 4];
                from = 4;
                colour = 2;
            }
            for (size_t i = from; i < (tensor ? 16u : 12u); ++i) p[i] = point();
            for (size_t i = colour; i < 4; ++i) colourOf(c[i]);
            bit_ = (bit_ + 7) & ~size_t{7};
            patch(p, c, tensor);
            old = p;
            was = c;
        }
    }

private:
    bool more() { return !doc_.budget.spent() && bit_ + static_cast<size_t>(xyBits_) * 2 <= data_.size() * 8; }
    uint32_t bits(int n) {
        uint32_t v = 0;
        for (int left = n; left > 0;) {
            if (bit_ / 8 >= data_.size()) {
                bit_ += static_cast<size_t>(left);
                return left >= 32 ? 0 : v << left;
            }
            const int offset = static_cast<int>(bit_ & 7), here = std::min(left, 8 - offset);
            v = v << here | (static_cast<uint32_t>(data_[bit_ / 8]) >> (8 - offset - here) & ((1u << here) - 1));
            bit_ += static_cast<size_t>(here);
            left -= here;
        }
        return v;
    }
    float scaled(int n, size_t at) {
        const double most = std::pow(2.0, n) - 1;
        const float t = static_cast<float>(bits(n) / most);
        return decode_[at] + t * (decode_[at + 1] - decode_[at]);
    }
    Point point() {
        const float x = scaled(xyBits_, 0), y = scaled(xyBits_, 2);
        return toPixels_.map(Point{x, y});
    }
    void colourOf(Vertex& v) {
        float c[kMostComponents] = {};
        const size_t n = static_cast<size_t>(std::min(colours_.components(), kMostComponents));
        for (size_t i = 0; i < n; ++i) c[i] = scaled(colorBits_, 4 + 2 * i);
        if (table_.empty()) v.color = colours_.of(c);
        else v.t = decode_[5] != decode_[4] ? (c[0] - decode_[4]) / (decode_[5] - decode_[4]) : 0;
    }
    Vertex vertex() {
        Vertex v;
        v.at = point();
        colourOf(v);
        return v;
    }

    void triangle(const Vertex& a, const Vertex& b, const Vertex& c) {
        const float area = gfx::cross(b.at - a.at, c.at - a.at);
        if (!std::isfinite(area) || std::fabs(area) < 1e-9f) return;
        const float step = static_cast<float>(sheet_.step), left = static_cast<float>(sheet_.at.left), top = static_cast<float>(sheet_.at.top);
        const auto bound = [&](float v, float from, int most) { return static_cast<int>(std::clamp((v - from) / step, 0.0f, static_cast<float>(most))); };
        const int x0 = bound(std::min({a.at.x, b.at.x, c.at.x}), left, sheet_.w), x1 = bound(std::max({a.at.x, b.at.x, c.at.x}) + step, left, sheet_.w);
        const int y0 = bound(std::min({a.at.y, b.at.y, c.at.y}), top, sheet_.h), y1 = bound(std::max({a.at.y, b.at.y, c.at.y}) + step, top, sheet_.h);
        constexpr float kEdge = -1e-4f;   // neighbours share their edge rather than leave a gap
        for (int y = y0; y < y1; ++y) {
            if (!(y & 63) && doc_.budget.spent()) return;
            for (int x = x0; x < x1; ++x) {
                const Point p = sheet_.pixel(x, y);
                const float u = gfx::cross(c.at - b.at, p - b.at) / area, v = gfx::cross(a.at - c.at, p - c.at) / area, w = 1 - u - v;
                if (u < kEdge || v < kEdge || w < kEdge) continue;
                if (!table_.empty()) {
                    const float t = u * a.t + v * b.t + w * c.t;
                    sheet_.put(x, y, table_[static_cast<size_t>(std::clamp(t, 0.0f, 1.0f) * 255)]);
                } else {
                    sheet_.put(x, y, {u * a.color.r + v * b.color.r + w * c.color.r, u * a.color.g + v * b.color.g + w * c.color.g,
                                      u * a.color.b + v * b.color.b + w * c.color.b, 1});
                }
            }
        }
    }

    void patch(const std::array<Point, 16>& p, const std::array<Vertex, 4>& c, bool tensor) {
        Point g[4][4];
        g[0][0] = p[0]; g[0][1] = p[1]; g[0][2] = p[2]; g[0][3] = p[3];
        g[1][3] = p[4]; g[2][3] = p[5]; g[3][3] = p[6]; g[3][2] = p[7];
        g[3][1] = p[8]; g[3][0] = p[9]; g[2][0] = p[10]; g[1][0] = p[11];
        if (tensor) {
            g[1][1] = p[12]; g[1][2] = p[13]; g[2][2] = p[14]; g[2][1] = p[15];
        } else {
            // Coons: the middle follows from the edges. `i` and `j` are the corner nearest.
            for (const int i : {0, 3})
                for (const int j : {0, 3}) {
                    const int i1 = i ? 2 : 1, j1 = j ? 2 : 1, k = 3 - i, l = 3 - j;
                    g[i1][j1] = (g[i][j] * -4 + (g[i][j1] + g[i1][j]) * 6 - (g[i][l] + g[k][j]) * 2 + (g[k][j1] + g[i1][l]) * 3 - g[k][l]) * (1.0f / 9);
                }
        }
        float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
        for (const auto& row : g)
            for (const Point& q : row) {
                x0 = std::min(x0, q.x); x1 = std::max(x1, q.x);
                y0 = std::min(y0, q.y); y1 = std::max(y1, q.y);
            }
        if (!(x1 > static_cast<float>(sheet_.at.left) && x0 < static_cast<float>(sheet_.at.right) && y1 > static_cast<float>(sheet_.at.top) &&
              y0 < static_cast<float>(sheet_.at.bottom)))
            return;
        const int n = static_cast<int>(std::clamp(std::max(x1 - x0, y1 - y0) / 8, 2.0f, 20.0f));
        const auto cubic = [](const Point& a, const Point& b, const Point& d, const Point& e, float t) {
            const float s = 1 - t;
            return a * (s * s * s) + b * (3 * s * s * t) + d * (3 * s * t * t) + e * (t * t * t);
        };
        std::vector<Vertex> above, row;
        for (int i = 0; i <= n; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(n);
            row.clear();
            for (int j = 0; j <= n; ++j) {
                const float v = static_cast<float>(j) / static_cast<float>(n);
                Vertex q;
                Point along[4];
                for (int k = 0; k < 4; ++k) along[k] = cubic(g[k][0], g[k][1], g[k][2], g[k][3], v);
                q.at = cubic(along[0], along[1], along[2], along[3], u);
                const float w[4] = {(1 - u) * (1 - v), (1 - u) * v, u * v, u * (1 - v)};
                q.color = {0, 0, 0, 1};
                for (size_t k = 0; k < 4; ++k) {
                    q.t += w[k] * c[k].t;
                    q.color.r += w[k] * c[k].color.r;
                    q.color.g += w[k] * c[k].color.g;
                    q.color.b += w[k] * c[k].color.b;
                }
                row.push_back(q);
            }
            for (size_t j = 0; !above.empty() && j + 1 < row.size(); ++j) {
                triangle(above[j], above[j + 1], row[j]);
                triangle(above[j + 1], row[j], row[j + 1]);
            }
            above.swap(row);
        }
    }

    Document& doc_;
    const Colours& colours_;
    gfx::Matrix toPixels_;
    Sheet& sheet_;
    Bytes data_;
    size_t bit_ = 0;
    std::vector<float> decode_;
    int xyBits_, colorBits_, flagBits_;
    std::vector<Color> table_;
};

} // namespace

Shading makeShading(Document& doc, const Object& object, const Object& resources, const gfx::Matrix& toPixels, const gfx::Matrix& fromPixels,
                    const gfx::IRect& clip, const Rendering& how) {
    Shading out;
    const Object shading = doc.resolve(object);
    const Dict& d = shading.dict();
    const ColorSpaceRef space = ColorSpace::load(doc, d["ColorSpace"].isNull() ? d["CS"] : d["ColorSpace"], resources);
    if (!space || space->kind == ColorSpace::Kind::Pattern || clip.empty()) return out;
    const auto numbers = [&](std::string_view key) { return doc.numbers(d[key]); };
    if (const std::vector<double> b = numbers("Background"); static_cast<int>(b.size()) >= space->components && !b.empty()) {
        float c[kMostComponents] = {};
        for (size_t i = 0; i < b.size() && i < static_cast<size_t>(kMostComponents); ++i) c[i] = static_cast<float>(b[i]);
        out.background = space->rgb(c, how);
    }
    if (const std::vector<double> b = numbers("BBox"); b.size() >= 4)
        out.box = gfx::Rect{static_cast<float>(b[0]), static_cast<float>(b[1]), static_cast<float>(b[2]), static_cast<float>(b[3])}.sorted();
    const Colours colours(doc, shading, space, how);
    const int type = doc.at(d, "ShadingType").integer();
    const auto f = [](double v) { return static_cast<float>(v); };

    if (type == 2 || type == 3) {
        const std::vector<double> c = numbers("Coords");
        if (c.size() < (type == 2 ? 4u : 6u) || !colours.function()) return out;
        std::vector<double> domain = numbers("Domain");
        if (domain.size() < 2) domain = {0, 1};
        const std::vector<Object> extend = doc.list(d["Extend"]);
        const bool before = !extend.empty() && extend[0].boolean(), after = extend.size() > 1 && extend[1].boolean();
        std::vector<gfx::GradientStop> stops;
        constexpr int kStops = 128;
        for (int i = 0; i <= kStops; ++i) {
            const float at = static_cast<float>(i) / kStops;
            const float t = f(domain[0] + (domain[1] - domain[0]) * at);
            stops.push_back({at, colours.of(&t)});
        }
        // An end that is not carried on is cut by a stop that is clear.
        const gfx::GradientStop start{0, stops.front().color.withAlpha(0)}, end{1, stops.back().color.withAlpha(0)};
        if (!before) stops.insert(stops.begin(), start);
        if (!after) stops.push_back(end);
        const gfx::Matrix local = fromPixels * toPixels;
        if (type == 2) out.shader = gfx::Shader::linear({f(c[0]), f(c[1])}, {f(c[2]), f(c[3])}, std::move(stops), gfx::Tile::Clamp, local);
        else
            out.shader = gfx::Shader::radial({f(c[0]), f(c[1])}, std::max(0.0f, f(c[2])), {f(c[3]), f(c[4])}, std::max(0.0f, f(c[5])), std::move(stops),
                                             gfx::Tile::Clamp, local);
        return out;
    }
    if (type == 1) {
        if (!colours.function() || colours.function()->inputs() != 2) return out;
        std::vector<double> domain = numbers("Domain");
        if (domain.size() < 4) domain = {0, 1, 0, 1};
        const std::vector<double> m = numbers("Matrix");
        gfx::Matrix own;
        if (m.size() >= 6) own = {f(m[0]), f(m[1]), f(m[2]), f(m[3]), f(m[4]), f(m[5])};
        bool ok = false;
        const gfx::Matrix back = (toPixels * own).inverse(&ok);
        if (!ok) return out;
        Sheet sheet(clip, 1 << 19);
        doc.budget.take(sheet.rgba->size());
        for (int y = 0; y < sheet.h && !doc.budget.spent(); ++y)
            for (int x = 0; x < sheet.w; ++x) {
                const Point p = back.map(sheet.pixel(x, y));
                if (p.x < f(domain[0]) || p.x > f(domain[1]) || p.y < f(domain[2]) || p.y > f(domain[3])) continue;
                const float in[2] = {p.x, p.y};
                sheet.put(x, y, colours.of(in));
            }
        out.shader = sheet.shader(fromPixels);
        return out;
    }
    if (type >= 4 && type <= 7 && shading.isStream()) {
        Sheet sheet(clip, 1 << 24);
        doc.budget.take(sheet.rgba->size());
        Mesh mesh(doc, shading, colours, toPixels, sheet);
        if (type == 4) mesh.freeTriangles();
        else if (type == 5) mesh.lattice(doc.at(d, "VerticesPerRow").integer());
        else mesh.patches(type == 7);
        out.shader = sheet.shader(fromPixels);
    }
    return out;
}

} // namespace bro::pdf::read
