#include "scene/creature/creature_ground.h"

#include <algorithm>
#include <cmath>

namespace bro::scene::creature {

bool HeightPatches::set(const std::string& key, float x0, float z0, float cell, int cols, int rows,
                        const float* heights, size_t count) {
    if (cols < 2 || rows < 2 || !(cell > 0.0f) || !heights ||
        count != static_cast<size_t>(cols) * static_cast<size_t>(rows)) {
        return false;
    }
    Patch p;
    p.key = key;
    p.x0 = x0;
    p.z0 = z0;
    p.cell = cell;
    p.cols = cols;
    p.rows = rows;
    p.heights.assign(heights, heights + count);
    p.serial = ++serial_;
    auto it = std::find_if(patches_.begin(), patches_.end(), [&](const Patch& q) { return q.key == key; });
    if (it != patches_.end()) *it = std::move(p);
    else patches_.push_back(std::move(p));
    return true;
}

bool HeightPatches::remove(const std::string& key) {
    auto it = std::find_if(patches_.begin(), patches_.end(), [&](const Patch& q) { return q.key == key; });
    if (it == patches_.end()) return false;
    patches_.erase(it);
    return true;
}

namespace {

float sample(const HeightPatches::Patch& p, float x, float z) {
    float u = (x - p.x0) / p.cell, v = (z - p.z0) / p.cell;
    u = std::clamp(u, 0.0f, static_cast<float>(p.cols - 1));
    v = std::clamp(v, 0.0f, static_cast<float>(p.rows - 1));
    int i = std::min(static_cast<int>(u), p.cols - 2), j = std::min(static_cast<int>(v), p.rows - 2);
    float fu = u - static_cast<float>(i), fv = v - static_cast<float>(j);
    const float* r0 = &p.heights[static_cast<size_t>(j) * p.cols + i];
    const float* r1 = r0 + p.cols;
    float a = r0[0] + (r0[1] - r0[0]) * fu, b = r1[0] + (r1[1] - r1[0]) * fu;
    return a + (b - a) * fv;
}

// How far (m) the point lies outside the patch; 0 inside.
float outside(const HeightPatches::Patch& p, float x, float z) {
    float x1 = p.x0 + p.cell * (p.cols - 1), z1 = p.z0 + p.cell * (p.rows - 1);
    float dx = std::max({p.x0 - x, 0.0f, x - x1}), dz = std::max({p.z0 - z, 0.0f, z - z1});
    return std::sqrt(dx * dx + dz * dz);
}

}  // namespace

bool HeightPatches::heightAt(float x, float z, float& y) const {
    const Patch* best = nullptr;
    float bestOff = 0.0f;
    for (const Patch& p : patches_) {
        float off = outside(p, x, z);
        if (!best || off < bestOff || (off == bestOff && p.serial > best->serial)) {
            best = &p;
            bestOff = off;
        }
    }
    if (!best) return false;
    y = sample(*best, x, z);
    return true;
}

} // namespace bro::scene::creature
