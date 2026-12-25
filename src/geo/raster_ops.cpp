// Rasters warped, joined, calculated with, and to and from features.

#include "geo/crs.h"
#include "geo/raster.h"
#include "util/from_chars.h"
#include "util/parallel.h"

#include <algorithm>
#include <charconv>
#include <map>

namespace bro::geo {

namespace {
constexpr float kGap = std::numeric_limits<float>::quiet_NaN();
}

bool pickOf(std::string_view n, Pick& out) {
    if (n == "nearest") out = Pick::Nearest;
    else if (n == "bilinear") out = Pick::Bilinear;
    else if (n == "cubic") out = Pick::Cubic;
    else if (n == "average") out = Pick::Average;
    else if (n == "mode") out = Pick::Mode;
    else return false;
    return true;
}

bool joinOf(std::string_view n, Join& out) {
    if (n == "first") out = Join::First;
    else if (n == "last") out = Join::Last;
    else if (n == "min") out = Join::Least;
    else if (n == "max") out = Join::Most;
    else if (n == "mean") out = Join::Mean;
    else if (n == "feather") out = Join::Feather;
    else return false;
    return true;
}

float sample(const Raster& r, uint32_t b, double col, double row, Pick pick) {
    // A place on the rim is in it, though it came out of a projection a hair beyond.
    constexpr double kHair = 1e-6;
    if (!(col >= -kHair && row >= -kHair && col <= r.w + kHair && row <= r.h + kHair)) return kGap;
    const auto cx = std::min(static_cast<uint32_t>(col), r.w - 1), cy = std::min(static_cast<uint32_t>(row), r.h - 1);
    if (pick == Pick::Nearest || pick == Pick::Mode) return r.at(b, cx, cy);
    const double x = col - 0.5, y = row - 0.5;
    const double fx = std::floor(x), fy = std::floor(y), tx = x - fx, ty = y - fy;
    const auto read = [&](double px, double py) {
        return r.at(b, static_cast<uint32_t>(std::clamp(px, 0.0, r.w - 1.0)), static_cast<uint32_t>(std::clamp(py, 0.0, r.h - 1.0)));
    };
    if (pick == Pick::Cubic) {
        const auto weights = [](double t, double (&k)[4]) {  // Catmull and Rom's
            k[0] = ((-0.5 * t + 1) * t - 0.5) * t;
            k[1] = (1.5 * t - 2.5) * t * t + 1;
            k[2] = ((-1.5 * t + 2) * t + 0.5) * t;
            k[3] = (0.5 * t - 0.5) * t * t;
        };
        double kx[4], ky[4], sum = 0;
        weights(tx, kx);
        weights(ty, ky);
        for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 4; ++i) sum += kx[i] * ky[j] * read(fx + i - 1, fy + j - 1);
        if (!std::isnan(sum)) return static_cast<float>(sum);
    }
    // What there is of the four around it, as long as the pixel itself has a value.
    if (std::isnan(r.at(b, cx, cy))) return kGap;
    double sum = 0, weight = 0;
    for (int k = 0; k < 4; ++k) {
        const float s = read(fx + (k & 1), fy + (k >> 1));
        const double q = ((k & 1) ? tx : 1 - tx) * ((k >> 1) ? ty : 1 - ty);
        if (!std::isnan(s)) sum += q * s, weight += q;
    }
    return weight > 0 ? static_cast<float>(sum / weight) : kGap;
}

