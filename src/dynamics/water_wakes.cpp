// The waves that bodies make. Each wave on deep water goes as fast as its length has it, so the square is
// taken apart into its waves, each is turned on by exactly so much, and it is put together again. A body
// presses on the surface as the water it pushes away would: at rest that is just what holds the hollow it lies
// in, and nothing shows; as it moves, the surface comes after it, and that is its bow wave and its wake.
#include "water_wakes.h"

#include "water_math.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace bro::dynamics {

using namespace thin_detail;

namespace {
constexpr double kEdge = 0.125;       // of the square, at each side: there the waves die away
constexpr double kDies = 6;           // a second, at its very edge
constexpr double kCalm = 1.5;         // a second: how fast the shortest it can show do so everywhere
constexpr int kMostCuts = 24;
}  // namespace

void Wakes::set(double size, double wide, double x, double z) {
    int to = 16;
    while (to < 1024 && to * wide < size) to *= 2;
    if (to == n && wide == cell) return;
    clear();
    n = to;
    cell = wide;
    const auto all = static_cast<std::size_t>(n) * static_cast<std::size_t>(n);
    rises.assign(all, 0);
    runs.assign(all, 0);
    pressed.assign(all, 0);
    fromX = static_cast<std::int64_t>(std::floor(x / cell)) - n / 2;
    fromZ = static_cast<std::int64_t>(std::floor(z / cell)) - n / 2;
}

void Wakes::goTo(double x, double z) {
    const std::int64_t dx = static_cast<std::int64_t>(std::floor(x / cell)) - n / 2 - fromX, dz = static_cast<std::int64_t>(std::floor(z / cell)) - n / 2 - fromZ;
    if (std::max(std::abs(dx), std::abs(dz)) <= n / 32) return;
    for (std::vector<float>* f : {&rises, &runs, &pressed}) {
        std::vector<float> to(f->size(), 0.0f);
        for (std::int64_t j = std::max<std::int64_t>(0, -dz); j < std::min<std::int64_t>(n, n - dz); j++)
            for (std::int64_t i = std::max<std::int64_t>(0, -dx); i < std::min<std::int64_t>(n, n - dx); i++)
                to[static_cast<std::size_t>(j * n + i)] = (*f)[static_cast<std::size_t>((j + dz) * n + i + dx)];
        *f = std::move(to);
    }
    fromX += dx;
    fromZ += dz;
}

// (Smoothly from cell to cell, slope and all.)
Wakes::Place Wakes::at(double x, double z) const {
    Place p;
    if (!n) return p;
    const double u = x / cell - static_cast<double>(fromX), v = z / cell - static_cast<double>(fromZ);
    const double i = std::floor(u), j = std::floor(v);
    if (!(i >= 1 && j >= 1 && i < n - 1 && j < n - 1)) return p;
    const auto weights = [](double f, double (&w)[3], double (&d)[3]) {   // f: across the cell, whose own value is of its middle
        w[0] = 0.5 * (1 - f) * (1 - f);
        w[2] = 0.5 * f * f;
        w[1] = 1 - w[0] - w[2];
        d[0] = f - 1;
        d[2] = f;
        d[1] = -d[0] - d[2];
    };
    double wx[3], wz[3], dx[3], dz[3];
    weights(u - i, wx, dx);
    weights(v - j, wz, dz);
    const float* f = &rises[(static_cast<std::size_t>(j) - 1) * static_cast<std::size_t>(n) + static_cast<std::size_t>(i) - 1];
    for (std::size_t b = 0; b < 3; b++, f += n)
        for (std::size_t a = 0; a < 3; a++) {
            p.height += wx[a] * wz[b] * f[a];
            p.x += dx[a] * wz[b] * f[a] / cell;
            p.z += wx[a] * dz[b] * f[a] / cell;
        }
    return p;
}

void Wakes::lift() {
    std::swap(before, pressed);
    pressed.assign(rises.size(), 0);
}

// Each piece gives the water over it, up or down as it faces: of a whole skin that comes to the water it takes
// the place of. Cut small enough to miss no cell.
void Wakes::press(const D3 (&x)[3], const double (&deep)[3], double reach) {
    const D3 twice = cross(x[1] - x[0], x[2] - x[0]);
    if (std::abs(twice.y) < 1e-12) return;
    const double longest = std::max({length(x[1] - x[0]), length(x[2] - x[1]), length(x[0] - x[2])});
    const int cuts = std::clamp(static_cast<int>(std::ceil(longest / (0.7 * cell))), 1, kMostCuts);
    const double each = -twice.y / 2 / (static_cast<double>(cuts) * cuts) / (cell * cell);
    const auto put = [&](double a, double b) {
        const double c = 1 - a - b, down = a * deep[0] + b * deep[1] + c * deep[2];
        if (!(down > 0)) return;
        const double u = (a * x[0].x + b * x[1].x + c * x[2].x) / cell - static_cast<double>(fromX) - 0.5;
        const double v = (a * x[0].z + b * x[1].z + c * x[2].z) / cell - static_cast<double>(fromZ) - 0.5;
        const double i = std::floor(u), j = std::floor(v);
        if (!(i >= 0 && j >= 0 && i < n - 1 && j < n - 1)) return;
        const double by = each * reach * (1 - water::fadeOf(down / reach)), s = u - i, t = v - j;
        float* f = &pressed[static_cast<std::size_t>(j) * static_cast<std::size_t>(n) + static_cast<std::size_t>(i)];
        f[0] += static_cast<float>(by * (1 - s) * (1 - t));
        f[1] += static_cast<float>(by * s * (1 - t));
        f[n] += static_cast<float>(by * (1 - s) * t);
        f[n + 1] += static_cast<float>(by * s * t);
    };
    for (int i = 0; i < cuts; i++)
        for (int j = 0; j < cuts - i; j++) {
            put((i + 1.0 / 3) / cuts, (j + 1.0 / 3) / cuts);
            if (j < cuts - i - 1) put((i + 2.0 / 3) / cuts, (j + 2.0 / 3) / cuts);
        }
}

