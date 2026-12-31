#include "scene/world/shadow_pages.h"

#include "scene/depth_policy.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace bro::scene {

namespace {

int64_t wrap(int64_t v) { return ((v % SP_WINDOW) + SP_WINDOW) % SP_WINDOW; }

double dot3(const double a[3], const double b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

void corners(const bromath::AABB3& box, double out[8][3]) {
    for (int c = 0; c < 8; ++c) {
        out[c][0] = (c & 1) ? box.max.x : box.min.x;
        out[c][1] = (c & 2) ? box.max.y : box.min.y;
        out[c][2] = (c & 4) ? box.max.z : box.min.z;
    }
}

void worldCorners(const bromath::AABB3& box, const std::array<double, 3>& origin, double out[8][3]) {
    for (int c = 0; c < 8; ++c) {
        out[c][0] = origin[0] + static_cast<double>((c & 1) ? box.max.x : box.min.x);
        out[c][1] = origin[1] + static_cast<double>((c & 2) ? box.max.y : box.min.y);
        out[c][2] = origin[2] + static_cast<double>((c & 4) ? box.max.z : box.min.z);
    }
}

int mipFirst(int m) { return SP_LOCAL_MIP_FIRST(m); }

// `m` (column-major) times (p, 1).
void clipOf(const bromath::Mat4& m, const double p[3], double c[4]) {
    for (int r = 0; r < 4; ++r) c[r] = m.at(r, 0) * p[0] + m.at(r, 1) * p[1] + m.at(r, 2) * p[2] + m.at(r, 3);
}

}  // namespace

ShadowPages::ShadowPages() { configure({}); }

void ShadowPages::configure(const ShadowPagesConfig& config) {
    config_ = config;
    config_.levels = std::clamp(config_.levels, 1, SP_MAX_LEVELS);
    const int total = std::max(2, config_.poolColumns * config_.poolRows);
    config_.movingSize = std::clamp(config_.movingSize, 64, 8192);
    config_.movingStep = std::max(config_.movingStep, 1);
    entries_.assign(static_cast<size_t>(clipFirst(true)) + static_cast<size_t>(config_.levels) * SP_LEVEL_ENTRIES,
                    Entry{});
    touched_.clear();
    drawnNow_.clear();
    lacking_.clear();
    owner_.assign(static_cast<size_t>(total), -1);
    free_.clear();
    for (int p = total - 1; p >= 0; --p) free_.push_back(p);
    sun_ = Sun{};
    next_ = Sun{};
    building_ = ready_ = false;
    begun_ = shown_ = 0;
    for (LocalSlot& s : locals_) s = LocalSlot{};
    for (History& h : history_) h = History{};
    maps_.clear();
    dynamic_.clear();
    dynamicWas_.clear();
    granted_.clear();
    wants_.clear();
    newestRequest_ = 0;
    stats_ = {};
}

// --- Light space ---

float ShadowPages::levelTexel(int level) const { return std::ldexp(config_.finestTexel, level); }

double ShadowPages::pageSize(int level) const { return static_cast<double>(levelTexel(level)) * SP_PAGE; }

int64_t ShadowPages::pageOf(double coordinate, double pageSize) {
    return static_cast<int64_t>(std::floor(coordinate / pageSize));
}

void ShadowPages::sunPlane(const Sun& sun, const double p[3], double& a, double& b, double& c) {
    const double q[3] = {p[0] - sun.anchor[0], p[1] - sun.anchor[1], p[2] - sun.anchor[2]};
    a = dot3(sun.s, q) + sun.offset[0];
    b = -dot3(sun.u, q) + sun.offset[1];
    c = dot3(sun.d, q) + sun.offset[2];
}

void ShadowPages::sunCoordinates(const bromath::Vec3& p, double& a, double& b, double& c, bool next) const {
    const double q[3] = {origin_[0] + static_cast<double>(p.x),
                         origin_[1] + static_cast<double>(p.y),
                         origin_[2] + static_cast<double>(p.z)};
    sunPlane(sunOf(next), q, a, b, c);
}

void ShadowPages::window(int level, int64_t& x, int64_t& y) const {
    x = sun_.ox[level];
    y = sun_.oy[level];
}

int ShadowPages::clipmapEntry(int level, int64_t x, int64_t y, bool next) const {
    if (level < 0 || level >= config_.levels) return -1;
    const Sun& sun = sunOf(next);
    if (x < sun.ox[level] || x >= sun.ox[level] + SP_WINDOW || y < sun.oy[level] || y >= sun.oy[level] + SP_WINDOW)
        return -1;
    return clipFirst(next) + level * SP_LEVEL_ENTRIES + static_cast<int>(wrap(y) * SP_WINDOW + wrap(x));
}

ShadowPages::EntryView ShadowPages::entry(int index) const {
    EntryView v;
    if (index < 0 || index >= entryCount()) return v;
    const Entry& e = entries_[static_cast<size_t>(index)];
    v.x = e.x;
    v.y = e.y;
    v.physical = e.physical;
    v.drawn = e.drawn;
    v.dirty = stale(e);
    v.needed = neededNow(e);
    return v;
}

int ShadowPages::mapOfEntry(int index, int& mip) const {
    mip = 0;
    const int clip = config_.levels * SP_LEVEL_ENTRIES;
    // (The maps run in the lights' order: a local light listed before the
    // sun puts its faces before the sun's levels.)
    if (index < clip || isNext(index)) {
        const bool next = isNext(index);
        const int level = (index - clipFirst(next)) / SP_LEVEL_ENTRIES;
        for (size_t m = 0; m < maps_.size(); ++m)
            if (maps_[m].kind == SP_KIND_CLIPMAP && maps_[m].next == next && maps_[m].level == level)
                return static_cast<int>(m);
        return -1;
    }
    const int slot = (index - clip) / SP_LOCAL_ENTRIES;
    const int j = (index - clip) % SP_LOCAL_ENTRIES;
    mip = j >= 84 ? 3 : j >= 80 ? 2 : j >= 64 ? 1 : 0;
    for (size_t m = 0; m < maps_.size(); ++m)
        if (maps_[m].kind == SP_KIND_LOCAL && maps_[m].level == slot) return static_cast<int>(m);
    return -1;
}

// --- A frame's lights ---

void ShadowPages::beginFrame(const bromath::Vec3& eye, const std::array<double, 3>& origin) {
    ++serial_;
    eye_ = eye;
    origin_ = origin;
    maps_.clear();
    std::swap(dynamic_, dynamicWas_);
    dynamic_.clear();
    settling_.clear();
    lightsSet_ = false;
    leftOut_ = 0;
    invalid_.clear();
    sun_.on = false;
    for (LocalSlot& s : locals_) s.seen = false;
    // (Only the entries last frame flagged: the rest hold none.)
    for (const int32_t i : touched_) {
        Entry& e = entries_[static_cast<size_t>(i)];
        e.fresh = false;
    }
    touched_.clear();
}

void ShadowPages::release(int index) {
    Entry& e = entries_[static_cast<size_t>(index)];
    freePage(e.physical);
    freePage(e.still);
    e.drawn = false;
    e.dirty = e.moved = e.pure = false;
}

void ShadowPages::freePage(int32_t& page) {
    if (page < 0) return;
    owner_[static_cast<size_t>(page)] = -1;
    free_.push_back(page);
    page = -1;
}

void ShadowPages::releaseMap(int first, int count) {
    for (int i = first; i < first + count; ++i) {
        release(i);
        entries_[static_cast<size_t>(i)].needed = 0;
        entries_[static_cast<size_t>(i)].occupied = false;
    }
}

void ShadowPages::moveWindows(Sun& sun, int first) {
    const double eye[3] = {origin_[0] + static_cast<double>(eye_.x),
                           origin_[1] + static_cast<double>(eye_.y),
                           origin_[2] + static_cast<double>(eye_.z)};
    double ea, eb, ec;
    sunPlane(sun, eye, ea, eb, ec);
    for (int level = 0; level < config_.levels; ++level) {
        const double size = pageSize(level);
        const int64_t ox = pageOf(ea, size) - SP_WINDOW / 2;
        const int64_t oy = pageOf(eb, size) - SP_WINDOW / 2;
        if (sun.haveWindows && ox == sun.ox[level] && oy == sun.oy[level]) continue;
        sun.ox[level] = ox;
        sun.oy[level] = oy;
        // Each slot holds the one page of the window congruent to it: a page
        // the window left gives its slot (and its physical page) to the one
        // that came in.
        for (int sy = 0; sy < SP_WINDOW; ++sy)
            for (int sx = 0; sx < SP_WINDOW; ++sx) {
                const int64_t x = ox + wrap(sx - ox), y = oy + wrap(sy - oy);
                const int i = first + level * SP_LEVEL_ENTRIES + sy * SP_WINDOW + sx;
                Entry& e = entries_[static_cast<size_t>(i)];
                if (e.occupied && e.x == x && e.y == y) continue;
                release(i);
                e.occupied = true;
                e.x = x;
                e.y = y;
                e.needed = 0;
            }
    }
    sun.haveWindows = true;
}

void ShadowPages::beginBasis(Sun& sun, const double d[3], const Sun* from) const {
    // mlookAt's: across = normalize(d x up), up' = across x d.
    const double up[3] = {0.0, std::fabs(d[1]) > 0.99 ? 0.0 : 1.0, std::fabs(d[1]) > 0.99 ? 1.0 : 0.0};
    double s[3] = {d[1] * up[2] - d[2] * up[1], d[2] * up[0] - d[0] * up[2], d[0] * up[1] - d[1] * up[0]};
    const double sl = std::sqrt(dot3(s, s));
    for (double& v : s) v /= sl;
    const double u[3] = {s[1] * d[2] - s[2] * d[1], s[2] * d[0] - s[0] * d[2], s[0] * d[1] - s[1] * d[0]};
    const double eye[3] = {origin_[0] + static_cast<double>(eye_.x),
                           origin_[1] + static_cast<double>(eye_.y),
                           origin_[2] + static_cast<double>(eye_.z)};
    double offset[3] = {0.0, 0.0, 0.0};
    if (from) sunPlane(*from, eye, offset[0], offset[1], offset[2]);
    std::memcpy(sun.s, s, sizeof(s));
    std::memcpy(sun.u, u, sizeof(u));
    std::memcpy(sun.d, d, sizeof(sun.d));
    std::memcpy(sun.anchor, eye, sizeof(eye));
    std::memcpy(sun.offset, offset, sizeof(offset));
}

bool ShadowPages::fitRange(Sun& sun, const bromath::AABB3& box, const bromath::AABB3& depthBox, bool grow) const {
    // The casters' rect across the light: where their shadows can fall, cull
    // margins in. The depth range along the light: the casters' extent
    // without their margins (a margin of "anywhere" would spread the depth's
    // precision over kilometres and take every shadow near its receiver),
    // grown in coarse steps (a change redraws every page, so it moves
    // rarely) and never shrunk; what a vertex hook carries past it toward the
    // light is laid on the near plane (shadow.bk caster_clip) and still casts.
    sun.casterRect[0] = sun.casterRect[2] = 1e300;
    sun.casterRect[1] = sun.casterRect[3] = -1e300;
    bool grew = false;
    if (!bromath::aisEmpty(box)) {
        double cs[8][3];
        worldCorners(box, origin_, cs);
        for (auto& p : cs) {
            double a, b, c;
            sunPlane(sun, p, a, b, c);
            sun.casterRect[0] = std::min(sun.casterRect[0], a);
            sun.casterRect[1] = std::max(sun.casterRect[1], a);
            sun.casterRect[2] = std::min(sun.casterRect[2], b);
            sun.casterRect[3] = std::max(sun.casterRect[3], b);
        }
        worldCorners(bromath::aisEmpty(depthBox) ? box : depthBox, origin_, cs);
        double lo = 1e300, hi = -1e300;
        for (auto& p : cs) {
            double a, b, c;
            sunPlane(sun, p, a, b, c);
            lo = std::min(lo, c);
            hi = std::max(hi, c);
        }
        if (!sun.haveRange || lo < sun.zLo || hi > sun.zHi) {
            grew = sun.haveRange;
            if (grew && !grow) return true;
            if (sun.haveRange) {
                lo = std::min(lo, sun.zLo);
                hi = std::max(hi, sun.zHi);
            }
            const double step = std::exp2(std::ceil(std::log2(std::max(16.0, (hi - lo) * 0.25))));
            sun.zLo = std::floor((lo - step * 0.5) / step) * step;
            sun.zHi = std::ceil((hi + step * 0.5) / step) * step;
            sun.haveRange = true;
        }
    }
    if (!sun.haveRange) {
        sun.zLo = -64.0;
        sun.zHi = 64.0;
    }
    return grew;
}

void ShadowPages::show() {
    // The entries trade places (each physical page follows its entry): the
    // built clipmap's at the shown one's, the shown one's freed.
    const int clip = config_.levels * SP_LEVEL_ENTRIES, first = clipFirst(true);
    for (int i = 0; i < clip; ++i) {
        std::swap(entries_[static_cast<size_t>(i)], entries_[static_cast<size_t>(first + i)]);
        for (const int j : {i, first + i}) {
            const Entry& e = entries_[static_cast<size_t>(j)];
            if (e.physical >= 0) owner_[static_cast<size_t>(e.physical)] = j;
        }
    }
    std::swap(sun_, next_);
    releaseMap(first, clip);
    next_ = Sun{};
    building_ = ready_ = false;
    ++shown_;
}

void ShadowPages::addLevelMaps(const Sun& sun, bool next) {
    // A level's map: an ortho window over its pages, relative to the eye.
    const double eye[3] = {origin_[0] + static_cast<double>(eye_.x),
                           origin_[1] + static_cast<double>(eye_.y),
                           origin_[2] + static_cast<double>(eye_.z)};
    double ea, eb, ec;
    sunPlane(sun, eye, ea, eb, ec);
    bromath::Mat4 rot = bromath::midentity();
    for (int c = 0; c < 3; ++c) {
        rot.at(0, c) = static_cast<float>(sun.s[c]);
        rot.at(1, c) = static_cast<float>(sun.u[c]);
        rot.at(2, c) = static_cast<float>(-sun.d[c]);
    }
    const float zNear = static_cast<float>(sun.zLo - ec), zFar = static_cast<float>(sun.zHi - ec);
    for (int level = 0; level < config_.levels; ++level) {
        const double size = pageSize(level), w = size * SP_WINDOW;
        const double a0 = static_cast<double>(sun.ox[level]) * size - ea;
        const double b0 = static_cast<double>(sun.oy[level]) * size - eb;
        Map m;
        m.kind = SP_KIND_CLIPMAP;
        m.level = level;
        m.first = clipFirst(next) + level * SP_LEVEL_ENTRIES;
        m.light = sun.lightIndex;
        m.lightId = sun.lightId;
        m.relViewProj = bromath::mmul(makeOrthoZeroToOne(static_cast<float>(a0), static_cast<float>(a0 + w),
                                                         static_cast<float>(-(b0 + w)), static_cast<float>(-b0),
                                                         zNear, zFar),
                                      rot);
        m.viewProj = bromath::mmul(m.relViewProj, bromath::mtranslate(-eye_));
        m.texel = levelTexel(level);
        m.zNear = zNear;
        m.zFar = zFar;
        m.ortho = true;
        m.bias = sun.bias;
        m.normalBias = sun.normalBias;
        m.next = next;
        maps_.push_back(m);
    }
}

void ShadowPages::setSun(const ShadowSun& sun) {
    double d[3] = {sun.direction.x, sun.direction.y, sun.direction.z};
    const double len = std::sqrt(dot3(d, d));
    if (len < 1e-9) return;
    for (double& v : d) v /= len;
    const int clip = config_.levels * SP_LEVEL_ENTRIES;
    if (!sun_.had || sun.lightId != sun_.lightId) {
        // Another light's pages: nothing of them holds.
        releaseMap(0, clip);
        releaseMap(clipFirst(true), clip);
        sun_ = Sun{};
        next_ = Sun{};
        building_ = ready_ = false;
        behind_ = 0.0;
        beginBasis(sun_, d, nullptr);
        sun_.had = true;
        sun_.lightId = sun.lightId;
    } else if (building_ && (ready_ || ((outgrown_ || behind_ >= kTurnLate) &&
                                        serial_ - begun_ >= static_cast<uint64_t>(config_.buildFrames)))) {
        show();   // (not whole only where the shown one is worse)
    }
    for (Sun* s : {&sun_, &next_}) {
        s->lightIndex = sun.lightIndex;
        s->bias = sun.bias;
        s->normalBias = sun.normalBias;
        s->reach = sun.reach;
    }
    sun_.on = true;
    const auto between = [](const double a[3], const double b[3]) { return std::acos(std::clamp(dot3(a, b), -1.0, 1.0)); };
    if (dot3(turnNow_, turnNow_) > 0.5) {
        const double step = between(turnNow_, d);
        turnRate_ += 0.2 * (step - turnRate_);
        turning_ = step > 1e-7 ? turning_ + 1 : 0;
    }
    std::memcpy(turnNow_, d, sizeof(d));
    behind_ = between(sun_.d, d);
    if (turning_ == 0) slow_ = lates_ = 0;

    // The sun turned past the shown clipmap, or its casters outgrew the
    // depth range: the next one begins, about the eye, in light space of the
    // sun as it is now. While it turns steadily, past sunTurn within
    // kSteadyFrames, it begins as soon as the last is shown: steps of sunTurn
    // surge and stall under the history's ease, ones a few frames apart glide.
    constexpr double kSteadyFrames = 600.0, kSteadyTurn = 1e-5;
    const double sunTurn = static_cast<double>(config_.sunTurn);
    const bool steady = turning_ >= kSteadyRun && turnRate_ * kSteadyFrames >= sunTurn;
    const double turn = steady ? kSteadyTurn : sunTurn;
    const bool outgrown = fitRange(sun_, sun.casters, sun.depthCasters, false);
    if (!building_ && (outgrown || dot3(sun_.d, d) < std::cos(turn))) {
        next_ = Sun{};
        next_.had = true;
        next_.lightId = sun.lightId;
        next_.lightIndex = sun.lightIndex;
        next_.bias = sun.bias;
        next_.normalBias = sun.normalBias;
        next_.reach = sun.reach;
        beginBasis(next_, d, &sun_);
        building_ = true;
        ready_ = outgrown_ = false;
        late_ = behind_ >= 0.5 * kTurnLate;
        coarser_ = 0;
        begun_ = serial_;
    }
    outgrown_ = building_ && (outgrown_ || outgrown);
    if (building_ && fitRange(next_, sun.casters, sun.depthCasters, true))
        for (int i = clipFirst(true); i < clipFirst(true) + clip; ++i)
            if (entries_[static_cast<size_t>(i)].drawn) entries_[static_cast<size_t>(i)].dirty = true;
    moveWindows(sun_, 0);
    if (building_) moveWindows(next_, clipFirst(true));
    addLevelMaps(sun_, false);
}

bool ShadowPages::addLocal(const ShadowLocal& local) {
    // Its faces' slots: the ones it held, else free ones.
    int slots[6];
    int found = 0;
    for (int f = 0; f < local.faces; ++f) {
        slots[f] = -1;
        for (int s = 0; s < kLocalSlots; ++s)
            if (locals_[s].used && locals_[s].lightId == local.lightId && locals_[s].face == f) slots[f] = s;
    }
    for (int f = 0; f < local.faces; ++f) {
        if (slots[f] >= 0) {
            ++found;
            continue;
        }
        for (int s = 0; s < kLocalSlots && slots[f] < 0; ++s) {
            bool taken = locals_[s].used;
            for (int g = 0; g < f && !taken; ++g) taken = slots[g] == s;
            if (!taken) slots[f] = s;
        }
        if (slots[f] >= 0) ++found;
    }
    if (found < local.faces || static_cast<int>(maps_.size()) + local.faces > SP_MAX_MAPS) {
        ++leftOut_;
        return false;
    }
    for (int f = 0; f < local.faces; ++f) {
        LocalSlot& slot = locals_[slots[f]];
        const int first = localFirst(slots[f]);
        if (!slot.used) {
            releaseMap(first, SP_LOCAL_ENTRIES);
            slot.used = true;
            slot.lightId = local.lightId;
            slot.face = f;
            slot.viewProj = local.viewProj[f];
            slot.rotProj = local.rotProj[f];
            slot.hasWorldPos = local.hasWorldPos;
            for (int k = 0; k < 3; ++k) slot.worldPos[k] = local.worldPos[k];
            for (int j = 0; j < SP_LOCAL_ENTRIES; ++j) {
                Entry& e = entries_[static_cast<size_t>(first + j)];
                const int mip = j >= 84 ? 3 : j >= 80 ? 2 : j >= 64 ? 1 : 0;
                const int n = SP_LOCAL >> mip, k = j - mipFirst(mip);
                e.x = k % n;
                e.y = k / n;
                e.occupied = true;
            }
        } else {
            bool moved = false;
            if (local.hasWorldPos && slot.hasWorldPos) {
                const bool posMoved = std::fabs(slot.worldPos[0] - local.worldPos[0]) > 1e-4 ||
                                      std::fabs(slot.worldPos[1] - local.worldPos[1]) > 1e-4 ||
                                      std::fabs(slot.worldPos[2] - local.worldPos[2]) > 1e-4;
                const bool rotMoved =
                    std::memcmp(slot.rotProj.data, local.rotProj[f].data, sizeof(slot.rotProj.data)) != 0;
                moved = posMoved || rotMoved;
            } else {
                moved = std::memcmp(slot.viewProj.data, local.viewProj[f].data, sizeof(slot.viewProj.data)) != 0;
            }
            slot.viewProj = local.viewProj[f];
            slot.rotProj = local.rotProj[f];
            slot.hasWorldPos = local.hasWorldPos;
            for (int k = 0; k < 3; ++k) slot.worldPos[k] = local.worldPos[k];
            if (moved) {
                // The light moved: its pages wait to be redrawn.
                for (int j = 0; j < SP_LOCAL_ENTRIES; ++j)
                    if (entries_[static_cast<size_t>(first + j)].drawn) entries_[static_cast<size_t>(first + j)].dirty = true;
            }
        }
        slot.seen = true;
        Map m;
        m.kind = SP_KIND_LOCAL;
        m.level = slots[f];
        m.first = first;
        m.light = local.lightIndex;
        m.lightId = local.lightId;
        m.face = f;
        m.relViewProj = local.relViewProj[f];
        m.viewProj = local.viewProj[f];
        m.texelPerMetre = local.texelPerMetre;
        m.zNear = local.zNear;
        m.zFar = local.zFar;
        m.ortho = false;
        m.bias = local.bias;
        m.normalBias = local.normalBias;
        maps_.push_back(m);
    }
    return true;
}

void ShadowPages::endLights() {
    for (int s = 0; s < kLocalSlots; ++s) {
        if (!locals_[s].used || locals_[s].seen) continue;
        releaseMap(localFirst(s), SP_LOCAL_ENTRIES);
        locals_[s].used = false;
    }
    // The clipmap built: its levels' maps after the sampled ones.
    if (sun_.on && building_) addLevelMaps(next_, true);
    // The casters' changes met before the maps were set.
    lightsSet_ = true;
    for (const ShadowWorldBox& box : invalid_) invalidateWorld(box);
    invalid_.clear();
    History& h = history_[serial_ % 8];
    h.serial = serial_;
    h.sun = sun_.on;
    h.building = sun_.on && building_;
    h.shown = shown_;
    std::memcpy(h.ox, sun_.ox, sizeof(h.ox));
    std::memcpy(h.oy, sun_.oy, sizeof(h.oy));
    std::memcpy(h.nx, next_.ox, sizeof(h.nx));
    std::memcpy(h.ny, next_.oy, sizeof(h.ny));
    for (int s = 0; s < kLocalSlots; ++s) {
        h.localId[s] = locals_[s].used ? locals_[s].lightId : 0u;
        h.localFace[s] = locals_[s].face;
    }
}

// --- Casters ---

void ShadowPages::planeRect(const Sun& sun, const bromath::AABB3& box, double rect[4]) const {
    double cs[8][3];
    worldCorners(box, origin_, cs);
    rect[0] = rect[2] = 1e300;
    rect[1] = rect[3] = -1e300;
    for (auto& p : cs) {
        double a, b, c;
        sunPlane(sun, p, a, b, c);
        rect[0] = std::min(rect[0], a);
        rect[1] = std::max(rect[1], a);
        rect[2] = std::min(rect[2], b);
        rect[3] = std::max(rect[3], b);
    }
}

bool ShadowPages::levelRect(const Map& m, const double rect[4], int64_t r[4]) const {
    const int level = m.level;
    const double size = pageSize(level), border = static_cast<double>(m.texel) * SP_BORDER;
    const Sun& sun = sunOf(m.next);
    const int64_t ox = sun.ox[level], oy = sun.oy[level];
    const auto clampPage = [&](double v, int64_t o) {
        const double p = std::floor(v / size);
        return static_cast<int64_t>(std::clamp(p, static_cast<double>(o), static_cast<double>(o + SP_WINDOW - 1)));
    };
    if (rect[1] + border < ox * size || rect[0] - border >= (ox + SP_WINDOW) * size ||
        rect[3] + border < oy * size || rect[2] - border >= (oy + SP_WINDOW) * size)
        return false;
    r[0] = clampPage(rect[0] - border, ox);
    r[1] = clampPage(rect[1] + border, ox);
    r[2] = clampPage(rect[2] - border, oy);
    r[3] = clampPage(rect[3] + border, oy);
    return true;
}

template <class F>
void ShadowPages::forLevelRect(const Map& m, const double rect[4], F&& f) {
    int64_t r[4];
    if (!levelRect(m, rect, r)) return;
    for (int64_t y = r[2]; y <= r[3]; ++y)
        for (int64_t x = r[0]; x <= r[1]; ++x) f(m.first + static_cast<int>(wrap(y) * SP_WINDOW + wrap(x)));
}

template <class F>
void ShadowPages::forPageRects(const bromath::AABB3& box, int minLevel, int maxLevel, bool next, F&& f) {
    if (bromath::aisEmpty(box)) return;
    double cs[8][3];
    corners(box, cs);
    double rect[4], nextRect[4];
    if (sun_.on) planeRect(sun_, box, rect);
    if (sun_.on && building_) planeRect(next_, box, nextRect);
    for (size_t mi = 0; mi < maps_.size(); ++mi) {
        const Map& m = maps_[mi];
        if (m.kind == SP_KIND_CLIPMAP) {
            if (m.next && !next) continue;
            int64_t r[4];
            if (m.level >= minLevel && m.level <= maxLevel && levelRect(m, m.next ? nextRect : rect, r))
                f(static_cast<int>(mi), 0, r);
        } else {
            // The box in the face's (u, v): of one that reaches behind the
            // light, the part before it (its corners there, and where its
            // edges pass a plane just before the light).
            constexpr double kBefore = 1e-4;
            // Wholly past the light's reach, or wholly behind the face: in none
            // of its pages (a perspective map's w is the distance along it).
            if (!m.ortho) {
                double c[4], half = 0.0;
                const double mid[3] = {0.5 * (cs[0][0] + cs[7][0]), 0.5 * (cs[0][1] + cs[7][1]),
                                       0.5 * (cs[0][2] + cs[7][2])};
                for (int k = 0; k < 3; ++k) half += (cs[7][k] - mid[k]) * (cs[7][k] - mid[k]);
                half = std::sqrt(half);
                clipOf(m.viewProj, mid, c);
                if (c[3] - half > static_cast<double>(m.zFar) || c[3] + half < kBefore) continue;
            }
            double u0 = 1e300, u1 = -1e300, v0 = 1e300, v1 = -1e300;
            const auto take = [&](const double c[4]) {
                const double u = std::clamp(0.5 * c[0] / c[3] + 0.5, -1.0, 2.0);
                const double v = std::clamp(0.5 - 0.5 * c[1] / c[3], -1.0, 2.0);
                u0 = std::min(u0, u);
                u1 = std::max(u1, u);
                v0 = std::min(v0, v);
                v1 = std::max(v1, v);
            };
            double clip[8][4];
            for (int k = 0; k < 8; ++k) {
                clipOf(m.viewProj, cs[k], clip[k]);
                if (clip[k][3] >= kBefore) take(clip[k]);
            }
            for (int k = 0; k < 8; ++k)
                for (int bit = 1; bit < 8; bit <<= 1) {
                    const double *a = clip[k], *b = clip[k | bit];
                    if ((k & bit) || (a[3] >= kBefore) == (b[3] >= kBefore)) continue;
                    const double t = (kBefore - a[3]) / (b[3] - a[3]);
                    const double c[4] = {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, 0.0, kBefore};
                    take(c);
                }
            constexpr double kEdge = static_cast<double>(SP_BORDER) / SP_PAGE;   // the coarsest mip's border
            if (u0 > 1.0 + kEdge || u1 < -kEdge || v0 > 1.0 + kEdge || v1 < -kEdge) continue;
            for (int mip = 0; mip < SP_LOCAL_MIPS; ++mip) {
                const int n = SP_LOCAL >> mip;
                const double border = static_cast<double>(SP_BORDER) / (n * SP_PAGE);
                const int x0 = std::clamp(static_cast<int>(std::floor((u0 - border) * n)), 0, n - 1);
                const int x1 = std::clamp(static_cast<int>(std::floor((u1 + border) * n)), 0, n - 1);
                const int y0 = std::clamp(static_cast<int>(std::floor((v0 - border) * n)), 0, n - 1);
                const int y1 = std::clamp(static_cast<int>(std::floor((v1 + border) * n)), 0, n - 1);
                const int64_t r[4] = {x0, x1, y0, y1};
                f(static_cast<int>(mi), mip, r);
            }
        }
    }
}

template <class F>
void ShadowPages::forPages(const bromath::AABB3& box, int minLevel, int maxLevel, bool next, F&& f) {
    forPageRects(box, minLevel, maxLevel, next, [&](int mi, int mip, const int64_t* r) {
        const Map& m = maps_[static_cast<size_t>(mi)];
        if (m.kind == SP_KIND_CLIPMAP) {
            for (int64_t y = r[2]; y <= r[3]; ++y)
                for (int64_t x = r[0]; x <= r[1]; ++x) f(m.first + static_cast<int>(wrap(y) * SP_WINDOW + wrap(x)));
        } else {
            const int n = SP_LOCAL >> mip;
            for (int64_t y = r[2]; y <= r[3]; ++y)
                for (int64_t x = r[0]; x <= r[1]; ++x) f(m.first + mipFirst(mip) + static_cast<int>(y * n + x));
        }
    });
}

ShadowWorldBox ShadowPages::toWorldBox(const bromath::AABB3& box) const {
    ShadowWorldBox out;
    if (bromath::aisEmpty(box)) return out;
    out.empty = false;
    out.min[0] = origin_[0] + static_cast<double>(box.min.x);
    out.min[1] = origin_[1] + static_cast<double>(box.min.y);
    out.min[2] = origin_[2] + static_cast<double>(box.min.z);
    out.max[0] = origin_[0] + static_cast<double>(box.max.x);
    out.max[1] = origin_[1] + static_cast<double>(box.max.y);
    out.max[2] = origin_[2] + static_cast<double>(box.max.z);
    return out;
}

bromath::AABB3 ShadowPages::toSceneBox(const ShadowWorldBox& box) const {
    if (box.empty) return bromath::aempty3();
    return bromath::AABB3{
        {static_cast<float>(box.min[0] - origin_[0]),
         static_cast<float>(box.min[1] - origin_[1]),
         static_cast<float>(box.min[2] - origin_[2])},
        {static_cast<float>(box.max[0] - origin_[0]),
         static_cast<float>(box.max[1] - origin_[1]),
         static_cast<float>(box.max[2] - origin_[2])},
    };
}

void ShadowPages::invalidate(const bromath::AABB3& box) {
    invalidateWorld(toWorldBox(box));
}

void ShadowPages::invalidateWorld(const ShadowWorldBox& box) {
    if (box.empty) return;
    if (!lightsSet_) {
        invalid_.push_back(box);
        return;
    }
    forPages(toSceneBox(box), 0, SP_MAX_LEVELS, true, [this](int i) {
        Entry& e = entries_[static_cast<size_t>(i)];
        if (e.drawn) e.dirty = true;
    });
}

void ShadowPages::drewLacking() { lacking_.insert(lacking_.end(), drawnNow_.begin(), drawnNow_.end()); }

void ShadowPages::redrawLacking() {
    for (const int32_t i : lacking_) {
        Entry& e = entries_[static_cast<size_t>(i)];
        if (e.drawn) e.dirty = true;
    }
    lacking_.clear();
}

void ShadowPages::invalidateAll() {
    for (Entry& e : entries_)
        if (e.drawn) e.dirty = true;
}

int ShadowPages::swayLevel() const {
    const int l = static_cast<int>(std::lround(std::log2(config_.swayTexel / config_.finestTexel)));
    return std::clamp(l, 0, config_.levels - 1);
}


void ShadowPages::addDynamic(const bromath::AABB3& box) { dynamic_.push_back(toWorldBox(box)); }

void ShadowPages::addSettling(uint32_t id, const bromath::AABB3& box) { settling_.emplace_back(id, box); }

bool ShadowPages::settled(uint32_t id) const {
    return std::find(unsettled_.begin(), unsettled_.end(), id) == unsettled_.end();
}

void ShadowPages::markSettling() {
    unsettled_.clear();
    if (settling_.empty()) return;
    // Which pages are stale, once for all of them and in order: mostly few are,
    // and a wide caster lies over thousands, so these are held against its
    // rectangle, not its pages against them.
    stalePages_.clear();
    for (size_t i = 0; i < entries_.size(); ++i) {
        const Entry& e = entries_[i];
        if (e.occupied && e.drawn && e.dirty && neededNow(e)) stalePages_.push_back(static_cast<int>(i));
    }
    if (stalePages_.empty()) return;
    for (const auto& [id, box] : settling_) {
        bool stale = false;
        forPageRects(box, 0, SP_MAX_LEVELS, false, [&](int mi, int mip, const int64_t* r) {
            if (stale) return;
            const Map& m = maps_[static_cast<size_t>(mi)];
            const bool sun = m.kind == SP_KIND_CLIPMAP;
            const int first = sun ? m.first : m.first + mipFirst(mip), n = sun ? SP_WINDOW : SP_LOCAL >> mip;
            for (auto it = std::lower_bound(stalePages_.begin(), stalePages_.end(), first);
                 it != stalePages_.end() && *it < first + n * n && !stale; ++it) {
                const int64_t x = (*it - first) % n, y = (*it - first) / n;
                stale = sun ? wrap(x - r[0]) <= r[1] - r[0] && wrap(y - r[2]) <= r[3] - r[2]
                            : x >= r[0] && x <= r[1] && y >= r[2] && y <= r[3];
            }
        });
        if (stale) unsettled_.push_back(id);
    }
}

void ShadowPages::markDynamic() {
    // Where the local lights' shadows can fall: a box outside every one of
    // these is in none of their pages, which is most of what moves (a cube
    // face's far corner lies sqrt(3) times its reach away).
    struct Ball {
        double at[3];
        double r2;
    };
    std::vector<Ball> balls;
    bool all = false;   // a map whose light's place is not known: every box is looked at
    uint32_t last = 0;
    for (const Map& m : maps_) {
        if (m.kind == SP_KIND_CLIPMAP) continue;
        const LocalSlot& slot = locals_[static_cast<size_t>(m.level)];
        if (!slot.hasWorldPos) all = true;
        if (!balls.empty() && m.lightId == last) continue;
        last = m.lightId;
        const double r = static_cast<double>(m.zFar) * 1.7320509;
        balls.push_back({{slot.worldPos[0], slot.worldPos[1], slot.worldPos[2]}, r * r});
    }
    if (balls.empty()) return;
    const auto reached = [&](const ShadowWorldBox& box) {
        if (all) return true;
        for (const Ball& b : balls) {
            double d2 = 0.0;
            for (int k = 0; k < 3; ++k) {
                const double d = std::max({box.min[k] - b.at[k], b.at[k] - box.max[k], 0.0});
                d2 += d * d;
            }
            if (d2 <= b.r2) return true;
        }
        return false;
    };
    // (A clipmap level range that is empty: the local maps alone.)
    for (const std::vector<ShadowWorldBox>* boxes : {&dynamic_, &dynamicWas_})
        for (const ShadowWorldBox& box : *boxes) {
            if (box.empty || !reached(box)) continue;
            const bool now = boxes == &dynamic_;
            forPages(toSceneBox(box), 1, 0, false, [this, now](int i) {
                Entry& e = entries_[static_cast<size_t>(i)];
                if (e.drawn) e.moved = true;
                if (now) e.crossed = serial_;
            });
        }
}

int ShadowPages::fitMoving(const ShadowPlan& plan, double& a, double& b) {
    struct Mover {
        double rect[4];
        double away;    // from the eye, m
        double shown;   // its size over how far it is
    };
    std::vector<Mover> movers;
    movers.reserve(dynamic_.size() + settling_.size());
    const auto add = [&](const bromath::AABB3& box) {
        if (bromath::aisEmpty(box) || bromath::aisEmpty(seen_) || box.min.x > seen_.max.x || box.max.x < seen_.min.x ||
            box.min.y > seen_.max.y || box.max.y < seen_.min.y || box.min.z > seen_.max.z || box.max.z < seen_.min.z)
            return;
        const bromath::Vec3 closest{std::clamp(eye_.x, box.min.x, box.max.x),
                                    std::clamp(eye_.y, box.min.y, box.max.y),
                                    std::clamp(eye_.z, box.min.z, box.max.z)};
        Mover m;
        planeRect(sun_, box, m.rect);
        m.away = std::max(static_cast<double>(bromath::vlen(closest - eye_)), 0.01);
        m.shown = std::max(m.rect[1] - m.rect[0], m.rect[3] - m.rect[2]) / m.away;
        movers.push_back(m);
    };
    for (const ShadowWorldBox& box : dynamic_)
        if (!box.empty) add(toSceneBox(box));
    for (const auto& [id, box] : settling_) add(box);
    // The finest level whose map holds the rect inside the edge it fades
    // over (lighting_helpers.bk make_moving_tap), no finer than a pixel there.
    const auto levelOf = [&](const double rect[4], double away) {
        const double span = std::max(rect[1] - rect[0], rect[3] - rect[2]);
        const double pixel = plan.pixelAngle > 0.0f ? plan.pixelAngle * away : static_cast<double>(plan.orthoPixel);
        const double texel = std::max(span / (0.7 * config_.movingSize), 0.5 * pixel);
        return std::max(static_cast<int>(std::ceil(std::log2(texel / config_.finestTexel))), 0);
    };
    const int s = swayLevel();
    const Mover* best = nullptr;
    for (const Mover& m : movers)
        if (levelOf(m.rect, m.away) < s && (!best || m.shown > best->shown)) best = &m;
    if (!best) return fitted_ = -1;
    // With it whatever else moves beside it (a creature is many meshes), while
    // the whole stays within twice its size.
    double rect[4] = {best->rect[0], best->rect[1], best->rect[2], best->rect[3]};
    const double most = 2.0 * std::max(rect[1] - rect[0], rect[3] - rect[2]);
    for (const Mover& m : movers) {
        const double u[4] = {std::min(rect[0], m.rect[0]), std::max(rect[1], m.rect[1]), std::min(rect[2], m.rect[2]),
                             std::max(rect[3], m.rect[3])};
        if (std::max(u[1] - u[0], u[3] - u[2]) <= most) std::copy(u, u + 4, rect);
    }
    a = 0.5 * (rect[0] + rect[1]);
    b = 0.5 * (rect[2] + rect[3]);
    // (A level finer only once it fits well inside it: at the edge between
    // two a wingbeat would change the shadow's grain each beat.)
    int level = levelOf(rect, best->away);
    if (fitted_ == level + 1) {
        const double pad = 0.15 * std::max(rect[1] - rect[0], rect[3] - rect[2]);
        const double wide[4] = {rect[0] - pad, rect[1] + pad, rect[2] - pad, rect[3] + pad};
        level = levelOf(wide, 1.3 * best->away);
    }
    return fitted_ = level < s ? level : -1;
}

void ShadowPages::planMoving(ShadowPlan& out) {
    out.movingSize = 0;
    for (ShadowMovingMap& mm : out.moving) mm = {};
    if (!sun_.on || !sun_.haveWindows) return;
    const int n = config_.movingSize;
    const double eye[3] = {origin_[0] + static_cast<double>(eye_.x),
                           origin_[1] + static_cast<double>(eye_.y),
                           origin_[2] + static_cast<double>(eye_.z)};
    double ea, eb, ec;
    sunPlane(sun_, eye, ea, eb, ec);
    const int s = swayLevel();
    out.movingSize = n;
    double fa = 0.0, fb = 0.0;
    const int fit = fitMoving(out, fa, fb);
    for (int k = 0; k < SP_MOVING_MAPS; ++k) {
        // [0] what sways, at the sway level; [1] the fitted one; then the
        // cascades from the sway level.
        const int level = std::min(k == 0 ? s : k == 1 ? fit : s + (k - 2) * config_.movingStep, config_.levels - 1);
        if (level < 0) continue;
        const Map* m = nullptr;
        for (const Map& c : maps_)
            if (c.kind == SP_KIND_CLIPMAP && !c.next && c.level == level) m = &c;
        if (!m || out.viewCount >= SP_MAX_VIEWS + SP_MOVING_MAPS) continue;
        // The eye's texel in the level (or the fitted middle's), the square about it in whole texels,
        // in the window's texels.
        const double texel = static_cast<double>(levelTexel(level));
        const int64_t x0 = static_cast<int64_t>(std::floor((k == 1 ? fa : ea) / texel)) - n / 2 - sun_.ox[level] * SP_PAGE;
        const int64_t y0 = static_cast<int64_t>(std::floor((k == 1 ? fb : eb) / texel)) - n / 2 - sun_.oy[level] * SP_PAGE;
        ShadowMovingMap& mm = out.moving[k];
        mm.level = level;
        mm.view = out.viewCount;
        mm.originX = static_cast<int>(x0);
        mm.originY = static_cast<int>(y0);
        mm.atlasX = (k % SP_MOVING_COLUMNS) * n;
        mm.atlasY = (k / SP_MOVING_COLUMNS) * n;
        ShadowViewPlan& v = out.views[out.viewCount++];
        v = ShadowViewPlan{};
        v.map = static_cast<int>(m - maps_.data());
        v.x = mm.originX;
        v.y = mm.originY;
        v.w = v.h = n;
        v.kind = k == 0 ? ShadowViewKind::Sway : ShadowViewKind::Moving;
        v.sun = true;
        v.plants = k == 0 ? ShadowPlants::Swaying : ShadowPlants::None;
        v.scratchX = mm.atlasX;
        v.scratchY = mm.atlasY;
        cropView(*m, 0, static_cast<double>(x0), static_cast<double>(y0), static_cast<double>(x0 + n),
                 static_cast<double>(y0 + n), v);
    }
}

void ShadowPages::setSeen(const bromath::AABB3& box) { seen_ = box; }

void ShadowPages::markBase() {
    // The sun: the finest level whose kBasePages pages a side span where a
    // shadow can fall in view (a pixel that wants a coarser level, with none
    // drawn there, takes the finer).
    // What is seen and what casts, both across the light: where a shadow
    // can fall in view. The clipmap built has its own, drawn before it is
    // shown.
    for (const Map& m : maps_) {
        if (m.kind != SP_KIND_CLIPMAP || m.level != 0 || bromath::aisEmpty(seen_)) continue;
        const Sun& sun = sunOf(m.next);
        double rect[4];
        planeRect(sun, seen_, rect);
        rect[0] = std::max(rect[0], sun.casterRect[0]);
        rect[1] = std::min(rect[1], sun.casterRect[1]);
        rect[2] = std::max(rect[2], sun.casterRect[2]);
        rect[3] = std::min(rect[3], sun.casterRect[3]);
        if (rect[0] > rect[1] || rect[2] > rect[3]) continue;
        const double span = std::max(rect[1] - rect[0], rect[3] - rect[2]);
        int level = 0;
        while (level < config_.levels - 1 && span > kBasePages * pageSize(level)) ++level;
        // (Where even the coarsest level spans it in more than kBasePages
        // pages, as from high up, the land to the horizon: that many pages
        // of it about the level's window's middle. The whole window was more
        // than the pool holds, needed every frame and never drawn.)
        const double most = kBasePages * pageSize(level);
        const int64_t mid[2] = {sun.ox[level] + SP_WINDOW / 2, sun.oy[level] + SP_WINDOW / 2};
        for (int a = 0; a < 2; ++a) {
            double& lo = rect[2 * a];
            double& hi = rect[2 * a + 1];
            if (hi - lo <= most) continue;
            const double c = std::clamp(static_cast<double>(mid[a]) * pageSize(level), lo + 0.5 * most, hi - 0.5 * most);
            lo = c - 0.5 * most;
            hi = c + 0.5 * most;
        }
        // (A clipmap's level maps run in order from its level 0's.)
        forLevelRect((&m)[level], rect, [this](int i) {
            Entry& e = entries_[static_cast<size_t>(i)];
            if (e.occupied) e.base = serial_;
        });
    }
    // A local map: its coarsest mip's one page.
    for (const Map& m : maps_)
        if (m.kind != SP_KIND_CLIPMAP)
            entries_[static_cast<size_t>(m.first + mipFirst(SP_LOCAL_MIPS - 1))].base = serial_;
}

// --- Requests ---

void ShadowPages::request(uint64_t serial, std::span<const uint32_t> bits) {
    const History& h = history_[serial % 8];
    if (h.serial != serial || serial == 0) return;
    newestRequest_ = std::max(newestRequest_, serial);
    const int clip = config_.levels * SP_LEVEL_ENTRIES, nextFirst = clipFirst(true);
    const size_t words = std::min(bits.size(), (entries_.size() + 31) / 32);
    for (size_t w = 0; w < words; ++w) {
        uint32_t word = bits[w];
        while (word) {
            const int bit = std::countr_zero(word);
            word &= word - 1;
            int i = static_cast<int>(w * 32 + bit);
            if (i >= entryCount()) break;
            if (i < clip || i >= nextFirst) {
                // A clipmap's page: the shown one's while no other has been
                // shown since; the one built then, now built or shown.
                if (!h.sun) continue;
                const bool next = i >= nextFirst;
                const int64_t *hx = h.ox, *hy = h.oy;
                if (next) {
                    if (!h.building) continue;
                    hx = h.nx;
                    hy = h.ny;
                    if (h.shown + 1 == shown_) i -= nextFirst;
                    else if (h.shown != shown_ || !building_) continue;
                } else if (h.shown != shown_) {
                    continue;
                }
                const int k = next ? static_cast<int>(w * 32 + bit) - nextFirst : i;
                const int level = k / SP_LEVEL_ENTRIES, slot = k % SP_LEVEL_ENTRIES;
                const int64_t x = hx[level] + wrap(slot % SP_WINDOW - hx[level]);
                const int64_t y = hy[level] + wrap(slot / SP_WINDOW - hy[level]);
                const Entry& e = entries_[static_cast<size_t>(i)];
                if (!e.occupied || e.x != x || e.y != y) continue;   // gone from the window since
            } else {
                const int s = (i - clip) / SP_LOCAL_ENTRIES;
                if (!locals_[s].used || h.localId[s] != locals_[s].lightId || h.localFace[s] != locals_[s].face)
                    continue;
            }
            Entry& e = entries_[static_cast<size_t>(i)];
            e.needed = std::max(e.needed, serial);
        }
    }
}


}  // namespace bro::scene