namespace {

// Over the parallelogram a pixel of the target covers: the mean, or the commonest.
float gather(const Raster& r, uint32_t b, Pt at, Pt dx, Pt dy, Pick pick) {
    const auto steps = [](Pt d) { return static_cast<int>(std::clamp(std::ceil(std::max(std::fabs(d.x), std::fabs(d.y))), 1.0, 64.0)); };
    const int nx = steps(dx), ny = steps(dy);
    double sum = 0;
    int n = 0;
    std::vector<std::pair<float, int>> seen;
    for (int j = 0; j < ny; ++j)
        for (int i = 0; i < nx; ++i) {
            const double u = (i + 0.5) / nx - 0.5, v = (j + 0.5) / ny - 0.5;
            const float s = sample(r, b, at.x + u * dx.x + v * dy.x, at.y + u * dx.y + v * dy.y, Pick::Nearest);
            if (std::isnan(s)) continue;
            if (pick == Pick::Average) {
                sum += s, ++n;
                continue;
            }
            auto it = std::find_if(seen.begin(), seen.end(), [&](const auto& e) { return e.first == s; });
            if (it == seen.end()) seen.emplace_back(s, 1);
            else ++it->second;
        }
    if (pick == Pick::Average) return n ? static_cast<float>(sum / n) : kGap;
    const auto most = std::max_element(seen.begin(), seen.end(), [](const auto& a, const auto& c) { return a.second < c.second; });
    return most == seen.end() ? kGap : most->first;
}

Crs systemOf(int epsg) {
    Crs c;
    if (!crsOf(epsg, c)) fail(epsg ? "EPSG:" + std::to_string(epsg) + " is not a known coordinate system" : std::string("the raster has no coordinate system: set its crs first"));
    return c;
}

// `value(col, row, pixel in r, step right, step down)` for every pixel of `o`.
template <class F>
void overTarget(const Raster& r, const Raster& o, bool footprint, F&& value) {
    const bool same = o.epsg == r.epsg;
    const CrsPath back = same ? CrsPath(Crs{}, Crs{}) : CrsPath(systemOf(o.epsg), systemOf(r.epsg));
    const auto locate = [&](double x, double y) {
        const Pt p = o.place(x, y);
        return r.pixel(same ? p : back(p));
    };
    util::parallelFor(o.h, 4, [&](size_t row) {
        for (uint32_t x = 0; x < o.w; ++x) {
            const Pt at = locate(x + 0.5, static_cast<double>(row) + 0.5);
            if (!std::isfinite(at.x) || !std::isfinite(at.y)) continue;
            Pt dx{1, 0}, dy{0, 1};
            if (footprint) {
                const Pt right = locate(x + 1.5, static_cast<double>(row) + 0.5), down = locate(x + 0.5, static_cast<double>(row) + 1.5);
                if (std::isfinite(right.x) && std::isfinite(right.y)) dx = {right.x - at.x, right.y - at.y};
                if (std::isfinite(down.x) && std::isfinite(down.y)) dy = {down.x - at.x, down.y - at.y};
            }
            value(x, static_cast<uint32_t>(row), at, dx, dy);
        }
    });
}

Box boxIn(const Raster& r, int epsg) {
    if (epsg == r.epsg) return r.box();
    const CrsPath path(systemOf(r.epsg), systemOf(epsg));
    Box b;
    for (int j = 0; j <= 32; ++j)
        for (int i = 0; i <= 32; ++i)
            if (const Pt p = path(r.place(r.w * i / 32.0, r.h * j / 32.0)); std::isfinite(p.x) && std::isfinite(p.y)) b.add(p);
    if (b.empty()) fail("the raster lies outside EPSG:" + std::to_string(epsg));
    if (epsg == 3857 || epsg == 3395) {  // the poles are infinitely far
        constexpr double kEdge = 20037508.342789244;
        b.y0 = std::max(b.y0, -kEdge), b.y1 = std::min(b.y1, kEdge);
    }
    return b;
}

}  // namespace

Raster warp(const Raster& r, const WarpOptions& o) {
    Raster out;
    out.name = r.name;
    out.epsg = o.epsg ? o.epsg : r.epsg;
    Box b = o.box.empty() ? boxIn(r, out.epsg) : o.box;
    const double bw = b.x1 - b.x0, bh = b.y1 - b.y0;
    if (!(bw > 0) || !(bh > 0)) fail("a raster needs a box with an area");
    uint32_t w = o.w, h = o.h;
    if (!w || !h) {
        double step = o.step;
        if (!(step > 0) && (w || h)) step = w ? bw / w : bh / h;
        if (!(step > 0)) {  // as many pixels along the diagonal as there were
            const Box all = boxIn(r, out.epsg);
            step = std::hypot(all.x1 - all.x0, all.y1 - all.y0) / std::hypot(static_cast<double>(r.w), static_cast<double>(r.h));
        }
        const double nw = std::max(1.0, std::ceil(bw / step - 1e-6)), nh = std::max(1.0, std::ceil(bh / step - 1e-6));
        if (nw * nh > 4e9) fail("the raster would be too large; give a larger step");
        w = static_cast<uint32_t>(nw), h = static_cast<uint32_t>(nh);
        if (o.box.empty() || o.step > 0) b.x1 = b.x0 + w * step, b.y0 = b.y1 - h * step;
    }
    out.size(w, h, r.bands);
    out.setBox(b);
    const bool wide = o.pick == Pick::Average || o.pick == Pick::Mode;
    overTarget(r, out, wide, [&](uint32_t x, uint32_t y, Pt at, Pt dx, Pt dy) {
        for (uint32_t k = 0; k < r.bands; ++k)
            out.band(k)[size_t{w} * y + x] = wide ? gather(r, k, at, dx, dy, o.pick) : sample(r, k, at.x, at.y, o.pick);
    });
    return out;
}