void Wakes::make(double dt, double g) {
    if (madeFor == dt && madeAt == g && !keeps.empty()) return;
    madeFor = dt;
    madeAt = g;
    const auto many = static_cast<std::size_t>(n);
    constexpr double pi = 3.141592653589793;
    turns.resize(many / 2);
    for (std::size_t i = 0; i < turns.size(); i++) {
        const double a = 2 * pi * static_cast<double>(i) / n;
        turns[i] = {static_cast<float>(water::cosineOf(a)), static_cast<float>(-water::sineOf(a))};
    }
    for (std::vector<float>* f : {&keeps, &lifts, &falls}) f->assign(many * many, 0);
    calms.resize(many);
    for (std::size_t i = 0; i < many; i++) {
        const double off = (static_cast<double>(std::min(i, many - 1 - i)) + 0.5) / n, in = std::max(0.0, 1 - off / kEdge);
        calms[i] = static_cast<float>(water::fadeOf(dt * kDies * in * in));
    }
    for (std::size_t j = 0; j < many; j++)
        for (std::size_t i = 0; i < many; i++) {
            const double a = static_cast<double>(std::min(i, many - i)), b = static_cast<double>(std::min(j, many - j));
            const double k = 2 * pi / (n * cell) * std::sqrt(a * a + b * b);
            if (!(k > 0)) continue;   // (the sea as a whole stands no higher for it)
            const double omega = std::sqrt(g * k), is = k * cell / pi, short4 = is * is * is * is;
            const double left = water::fadeOf(std::min(40.0, dt * kCalm * short4)) / static_cast<double>(many * many);
            if (omega > 0.0) {
                const double s = water::sineOf(omega * dt);
                keeps[j * many + i] = static_cast<float>(left * water::cosineOf(omega * dt));
                lifts[j * many + i] = static_cast<float>(left * k / omega * s);
                falls[j * many + i] = static_cast<float>(left * g / omega * s);
            } else {
                // Zero-gravity limit: omega -> 0 gives cos(0)=1, sin(omega*dt)/omega -> dt.
                keeps[j * many + i] = static_cast<float>(left);
                lifts[j * many + i] = static_cast<float>(left * k * dt);
                falls[j * many + i] = 0.0f;
            }
        }
}

// All rows, and turned about, all of those that were columns.
void Wakes::transform(bool back, Fanout& threads) {
    const auto many = static_cast<std::size_t>(n);
    constexpr std::size_t lot = 16;
    for (int way = 0; way < 2; way++) {
        threads.run(many / lot, [&](std::size_t q) {
            for (std::size_t r = q * lot; r < (q + 1) * lot; r++) {
                C* const a = &field[r * many];
                for (std::size_t i = 1, j = 0; i < many; i++) {
                    std::size_t bit = many >> 1;
                    for (; j & bit; bit >>= 1) j ^= bit;
                    j ^= bit;
                    if (i < j) std::swap(a[i], a[j]);
                }
                for (std::size_t half = 1; half < many; half *= 2)
                    for (std::size_t i = 0; i < many; i += 2 * half)
                        for (std::size_t k = 0; k < half; k++) {
                            const C w = turns[k * (many / (2 * half))], y = a[i + k + half];
                            const float im = back ? -w.imag() : w.imag();
                            const C t{y.real() * w.real() - y.imag() * im, y.real() * im + y.imag() * w.real()};
                            a[i + k + half] = a[i + k] - t;
                            a[i + k] += t;
                        }
            }
        });
        threads.run(many / lot, [&](std::size_t q) {
            for (std::size_t j = 0; j < many; j += lot)
                for (std::size_t r = q * lot; r < (q + 1) * lot; r++)
                    for (std::size_t c = j; c < j + lot; c++) turned[r * many + c] = field[c * many + r];
        });
        std::swap(field, turned);
    }
}

void Wakes::step(double dt, double g, Fanout& threads) {
    make(dt, g);
    const auto many = static_cast<std::size_t>(n);
    field.resize(many * many);
    turned.resize(many * many);
    // What is pressed on now and was not has the water stand higher there, until it has run off. (What lay in
    // it as this began has been there.)
    const bool had = lies;
    lies = true;
    threads.run(many, [&](std::size_t j) {
        for (std::size_t i = j * many; i < (j + 1) * many; i++) field[i] = {rises[i] + (had ? pressed[i] - before[i] : 0.0f), runs[i]};
    });
    transform(false, threads);
    // Both are real, so each is half of what a wave and the one against it have.
    threads.run(many, [&](std::size_t j) {
        const std::size_t against = (many - j) % many * many;
        for (std::size_t i = 0; i < many; i++) {
            const std::size_t at = j * many + i;
            const C c = field[at], d = std::conj(field[against + (many - i) % many]);
            const C up = (c + d) * 0.5f, run = C{(c - d).imag(), -(c - d).real()} * 0.5f;
            const C upNow = up * keeps[at] + run * lifts[at], runNow = run * keeps[at] - up * falls[at];
            turned[at] = {upNow.real() - runNow.imag(), upNow.imag() + runNow.real()};
        }
    });
    std::swap(field, turned);
    transform(true, threads);
    threads.run(many, [&](std::size_t j) {
        for (std::size_t i = 0; i < many; i++) {
            const float calm = calms[i] * calms[j];
            rises[j * many + i] = field[j * many + i].real() * calm;
            runs[j * many + i] = field[j * many + i].imag() * calm;
        }
    });
}

}  // namespace bro::dynamics
