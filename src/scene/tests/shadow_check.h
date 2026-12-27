// What bro_shadow_pages_test's files share: counting checks, and a sun, its
// requests and its frames.
#pragma once

#include "scene/world/shadow_pages.h"

#include <cstdio>
#include <string>
#include <vector>

namespace bro::scene {

inline int g_checks = 0, g_failures = 0;

inline void check(bool ok, const std::string& what) {
    ++g_checks;
    if (ok) return;
    if (++g_failures <= 40) std::fprintf(stderr, "FAIL: %s\n", what.c_str());
}

inline ShadowSun downSun(bromath::Vec3 dir = {0.0f, -1.0f, 0.0f}) {
    ShadowSun s;
    s.lightId = 7;
    s.direction = dir;
    s.casters = {{-50.0f, -5.0f, -50.0f}, {50.0f, 30.0f, 50.0f}};
    return s;
}

/// The requests that name `entries` (a bit an entry).
inline std::vector<uint32_t> bitsOf(const ShadowPages& p, const std::vector<int>& entries) {
    std::vector<uint32_t> bits(static_cast<size_t>(p.entryCount() + 31) / 32, 0u);
    for (int e : entries) bits[static_cast<size_t>(e) / 32] |= 1u << (e % 32);
    return bits;
}

/// The level-`level` entry under `p` (the sun's).
inline int entryAt(const ShadowPages& pages, const bromath::Vec3& p, int level) {
    double a, b, c;
    pages.sunCoordinates(p, a, b, c);
    const double size = pages.pageSize(level);
    return pages.clipmapEntry(level, ShadowPages::pageOf(a, size), ShadowPages::pageOf(b, size));
}

/// One frame under the sun at `eye`: the requests (for this frame's own
/// plan) name `need`; every want is granted for the next frame.
inline void frame(ShadowPages& p, ShadowPlan& plan, const bromath::Vec3& eye, const std::vector<int>& need,
           const ShadowSun& sun = downSun(), bool grantAll = true) {
    p.beginFrame(eye);
    p.setSun(sun);
    p.endLights();
    if (!need.empty()) p.request(p.serial(), bitsOf(p, need));
    p.plan(plan);
    std::vector<uint64_t> keys;
    if (grantAll)
        for (const ShadowPageWant& w : p.wants()) keys.push_back(w.key);
    p.grant(keys);
}

}  // namespace bro::scene

void testCasters();   // test_shadow_casters.cpp