Raster mosaic(std::span<const Raster* const> rs, Join join, Pick pick) {
    if (rs.empty()) fail("a mosaic needs a raster");
    const Raster& first = *rs[0];
    Box b;
    for (const Raster* r : rs) {
        if (r->bands != first.bands) fail("the rasters of a mosaic have different numbers of bands");
        b.add(boxIn(*r, first.epsg));
    }
    const double sx = std::hypot(first.m[1], first.m[4]), sy = std::hypot(first.m[2], first.m[5]);
    // On the first one's own pixels, so that it comes out as it went in.
    if (first.upright()) {
        b.x0 = first.m[0] + std::floor((b.x0 - first.m[0]) / sx + 1e-6) * sx;
        b.y1 = first.m[3] + std::ceil((b.y1 - first.m[3]) / sy - 1e-6) * sy;
    }
    const double nw = std::max(1.0, std::ceil((b.x1 - b.x0) / sx - 1e-6)), nh = std::max(1.0, std::ceil((b.y1 - b.y0) / sy - 1e-6));
    if (nw * nh * first.bands > 4e9) fail("the mosaic would be too large; warp the first raster to larger pixels");
    Raster out;
    out.name = first.name;
    out.epsg = first.epsg;
    out.size(static_cast<uint32_t>(nw), static_cast<uint32_t>(nh), first.bands);
    out.setBox({b.x0, b.y1 - nh * sy, b.x0 + nw * sx, b.y1});
    std::vector<float> weight(join == Join::Mean || join == Join::Feather ? out.v.size() : 0);
    for (const Raster* r : rs)
        overTarget(*r, out, false, [&](uint32_t x, uint32_t y, Pt at, Pt, Pt) {
            for (uint32_t k = 0; k < out.bands; ++k) {
                const float s = sample(*r, k, at.x, at.y, pick);
                if (std::isnan(s)) continue;
                const size_t i = out.cells() * k + size_t{out.w} * y + x;
                float& to = out.v[i];
                if (!weight.empty()) {
                    const double edge = std::min({at.x, at.y, r->w - at.x, r->h - at.y});
                    const float q = join == Join::Mean ? 1.0f : static_cast<float>(std::max(edge, 1e-3));
                    to = weight[i] > 0 ? to + s * q : s * q;
                    weight[i] += q;
                } else if (std::isnan(to) || join == Join::Last || (join == Join::Least && s < to) || (join == Join::Most && s > to)) to = s;
            }
        });
    for (size_t i = 0; i < weight.size(); ++i)
        if (weight[i] > 0) out.v[i] /= weight[i];
    return out;
}

// ---- map algebra -----------------------------------------------------------------------

namespace {

// An expression as steps on a stack of rows, each done for a whole row at once.
class Formula {
public:
    Formula(std::string_view s, std::span<const Named> names) : s_(s), names_(names) {
        choice();
        space();
        if (at_ < s_.size()) bad("something is left over");
    }

    void run(size_t from, size_t n, float* out, std::vector<std::vector<float>>& stack) const {
        size_t top = 0;
        const auto push = [&]() -> float* {
            if (stack.size() <= top) stack.emplace_back();
            stack[top].resize(n);
            return stack[top++].data();
        };
        for (const Step& t : steps_) {
            if (t.op == Op::Number) {
                std::fill_n(push(), n, t.value);
                continue;
            }
            if (t.op == Op::Name) {
                std::copy_n(names_[t.name].v + from, n, push());
                continue;
            }
            const size_t takes = arity(t.op);
            top -= takes;
            float* a = stack[top].data();
            const float* b = takes > 1 ? stack[top + 1].data() : nullptr;
            const float* c = takes > 2 ? stack[top + 2].data() : nullptr;
            ++top;
            apply(t.op, n, a, b, c);
        }
        std::copy_n(stack[0].data(), n, out);
    }

private:
    enum class Op : uint8_t {
        Number, Name, Neg, Not, Abs, Sqrt, Exp, Log, Log10, Floor, Ceil, Round, Sin, Cos, Tan, IsNan,
        Add, Sub, Mul, Div, Mod, Pow, Min, Max, Atan2, Lt, Le, Gt, Ge, Eq, Ne, And, Or, If, Clamp
    };
    struct Step {
        Op op;
        float value = 0;
        size_t name = 0;
    };
    static size_t arity(Op o) { return o >= Op::If ? 3 : o >= Op::Add ? 2 : o >= Op::Neg ? 1 : 0; }

