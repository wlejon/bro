// Conic gradients, as meshes of thin sectors (Coons patches): within one the
// colour changes with the angle alone, as evenly as CSS has it.

#include "pdf/write/content.h"
#include "pdf/write/painter.h"
#include "pdf/write/stops.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bro::pdf::write {

namespace {

constexpr double kTurn = 6.283185307179586;
constexpr float kWidest = 1.0f / 32;   // of a sector, in turns
constexpr size_t kMostSectors = 20000;

struct Sector {
    float from, to;   // turns, clockwise from the right
    gfx::Color a, b;
};

gfx::Color mixed(const gfx::Color& a, const gfx::Color& b, float t) {
    const auto mix = [t](float x, float y) { return x + (y - x) * t; };
    return {mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), mix(a.a, b.a)};
}

// The part of the turn between two places on it, cut to one turn and into sectors.
void add(std::vector<Sector>& to, float from, float till, const gfx::Color& a, const gfx::Color& b) {
    const float lo = std::max(from, 0.0f), hi = std::min(till, 1.0f);
    if (!(hi > lo)) return;
    const int n = std::max(1, int(std::ceil((hi - lo) / kWidest)));
    const auto at = [&](float t) { return till > from ? mixed(a, b, std::clamp((t - from) / (till - from), 0.0f, 1.0f)) : a; };
    for (int k = 0; k < n; ++k) {
        const float s = lo + (hi - lo) * float(k) / float(n), e = k + 1 == n ? hi : lo + (hi - lo) * float(k + 1) / float(n);
        to.push_back({s, e, at(s), at(e)});
    }
}

class Mesh {
public:
    Mesh(gfx::Point centre, double radius) : centre_(centre), radius_(radius), reach_(radius * 1.05) {}

    void sector(const Sector& s, bool coverage) {
        put(0, 1);   // joined to no other
        const double a = s.from * kTurn, b = s.to * kTurn;
        const double k = 4.0 / 3 * std::tan((b - a) / 4) * radius_;
        const double ax = std::cos(a), ay = std::sin(a), bx = std::cos(b), by = std::sin(b);
        const auto along = [&](double x, double y, double t) { point(x * radius_ * t, y * radius_ * t); };
        point(0, 0);
        along(ax, ay, 1.0 / 3);
        along(ax, ay, 2.0 / 3);
        along(ax, ay, 1);
        point(ax * radius_ - ay * k, ay * radius_ + ax * k);
        point(bx * radius_ + by * k, by * radius_ - bx * k);
        along(bx, by, 1);
        along(bx, by, 2.0 / 3);
        along(bx, by, 1.0 / 3);
        for (int n = 0; n < 3; ++n) point(0, 0);
        for (const gfx::Color* c : {&s.a, &s.a, &s.b, &s.b}) {
            if (coverage) {
                value(c->a);
            } else {
                value(c->r);
                value(c->g);
                value(c->b);
            }
        }
    }
    std::string dictionary(bool coverage) const {
        std::string out = "/ShadingType 6 /ColorSpace " + std::string(coverage ? "/DeviceGray" : "/DeviceRGB") +
                          " /BitsPerCoordinate 24 /BitsPerComponent 16 /BitsPerFlag 8 /Decode [";
        putNums(out, {centre_.x - reach_, centre_.x + reach_, centre_.y - reach_, centre_.y + reach_}, 4);
        return out + (coverage ? "0 1]" : "0 1 0 1 0 1]");
    }
    const std::string& bytes() const { return bytes_; }

private:
    void put(uint32_t v, int bytes) {
        for (int k = bytes - 1; k >= 0; --k) bytes_ += char(v >> (8 * k) & 0xFF);
    }
    void point(double x, double y) {
        for (const double v : {x, y}) put(uint32_t(std::lround(std::clamp((v / reach_ + 1) / 2, 0.0, 1.0) * 0xFFFFFF)), 3);
    }
    void value(float v) { put(uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535)), 2); }

    gfx::Point centre_;
    double radius_, reach_;
    std::string bytes_;
};

} // namespace

bool Painter::conic(const gfx::Shader& shader, const gfx::Rect& user, float alpha, gfx::Blend blend) {
    std::vector<gfx::GradientStop> stops = ordered(shader.stops);
    const float span = shader.t1 - shader.t0;
    if (stops.empty() || span == 0) return true;
    if (!shader.straightMix) stops = stepped(stops);
    bool ok = false;
    const gfx::Matrix back = shader.local.inverse(&ok);
    if (!ok) return true;

    // Where a turn begins and ends among the stops.
    const float begin = -shader.t0 / span, end = (1 - shader.t0) / span, low = std::min(begin, end), high = std::max(begin, end);
    const bool again = shader.tile == gfx::Tile::Repeat || shader.tile == gfx::Tile::Mirror;
    if (again) {
        if (!(high - low < kMostPeriods)) return false;
        const int first = int(std::floor(low)), last = std::max(first + 1, int(std::ceil(high)));
        stops = repeated(stops, first, last, shader.tile == gfx::Tile::Mirror);
    } else if (shader.tile == gfx::Tile::Clamp) {
        if (low < stops.front().at) stops.insert(stops.begin(), gfx::GradientStop{low, gfx::Color(stops.front().color)});
        if (high > stops.back().at) stops.push_back(gfx::GradientStop{high, gfx::Color(stops.back().color)});
    }

    std::vector<Sector> sectors;
    for (size_t k = 1; k < stops.size(); ++k) {
        const gfx::GradientStop &a = stops[k - 1], &b = stops[k];
        const float from = shader.t0 + a.at * span, to = shader.t0 + b.at * span;
        if (span > 0) add(sectors, from, to, a.color, b.color);
        else add(sectors, to, from, b.color, a.color);
        if (sectors.size() > kMostSectors) return false;
    }
    if (sectors.empty()) return true;

    double radius = 0;
    for (const gfx::Point& corner : {gfx::Point{user.left, user.top}, gfx::Point{user.right, user.top},
                                     gfx::Point{user.right, user.bottom}, gfx::Point{user.left, user.bottom}})
        radius = std::max(radius, double((back.map(corner) - shader.p0).length()));
    if (!std::isfinite(radius)) return false;
    radius = radius * 1.01 + 1;

    Mesh colour(shader.p0, radius), coverage(shader.p0, radius);
    const float first = sectors.front().a.a;
    bool even = true;
    for (const Sector& s : sectors) {
        colour.sector(s, false);
        coverage.sector(s, true);
        even = even && s.a.a == first && s.b.a == first;
    }
    // Outside its ends one that does not go on is clear, which no sector says.
    const int mask = even ? 0 : pool_.onceStream(coverage.dictionary(true), coverage.bytes());
    const int shading = pool_.onceStream(colour.dictionary(false), colour.bytes());
    std::string place;
    putMatrix(place, now_.matrix * shader.local);
    useShading(shading, mask, place, even ? alpha * first : alpha, blend);
    return true;
}

} // namespace bro::pdf::write