    template <class F>
    static void each(size_t n, float* a, F&& f) {
        for (size_t i = 0; i < n; ++i) a[i] = f(i);
    }
    static void apply(Op op, size_t n, float* a, const float* b, const float* c) {
        const auto test = [&](auto&& f) { each(n, a, [&](size_t i) { return std::isnan(a[i]) || std::isnan(b[i]) ? kGap : f(a[i], b[i]) ? 1.0f : 0.0f; }); };
        switch (op) {
            case Op::Neg: each(n, a, [&](size_t i) { return -a[i]; }); break;
            case Op::Not: each(n, a, [&](size_t i) { return std::isnan(a[i]) ? kGap : a[i] == 0 ? 1.0f : 0.0f; }); break;
            case Op::Abs: each(n, a, [&](size_t i) { return std::fabs(a[i]); }); break;
            case Op::Sqrt: each(n, a, [&](size_t i) { return std::sqrt(a[i]); }); break;
            case Op::Exp: each(n, a, [&](size_t i) { return std::exp(a[i]); }); break;
            case Op::Log: each(n, a, [&](size_t i) { return std::log(a[i]); }); break;
            case Op::Log10: each(n, a, [&](size_t i) { return std::log10(a[i]); }); break;
            case Op::Floor: each(n, a, [&](size_t i) { return std::floor(a[i]); }); break;
            case Op::Ceil: each(n, a, [&](size_t i) { return std::ceil(a[i]); }); break;
            case Op::Round: each(n, a, [&](size_t i) { return std::round(a[i]); }); break;
            case Op::Sin: each(n, a, [&](size_t i) { return std::sin(a[i]); }); break;
            case Op::Cos: each(n, a, [&](size_t i) { return std::cos(a[i]); }); break;
            case Op::Tan: each(n, a, [&](size_t i) { return std::tan(a[i]); }); break;
            case Op::IsNan: each(n, a, [&](size_t i) { return std::isnan(a[i]) ? 1.0f : 0.0f; }); break;
            case Op::Add: each(n, a, [&](size_t i) { return a[i] + b[i]; }); break;
            case Op::Sub: each(n, a, [&](size_t i) { return a[i] - b[i]; }); break;
            case Op::Mul: each(n, a, [&](size_t i) { return a[i] * b[i]; }); break;
            case Op::Div: each(n, a, [&](size_t i) { return b[i] == 0 ? kGap : a[i] / b[i]; }); break;
            case Op::Mod: each(n, a, [&](size_t i) { return b[i] == 0 ? kGap : std::fmod(a[i], b[i]); }); break;
            case Op::Pow: each(n, a, [&](size_t i) { return std::isnan(a[i]) || std::isnan(b[i]) ? kGap : std::pow(a[i], b[i]); }); break;
            case Op::Min: each(n, a, [&](size_t i) { return std::isnan(b[i]) ? kGap : b[i] < a[i] ? b[i] : a[i]; }); break;
            case Op::Max: each(n, a, [&](size_t i) { return std::isnan(b[i]) ? kGap : b[i] > a[i] ? b[i] : a[i]; }); break;
            case Op::Atan2: each(n, a, [&](size_t i) { return std::atan2(a[i], b[i]); }); break;
            case Op::Lt: test([](float x, float y) { return x < y; }); break;
            case Op::Le: test([](float x, float y) { return x <= y; }); break;
            case Op::Gt: test([](float x, float y) { return x > y; }); break;
            case Op::Ge: test([](float x, float y) { return x >= y; }); break;
            case Op::Eq: test([](float x, float y) { return x == y; }); break;
            case Op::Ne: test([](float x, float y) { return x != y; }); break;
            case Op::And: test([](float x, float y) { return x != 0 && y != 0; }); break;
            case Op::Or: test([](float x, float y) { return x != 0 || y != 0; }); break;
            case Op::If: each(n, a, [&](size_t i) { return std::isnan(a[i]) ? kGap : a[i] != 0 ? b[i] : c[i]; }); break;
            case Op::Clamp: each(n, a, [&](size_t i) { return a[i] < b[i] ? b[i] : a[i] > c[i] ? c[i] : a[i]; }); break;
            default: break;
        }
    }

    [[noreturn]] void bad(const std::string& why) const { fail("the expression is wrong at character " + std::to_string(at_ + 1) + ": " + why); }
    void space() { while (at_ < s_.size() && static_cast<unsigned char>(s_[at_]) <= ' ') ++at_; }
    bool accept(std::string_view t) {
        space();
        if (!s_.substr(at_).starts_with(t)) return false;
        at_ += t.size();
        return true;
    }
    void expect(std::string_view t) {
        if (!accept(t)) bad("'" + std::string(t) + "' is missing");
    }
    void emit(Op o) { steps_.push_back({o}); }

    void choice() {
        if (++depth_ > 200) bad("it is nested too deeply");
        either();
        if (accept("?")) {
            choice();
            expect(":");
            choice();
            emit(Op::If);
        }
        --depth_;
    }
    void either() {
        both();
        while (accept("||")) both(), emit(Op::Or);
    }
    void both() {
        compare();
        while (accept("&&")) compare(), emit(Op::And);
    }
    void compare() {
        sum();
        while (true) {
            Op o;
            if (accept("<=")) o = Op::Le;
            else if (accept(">=")) o = Op::Ge;
            else if (accept("==")) o = Op::Eq;
            else if (accept("!=")) o = Op::Ne;
            else if (accept("<")) o = Op::Lt;
            else if (accept(">")) o = Op::Gt;
            else return;
            sum();
            emit(o);
        }
    }
    void sum() {
        product();
        while (true) {
            if (accept("+")) product(), emit(Op::Add);
            else if (accept("-")) product(), emit(Op::Sub);
            else return;
        }
    }
    void product() {
        unary();
        while (true) {
            space();
            if (s_.substr(at_).starts_with("**")) return;
            if (accept("*")) unary(), emit(Op::Mul);
            else if (accept("/")) unary(), emit(Op::Div);
            else if (accept("%")) unary(), emit(Op::Mod);
            else return;
        }
    }
    void unary() {
        if (++depth_ > 200) bad("it is nested too deeply");
        space();
        if (accept("-")) unary(), emit(Op::Neg);
        else if (!s_.substr(at_).starts_with("!=") && accept("!")) unary(), emit(Op::Not);
        else {
            atom();
            if (accept("**")) unary(), emit(Op::Pow);
        }
        --depth_;
    }
    void atom() {
        space();
        if (accept("(")) {
            choice();
            expect(")");
            return;
        }
        if (at_ >= s_.size()) bad("it ends too soon");
        const char c = s_[at_];
        if ((c >= '0' && c <= '9') || c == '.') {
            float v = 0;
            const auto r = util::from_chars(s_.data() + at_, s_.data() + s_.size(), v);
            if (r.ec != std::errc()) bad("that is no number");
            at_ = static_cast<size_t>(r.ptr - s_.data());
            steps_.push_back({Op::Number, v});
            return;
        }
        const size_t from = at_;
        const auto letter = [](char q) { return (q >= 'a' && q <= 'z') || (q >= 'A' && q <= 'Z') || q == '_' || (q >= '0' && q <= '9'); };
        while (at_ < s_.size() && letter(s_[at_])) ++at_;
        const std::string name(s_.substr(from, at_ - from));
        if (name.empty()) bad(std::string("'") + c + "' is not expected");
        if (accept("(")) {
            static const std::map<std::string, Op, std::less<>> kCalls{
                {"abs", Op::Abs}, {"sqrt", Op::Sqrt}, {"exp", Op::Exp}, {"log", Op::Log}, {"log10", Op::Log10}, {"floor", Op::Floor}, {"ceil", Op::Ceil},
                {"round", Op::Round}, {"sin", Op::Sin}, {"cos", Op::Cos}, {"tan", Op::Tan}, {"isnan", Op::IsNan}, {"pow", Op::Pow}, {"min", Op::Min},
                {"max", Op::Max}, {"atan2", Op::Atan2}, {"clamp", Op::Clamp}};
            const auto it = kCalls.find(name);
            if (it == kCalls.end()) bad("there is no function " + name);
            for (size_t k = 0; k < arity(it->second); ++k) {
                if (k) expect(",");
                choice();
            }
            expect(")");
            emit(it->second);
            return;
        }
        for (size_t k = 0; k < names_.size(); ++k)
            if (names_[k].name == name) {
                steps_.push_back({Op::Name, 0, k});
                return;
            }
        bad("there is no raster '" + name + "'");
    }

    std::string_view s_;
    std::span<const Named> names_;
    std::vector<Step> steps_;
    size_t at_ = 0;
    int depth_ = 0;
};

}  // namespace

void calculate(const std::string& expression, std::span<const Named> names, size_t count, float* out) {
    const Formula f(expression, names);
    constexpr size_t kRun = 4096;
    util::parallelFor((count + kRun - 1) / kRun, 4, [&](size_t k) {
        thread_local std::vector<std::vector<float>> stack;
        f.run(k * kRun, std::min(kRun, count - k * kRun), out + k * kRun, stack);
    });
}

// ---- features and pixels ------------------------------------------------------------------

void polygonRows(const Raster& r, const Layer& l, size_t f, const std::function<void(uint32_t, uint32_t, uint32_t)>& take) {
    struct Side {
        double x0, y0, x1, y1;
    };
    std::vector<Side> sides;
    double top = kInf, bottom = -kInf;
    for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
        if (l.kinds[p] < Part::Outer) continue;
        const auto ring = l.part(p);
        for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
            const Pt a = r.pixel(ring[j]), b = r.pixel(ring[i]);
            if (!std::isfinite(a.x + a.y + b.x + b.y) || a.y == b.y) continue;
            sides.push_back(a.y < b.y ? Side{a.x, a.y, b.x, b.y} : Side{b.x, b.y, a.x, a.y});
            top = std::min(top, sides.back().y0), bottom = std::max(bottom, sides.back().y1);
        }
    }
    if (sides.empty()) return;
    std::sort(sides.begin(), sides.end(), [](const Side& a, const Side& b) { return a.y0 < b.y0; });
    const double first = std::clamp(std::ceil(top - 0.5), 0.0, static_cast<double>(r.h)), last = std::clamp(std::floor(bottom - 0.5), -1.0, r.h - 1.0);
    std::vector<size_t> live;
    std::vector<double> cuts;
    size_t next = 0;
    for (double row = first; row <= last; ++row) {
        const double y = row + 0.5;
        while (next < sides.size() && sides[next].y0 <= y) live.push_back(next++);
        std::erase_if(live, [&](size_t i) { return sides[i].y1 <= y; });
        cuts.clear();
        for (const size_t i : live) {
            const Side& s = sides[i];
            cuts.push_back(s.x0 + (s.x1 - s.x0) * (y - s.y0) / (s.y1 - s.y0));
        }
        std::sort(cuts.begin(), cuts.end());
        for (size_t i = 0; i + 1 < cuts.size(); i += 2) {
            const double from = std::clamp(std::ceil(cuts[i] - 0.5), 0.0, static_cast<double>(r.w)), to = std::clamp(std::ceil(cuts[i + 1] - 0.5), 0.0, static_cast<double>(r.w));
            if (from < to) take(static_cast<uint32_t>(row), static_cast<uint32_t>(from), static_cast<uint32_t>(to));
        }
    }
}

namespace {

// The pixels a line goes through.
template <class F>
void along(const Raster& r, Pt a, Pt b, F&& take) {
    if (!std::isfinite(a.x + a.y + b.x + b.y)) return;
    // Cut to the grid first, so that a far end costs nothing.
    double from = 0, to = 1;
    const double dx = b.x - a.x, dy = b.y - a.y;
    const auto side = [&](double d, double room) {
        if (d == 0) return room >= 0;
        if (d < 0) from = std::max(from, room / d);
        else to = std::min(to, room / d);
        return from <= to;
    };
    if (!(side(-dx, a.x) && side(dx, r.w - a.x) && side(-dy, a.y) && side(dy, r.h - a.y))) return;
    const Pt p{a.x + from * dx, a.y + from * dy}, q{a.x + to * dx, a.y + to * dy};
    const double steps = std::ceil(std::max(std::fabs(q.x - p.x), std::fabs(q.y - p.y)) * 2) + 1;
    uint32_t lx = ~0u, ly = ~0u;
    for (double k = 0; k <= steps; ++k) {
        const auto x = static_cast<uint32_t>(std::clamp(p.x + (q.x - p.x) * k / steps, 0.0, r.w - 1.0));
        const auto y = static_cast<uint32_t>(std::clamp(p.y + (q.y - p.y) * k / steps, 0.0, r.h - 1.0));
        if (x != lx || y != ly) take(x, y);
        lx = x, ly = y;
    }
}

}  // namespace

void burn(Raster& r, uint32_t band, const Layer& l, const std::function<float(size_t)>& value) {
    float* to = r.band(band);
    for (size_t f = 0; f < l.size(); ++f) {
        const float v = value(f);
        polygonRows(r, l, f, [&](uint32_t y, uint32_t a, uint32_t b) { std::fill(to + size_t{r.w} * y + a, to + size_t{r.w} * y + b, v); });
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
            const auto part = l.part(p);
            if (l.kinds[p] == Part::Line)
                for (size_t i = 1; i < part.size(); ++i)
                    along(r, r.pixel(part[i - 1]), r.pixel(part[i]), [&](uint32_t x, uint32_t y) { to[size_t{r.w} * y + x] = v; });
            else if (l.kinds[p] == Part::Points)
                for (const Pt& q : part)
                    if (const Pt c = r.pixel(q); c.x >= 0 && c.y >= 0 && c.x < r.w && c.y < r.h) to[size_t{r.w} * static_cast<size_t>(c.y) + static_cast<size_t>(c.x)] = v;
        }
    }
}

Layer zones(const Raster& r, uint32_t band, const Layer& l, const std::string& prefix) {
    struct Sum {
        double n = 0, sum = 0, squares = 0, least = kInf, most = -kInf;
        void add(float s) {
            if (std::isnan(s)) return;
            ++n, sum += s, squares += static_cast<double>(s) * s;
            least = std::min<double>(least, s), most = std::max<double>(most, s);
        }
    };
    std::vector<Sum> sums(l.size());
    const float* v = r.band(band);
    util::parallelFor(l.size(), 1, [&](size_t f) {
        Sum& s = sums[f];
        polygonRows(r, l, f, [&](uint32_t y, uint32_t a, uint32_t b) {
            for (uint32_t x = a; x < b; ++x) s.add(v[size_t{r.w} * y + x]);
        });
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
            const auto part = l.part(p);
            if (l.kinds[p] == Part::Line)
                for (size_t i = 1; i < part.size(); ++i) along(r, r.pixel(part[i - 1]), r.pixel(part[i]), [&](uint32_t x, uint32_t y) { s.add(v[size_t{r.w} * y + x]); });
            else if (l.kinds[p] == Part::Points || s.n == 0)
                for (const Pt& q : part) {
                    const Pt c = r.pixel(q);
                    if (c.x >= 0 && c.y >= 0 && c.x < r.w && c.y < r.h) s.add(v[size_t{r.w} * static_cast<size_t>(c.y) + static_cast<size_t>(c.x)]);
                    if (l.kinds[p] >= Part::Outer && s.n > 0) break;
                }
        }
    });
    Layer out = l;
    const auto put = [&](const char* name, auto&& of) {
        const std::string full = prefix + name;
        auto it = std::find_if(out.cols.begin(), out.cols.end(), [&](const Column& c) { return c.name == full; });
        if (it == out.cols.end()) {
            out.cols.emplace_back().name = full;
            it = out.cols.end() - 1;
        }
        it->pad(out.size());
        for (size_t f = 0; f < sums.size(); ++f) it->set(f, Cell::number(of(sums[f])));
    };
    put("count", [](const Sum& s) { return s.n; });
    put("sum", [](const Sum& s) { return s.sum; });
    put("mean", [](const Sum& s) { return s.n > 0 ? s.sum / s.n : kNaN; });
    put("min", [](const Sum& s) { return s.n > 0 ? s.least : kNaN; });
    put("max", [](const Sum& s) { return s.n > 0 ? s.most : kNaN; });
    put("std", [](const Sum& s) { return s.n > 0 ? std::sqrt(std::max(0.0, s.squares / s.n - (s.sum / s.n) * (s.sum / s.n))) : kNaN; });
    return out;
}

Layer patches(const Raster& r, uint32_t band, uint32_t least) {
    const float* v = r.band(band);
    const size_t n = r.cells();
    if (n > 0x3FFFFFFFu) fail("the raster is too large to make polygons of; clip it first");
    // Which patch each pixel is of, by the pixels beside it.
    std::vector<uint32_t> up(n);
    const auto root = [&](uint32_t i) {
        while (up[i] != i) i = up[i] = up[up[i]];
        return i;
    };
    std::vector<uint32_t> count(n, 1);
    for (uint32_t i = 0; i < n; ++i) up[i] = i;
    const auto join = [&](uint32_t a, uint32_t b) {
        a = root(a), b = root(b);
        if (a == b) return;
        if (a > b) std::swap(a, b);
        up[b] = a;
        count[a] += count[b];
    };
    for (uint32_t y = 0; y < r.h; ++y)
        for (uint32_t x = 0; x < r.w; ++x) {
            const uint32_t i = y * r.w + x;
            if (x && v[i] == v[i - 1]) join(i, i - 1);
            if (y && v[i] == v[i - r.w]) join(i, i - r.w);
        }
    for (uint32_t i = 0; i < n; ++i) up[i] = root(i);
    // Around each patch with it on the left: a side of a pixel is the way along its
    // bottom, right, top or left.
    static constexpr int kx[4] = {1, 0, -1, 0}, ky[4] = {0, -1, 0, 1};
    static constexpr int cx[4] = {0, 1, 1, 0}, cy[4] = {1, 1, 0, 0};
    const auto of = [&](int64_t x, int64_t y) {
        if (x < 0 || y < 0 || x >= r.w || y >= r.h) return ~0u;
        const size_t i = static_cast<size_t>(y) * r.w + static_cast<size_t>(x);
        return std::isnan(v[i]) ? ~0u : up[i];  // no value is as the outside
    };
    // Where three patches meet each has a vertex, also on a straight side, so that
    // they share their borders.
    const auto meeting = [&](int64_t x, int64_t y) {
        const uint32_t a = of(x - 1, y - 1), b = of(x, y - 1), c = of(x - 1, y), d = of(x, y);
        return 1 + (b != a) + (c != a && c != b) + (d != a && d != b && d != c) > 2;
    };
    std::vector<uint8_t> done(n);
    std::map<uint32_t, std::vector<std::vector<Pt>>> rings;
    const bool flip = (r.m[1] * r.m[5] - r.m[2] * r.m[4]) > 0;  // rows that go up
    for (uint32_t i = 0; i < n; ++i) {
        if (std::isnan(v[i]) || count[up[i]] < least) continue;
        for (int side = 0; side < 4; ++side) {
            int64_t x = i % r.w, y = i / r.w;
            if ((done[i] >> side & 1) || of(x + kx[(side + 3) % 4], y + ky[(side + 3) % 4]) == up[i]) continue;
            const uint32_t mine = up[i];
            std::vector<Pt> ring;
            int d = side, was = -1;
            while (true) {
                uint8_t& mark = done[static_cast<size_t>(y) * r.w + static_cast<size_t>(x)];
                if (mark >> d & 1) break;
                mark |= static_cast<uint8_t>(1 << d);
                if (d != was || meeting(x + cx[d], y + cy[d])) ring.push_back(r.place(static_cast<double>(x + cx[d]), static_cast<double>(y + cy[d])));
                was = d;
                const int right = (d + 3) % 4;
                if (of(x + kx[d], y + ky[d]) != mine) d = (d + 1) % 4;
                else if (of(x + kx[d] + kx[right], y + ky[d] + ky[right]) != mine) x += kx[d], y += ky[d];
                else x += kx[d] + kx[right], y += ky[d] + ky[right], d = right;
            }
            if (flip) std::reverse(ring.begin(), ring.end());
            rings[mine].push_back(std::move(ring));
        }
    }
    Layer out;
    out.name = r.name;
    out.epsg = r.epsg;
    for (auto& [patch, list] : rings) {
        nestRings(out, std::move(list));
        out.cell("value", Cell::number(v[patch]));
        out.closeFeature();
    }
    return out;
}

}  // namespace bro::geo
