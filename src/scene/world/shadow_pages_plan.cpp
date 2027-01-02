// ShadowPages' frame (shadow_pages.h): what it draws, its page table and the
// world service's jobs.

#include "scene/world/shadow_pages.h"

#include "scene/depth_policy.h"

#include <algorithm>
#include <cmath>

namespace bro::scene {

namespace {

int64_t wrap(int64_t v) { return ((v % SP_WINDOW) + SP_WINDOW) % SP_WINDOW; }

// A page of the clipmap built is wrong by nothing on screen while the shown
// one is as good as the sun's: its error is under a pixel, under every page
// shown. Once the sun has turned enough to see (kTurnShown radians), or will
// have in kTurnSoon frames, it is over the pages that would refine the shown
// one, under the ones it shows next to nothing for.
constexpr float kNextError = 0.5f, kTurnError = 24.0f;
constexpr double kTurnShown = ShadowPages::kTurnLate, kTurnSoon = 200.0;
// How many frames the next clipmap is to take then, and how many levels
// coarser than asked it may be drawn to.
constexpr double kTurnFrames = 10.0;
constexpr int kMaxCoarser = 3;

// Where a page falls along a curve (Morton's) through its level's window, so
// that the pages the world service grants one after another lie together and
// share their views.
uint64_t blockOrder(int64_t x, int64_t y) {
    uint64_t o = 0;
    for (int b = 0; b < 6; ++b) o |= static_cast<uint64_t>((x >> b) & 1) << (2 * b) | static_cast<uint64_t>((y >> b) & 1) << (2 * b + 1);
    return o;
}

// A view's worth of pages: 4 x 4 of them.
constexpr int kBlockBits = 4;

// The wants in the order the service takes them, each block of a level's
// the price of a view: its first page the whole, the rest kMorePage.
void priceBlocks(std::vector<ShadowPageWant>& wants) {
    std::sort(wants.begin(), wants.end(), [](const ShadowPageWant& a, const ShadowPageWant& b) {
        if (a.required != b.required) return a.required;
        if (a.error != b.error) return a.error > b.error;
        if (a.size != b.size) return a.size > b.size;
        if (a.order != b.order) return a.order < b.order;
        return a.key < b.key;
    });
    for (size_t i = 1; i < wants.size(); ++i) {
        const ShadowPageWant &a = wants[i - 1], &b = wants[i];
        if (a.required == b.required && a.error == b.error && a.size == b.size && a.plants == b.plants &&
            a.order >> kBlockBits == b.order >> kBlockBits && a.order != b.order)
            wants[i].units = kMorePage;
    }
}

}  // namespace

void shadowCoverRects(const std::vector<uint8_t>& grid, int w, int h, int maxSide, int block, std::vector<int>& out) {
    out.clear();
    block = std::max(block, 1);
    const int bw = (w + block - 1) / block, bh = (h + block - 1) / block;
    std::vector<uint8_t> set(static_cast<size_t>(bw) * bh, 0);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            if (grid[static_cast<size_t>(y) * w + x]) set[static_cast<size_t>(y / block) * bw + x / block] = 1;
    const int side = std::max(1, maxSide / block);
    for (int y = 0; y < bh; ++y)
        for (int x = 0; x < bw; ++x) {
            if (!set[static_cast<size_t>(y) * bw + x]) continue;
            int rw = 1;
            while (x + rw < bw && rw < side && set[static_cast<size_t>(y) * bw + x + rw]) ++rw;
            int rh = 1;
            for (; y + rh < bh && rh < side; ++rh) {
                bool full = true;
                for (int i = 0; i < rw && full; ++i) full = set[static_cast<size_t>(y + rh) * bw + x + i] != 0;
                if (!full) break;
            }
            for (int j = 0; j < rh; ++j)
                for (int i = 0; i < rw; ++i) set[static_cast<size_t>(y + j) * bw + x + i] = 0;
            const int cx = x * block, cy = y * block;
            out.insert(out.end(), {cx, cy, std::min(rw * block, w - cx), std::min(rh * block, h - cy)});
        }
}

int ShadowPages::allocate() {
    if (!free_.empty()) {
        const int p = free_.back();
        free_.pop_back();
        return p;
    }
    // The least recently needed page that no one needs now.
    int best = -1;
    uint64_t oldest = ~0ull;
    for (size_t p = 0; p < owner_.size(); ++p) {
        const int o = owner_[p];
        if (o < 0) continue;
        const Entry& e = entries_[static_cast<size_t>(o)];
        if (neededNow(e) || e.fresh) continue;
        if (e.needed < oldest) {
            oldest = e.needed;
            best = static_cast<int>(p);
        }
    }
    if (best < 0) return -1;
    release(owner_[static_cast<size_t>(best)]);
    best = free_.back();   // (release gave it back, and its still depth's)
    free_.pop_back();
    ++stats_.evicted;
    return best;
}

int ShadowPages::allocateFor(int i) {
    Entry& e = entries_[static_cast<size_t>(i)];
    e.fresh = true;
    touched_.push_back(i);
    const int p = allocate();
    if (p >= 0) owner_[static_cast<size_t>(p)] = i;
    else e.fresh = false;
    return p;
}

bool ShadowPages::overPart(int i, ShadowPart& part) {
    Entry& e = entries_[static_cast<size_t>(i)];
    if (e.crossed != serial_ && (e.pure || e.still >= 0)) {
        // Nothing is over it now: its still depth is the page.
        if (!e.pure) {
            freePage(e.physical);
            std::swap(e.physical, e.still);
        }
        e.pure = true;
        e.moved = false;
        return false;
    }
    part = ShadowPart::All;
    if (e.still >= 0) {
        part = ShadowPart::Over;
    } else if (const int p = allocateFor(i); p >= 0) {
        if (e.pure) {
            // What was there before it came is the still depth.
            e.still = e.physical;
            e.physical = p;
            e.drawn = false;
            part = ShadowPart::Over;
        } else {
            e.still = p;
            part = ShadowPart::Still;
        }
    }
    return true;
}

void ShadowPages::grant(std::span<const uint64_t> keys) { granted_.insert(granted_.end(), keys.begin(), keys.end()); }

void ShadowPages::viewMatrix(const Map& m, const Rect& r, ShadowViewPlan& v) const {
    cropView(m, r.mip, static_cast<double>(r.x * SP_PAGE - SP_BORDER), static_cast<double>(r.y * SP_PAGE - SP_BORDER),
             static_cast<double>((r.x + r.w) * SP_PAGE + SP_BORDER),
             static_cast<double>((r.y + r.h) * SP_PAGE + SP_BORDER), v);
}

void ShadowPages::cropView(const Map& m, int mip, double tx0, double ty0, double tx1, double ty1,
                           ShadowViewPlan& v) const {
    const int n = m.kind == SP_KIND_CLIPMAP ? SP_WINDOW : SP_LOCAL >> mip;
    const double total = static_cast<double>(n) * SP_PAGE;
    const double u0 = tx0 / total, u1 = tx1 / total;
    const double v0 = ty0 / total, v1 = ty1 / total;
    // (u, v) are Vulkan's: v runs down, against bromath's clip y.
    const double x0 = 2.0 * u0 - 1.0, x1 = 2.0 * u1 - 1.0;
    const double y0 = 1.0 - 2.0 * v1, y1 = 1.0 - 2.0 * v0;
    bromath::Mat4 crop = bromath::midentity();
    crop.at(0, 0) = static_cast<float>(2.0 / (x1 - x0));
    crop.at(0, 3) = static_cast<float>(-(x1 + x0) / (x1 - x0));
    crop.at(1, 1) = static_cast<float>(2.0 / (y1 - y0));
    crop.at(1, 3) = static_cast<float>(-(y1 + y0) / (y1 - y0));
    v.relViewProj = bromath::mmul(crop, m.relViewProj);
    v.frustum = makeFrustum(bromath::mmul(crop, m.viewProj));
    v.texelsW = static_cast<int>(std::lround(tx1 - tx0));
    v.texelsH = static_cast<int>(std::lround(ty1 - ty0));
    v.ortho = m.ortho;
    v.texel = m.kind == SP_KIND_CLIPMAP ? m.texel : 0.0f;
    v.texelPerMetre = m.kind == SP_KIND_LOCAL ? std::ldexp(m.texelPerMetre, mip) : 0.0f;
}

void ShadowPages::plan(ShadowPlan& out) {
    stats_ = {};
    stats_.leftOut = leftOut_;
    drawnNow_.clear();
    out.origin = eye_;
    out.serial = serial_;
    out.mapCount = 0;
    for (int i = 0; i < ShadowPlan::kMaxLights; ++i) {
        out.lightMap[i] = -1;
        out.lightMapCount[i] = 0;
        out.lightReach[i] = 0.0f;
    }
    out.finestTexel = config_.finestTexel;
    out.levels = config_.levels;
    out.swayLevel = swayLevel();
    out.poolColumns = config_.poolColumns;
    out.poolRows = config_.poolRows;
    out.scratchSize = config_.scratchSize;
    out.viewCount = 0;
    out.copyOut.clear();
    out.copyIn.clear();
    out.staticPages = 0;
    out.plantPages = 0;
    out.stillUnits = 0.0;
    out.plantUnits = 0.0;
    out.nextCount = 0;
    out.entryCount = entryCount();
    out.movingSize = 0;
    for (ShadowMovingMap& mm : out.moving) mm = {};
    // (The table ends before the clipmap built: nothing samples it.)
    out.table.assign(static_cast<size_t>(clipFirst(true)), 0u);

    for (const Map& m : maps_) {
        if (m.next ? out.nextCount >= SP_MAX_LEVELS : out.mapCount >= SP_MAX_MAPS) continue;
        ShadowMapPlan& p = m.next ? out.next[out.nextCount] : out.maps[out.mapCount];
        p.relViewProj = m.relViewProj;
        p.viewProj = m.viewProj;
        p.kind = m.kind;
        p.light = m.light;
        p.level = m.kind == SP_KIND_CLIPMAP ? m.level : 0;
        p.firstEntry = m.first;
        p.originX = m.kind == SP_KIND_CLIPMAP ? static_cast<int>(wrap(sunOf(m.next).ox[m.level])) : 0;
        p.originY = m.kind == SP_KIND_CLIPMAP ? static_cast<int>(wrap(sunOf(m.next).oy[m.level])) : 0;
        p.texel = m.texel;
        p.texelPerMetre = m.texelPerMetre;
        p.zNear = m.zNear;
        p.zFar = m.zFar;
        p.ortho = m.ortho;
        p.bias = m.bias;
        p.normalBias = m.normalBias;
        if (m.next) {
            ++out.nextCount;
            continue;
        }
        if (m.light >= 0 && m.light < ShadowPlan::kMaxLights) {
            if (out.lightMap[m.light] < 0) out.lightMap[m.light] = out.mapCount;
            ++out.lightMapCount[m.light];
            if (m.kind == SP_KIND_CLIPMAP) out.lightReach[m.light] = sun_.reach;
        }
        ++out.mapCount;
    }
    if (maps_.empty()) {
        wants_.clear();
        granted_.clear();
        return;
    }

    // The base pages, the settling casters still in stale pages, and the
    // local maps' pages what moves makes stale.
    markBase();
    markSettling();
    markDynamic();

    // The base pages missing or stale (drawn now: they are what shows while
    // a page waits), then the world service's grants of last frame still
    // wanted, each with a physical page.
    std::vector<int> drawPages;
    std::vector<uint8_t> chosen(entries_.size(), 0);   // 1 + its ShadowPart
    int mip = 0;
    // A stale needed page is redrawn now too, while staleNow allows (what
    // waited longest first, then the finest): it shows a caster where it no
    // longer is, not merely a coarser texel. (The clipmap built shows
    // nothing: its pages wait for grants.)
    std::vector<uint64_t> keys, staleKeys;
    for (size_t i = 0; i < static_cast<size_t>(clipFirst(true)); ++i) {
        const Entry& e = entries_[i];
        if (e.base == serial_ && (!e.drawn || stale(e))) keys.push_back(i);
        else if (e.drawn && stale(e) && neededNow(e)) staleKeys.push_back(i);
    }
    if (const size_t most = static_cast<size_t>(static_cast<float>(std::max(config_.staleNow, 0)) / thrift_); staleKeys.size() > most) {
        std::stable_sort(staleKeys.begin(), staleKeys.end(), [this](uint64_t a, uint64_t b) {
            return entries_[a].waited > entries_[b].waited;
        });
        for (size_t k = most; k < staleKeys.size(); ++k)
            if (Entry& e = entries_[staleKeys[k]]; e.waited < UINT16_MAX) ++e.waited;
        staleKeys.resize(most);
    }
    keys.insert(keys.end(), staleKeys.begin(), staleKeys.end());
    std::sort(keys.begin(), keys.end());   // drawn finest first
    // (A frame that granted all that was wanted could have drawn more.)
    if (const double granted = static_cast<double>(granted_.size()); granted > drawRate_ || wants_.size() > granted_.size())
        drawRate_ += 0.1 * (granted - drawRate_);
    const size_t requiredKeys = keys.size();
    keys.insert(keys.end(), granted_.begin(), granted_.end());
    size_t requiredPages = 0;   // drawPages' first, the base and stale-now pages
    for (size_t k = 0; k < keys.size(); ++k) {
        if (k == requiredKeys) requiredPages = drawPages.size();
        const uint64_t key = keys[k];
        if (key >= entries_.size()) continue;
        const int i = static_cast<int>(key);
        Entry& e = entries_[key];
        if (chosen[key] || !e.occupied || mapOfEntry(i, mip) < 0 || !neededNow(e) || (e.drawn && !stale(e))) continue;
        // (Only what moves over it changed: that alone is drawn.)
        ShadowPart part = ShadowPart::All;
        if (e.drawn && !e.dirty && !overPart(i, part)) {
            e.waited = 0;
            continue;
        }
        if (part == ShadowPart::All) freePage(e.still);
        if (e.physical < 0) {
            e.physical = allocateFor(i);
            if (e.physical < 0) continue;
            e.drawn = false;
        }
        chosen[key] = static_cast<uint8_t>(1 + static_cast<int>(part));
        drawPages.push_back(i);
    }
    if (requiredKeys == keys.size()) requiredPages = drawPages.size();
    granted_.clear();

    // Rects: a group a (map, mip, class, part), each its grid's cells covered
    // exactly, coarser blocks where the frame's views run out. The classes,
    // in the order they are packed: the pages required now (base, stale),
    // then the world service's grants (a grant that waits shows a coarser
    // page a frame longer).
    enum : int { kRequired = 0, kGranted = 1 };
    struct Group {
        int map, mip, n;
        int cls;
        ShadowPart part;
        std::vector<uint8_t> grid;
        std::vector<int> rects;
        int block = 1;
    };
    std::vector<Group> groups;
    const auto cellOf = [&](int i, int& map, int& m, int& x, int& y, int& n) {
        map = mapOfEntry(i, m);
        const Entry& e = entries_[static_cast<size_t>(i)];
        if (maps_[static_cast<size_t>(map)].kind == SP_KIND_CLIPMAP) {
            const int level = maps_[static_cast<size_t>(map)].level;
            const Sun& sun = sunOf(maps_[static_cast<size_t>(map)].next);
            x = static_cast<int>(e.x - sun.ox[level]);
            y = static_cast<int>(e.y - sun.oy[level]);
            n = SP_WINDOW;
        } else {
            x = static_cast<int>(e.x);
            y = static_cast<int>(e.y);
            n = SP_LOCAL >> m;
        }
    };
    const auto addPages = [&](const int* pages, size_t count, int cls) {
        for (size_t k = 0; k < count; ++k) {
            int map, m, x, y, n;
            cellOf(pages[k], map, m, x, y, n);
            const ShadowPart part = static_cast<ShadowPart>(chosen[static_cast<size_t>(pages[k])] - 1);
            Group* g = nullptr;
            for (Group& h : groups)
                if (h.map == map && h.mip == m && h.cls == cls && h.part == part) g = &h;
            if (!g) {
                groups.push_back({map, m, n, cls, part, std::vector<uint8_t>(static_cast<size_t>(n) * n, 0), {}, 1});
                g = &groups.back();
            }
            g->grid[static_cast<size_t>(y) * n + x] = 1;
        }
    };
    addPages(drawPages.data(), requiredPages, kRequired);
    addPages(drawPages.data() + requiredPages, drawPages.size() - requiredPages, kGranted);
    const int maxSide = std::max(1, (config_.scratchSize - 2 * SP_BORDER) / SP_PAGE);
    int total = 0;
    for (Group& g : groups) {
        shadowCoverRects(g.grid, g.n, g.n, maxSide, 1, g.rects);
        total += static_cast<int>(g.rects.size() / 4);
    }
    while (total > SP_MAX_VIEWS) {
        Group* worst = nullptr;
        for (Group& g : groups)
            if (g.block < g.n && g.rects.size() > 4 && (!worst || g.rects.size() > worst->rects.size())) worst = &g;
        if (!worst) break;
        total -= static_cast<int>(worst->rects.size() / 4);
        worst->block *= 2;
        shadowCoverRects(worst->grid, worst->n, worst->n, maxSide, worst->block, worst->rects);
        total += static_cast<int>(worst->rects.size() / 4);
    }

    // Packed into the scratch target in shelves, a class at a time, tallest
    // first: the required pages, then the grants; a rect that does not fit
    // waits (its pages stay wanted).
    // Those that waited longest come first: with more to draw than a frame
    // has views, each gets its turn, and none keeps what has long moved on.
    const auto entryAt = [&](int map, int mip, int x, int y) {
        const Map& m = maps_[static_cast<size_t>(map)];
        if (m.kind != SP_KIND_CLIPMAP) return m.first + SP_LOCAL_MIP_FIRST(mip) + y * (SP_LOCAL >> mip) + x;
        const Sun& sun = sunOf(m.next);
        return m.first + static_cast<int>(wrap(sun.oy[m.level] + y) * SP_WINDOW + wrap(sun.ox[m.level] + x));
    };
    std::vector<Rect> rects[2];
    for (const Group& g : groups)
        for (size_t k = 0; k + 3 < g.rects.size(); k += 4)
            {
            Rect r{g.map, g.mip, g.rects[k], g.rects[k + 1], g.rects[k + 2], g.rects[k + 3], g.part};
            for (int y = r.y; y < r.y + r.h; ++y)
                for (int x = r.x; x < r.x + r.w; ++x)
                    if (g.grid[static_cast<size_t>(y) * g.n + x])
                        r.waited = std::max(r.waited, entries_[static_cast<size_t>(entryAt(r.map, r.mip, x, y))].waited);
            rects[g.cls].push_back(r);
        }
    const auto first = [](const Rect& a, const Rect& b) { return a.waited != b.waited ? a.waited > b.waited : a.h > b.h; };
    for (auto& rs : rects) std::stable_sort(rs.begin(), rs.end(), first);
    std::vector<uint8_t> inView(entries_.size(), 0);
    int shelfX = 0, shelfY = 0, shelfH = 0;
    const int scratch = config_.scratchSize;
    const auto place = [&](const Rect& r) -> bool {
        if (out.viewCount >= SP_MAX_VIEWS) return false;
        const int tw = r.w * SP_PAGE + 2 * SP_BORDER, th = r.h * SP_PAGE + 2 * SP_BORDER;
        if (tw > scratch) return false;
        int x = shelfX, y = shelfY, h = shelfH;
        if (x + tw > scratch) {
            y += h;
            x = 0;
            h = 0;
        }
        if (y + th > scratch) return false;
        shelfX = x;
        shelfY = y;
        shelfH = h;
        const Map& m = maps_[static_cast<size_t>(r.map)];
        ShadowViewPlan& v = out.views[out.viewCount++];
        v = ShadowViewPlan{};
        v.map = r.map;
        v.mip = r.mip;
        v.x = r.x;
        v.y = r.y;
        v.w = r.w;
        v.h = r.h;
        v.kind = ShadowViewKind::Pages;
        v.part = r.part;
        v.sun = m.kind == SP_KIND_CLIPMAP;
        v.scratchX = shelfX;
        v.scratchY = shelfY;
        viewMatrix(m, r, v);
        // What sways: the swaying map over the sway level and finer, the
        // cached depth past it.
        v.plants = v.sun && m.level > swayLevel() ? ShadowPlants::All : ShadowPlants::None;
        shelfX += tw;
        shelfH = std::max(shelfH, th);
        // Its pages: the group's cells inside it.
        int pages = 0;
        for (int y = r.y; y < r.y + r.h; ++y)
            for (int x = r.x; x < r.x + r.w; ++x) {
                const int i = entryAt(r.map, r.mip, x, y);
                Entry& e = entries_[static_cast<size_t>(i)];
                if (chosen[static_cast<size_t>(i)] != 1 + static_cast<int>(r.part) || inView[static_cast<size_t>(i)]) continue;
                inView[static_cast<size_t>(i)] = 1;
                ShadowPageCopy c;
                c.scratchX = v.scratchX + (x - r.x) * SP_PAGE;
                c.scratchY = v.scratchY + (y - r.y) * SP_PAGE;
                c.physical = e.still;
                if (r.part == ShadowPart::Over) out.copyIn.push_back(c);
                if (r.part != ShadowPart::Still) c.physical = e.physical;
                c.plants = v.plants == ShadowPlants::All;
                ++out.staticPages;
                out.plantPages += c.plants;
                ++pages;
                out.copyOut.push_back(c);
            }
        (v.plants == ShadowPlants::All ? out.plantUnits : out.stillUnits) += shadowViewUnits(pages);
        return true;
    };
    for (const Rect& r : rects[kRequired]) place(r);
    for (const Rect& r : rects[kGranted]) place(r);
    stats_.views = static_cast<uint32_t>(out.viewCount);
    // A page granted and not drawn gives its physical page back if it had
    // nothing in it, and the one it was to have its still depth in.
    for (const int i : drawPages) {
        Entry& e = entries_[static_cast<size_t>(i)];
        if (inView[static_cast<size_t>(i)]) {
            e.waited = 0;
            continue;
        }
        if (e.waited < UINT16_MAX) ++e.waited;
        e.fresh = false;
        if (chosen[static_cast<size_t>(i)] == 1 + static_cast<int>(ShadowPart::Still)) {
            freePage(e.still);
        } else if (!e.drawn && e.still >= 0) {
            freePage(e.physical);
            std::swap(e.physical, e.still);
            e.drawn = true;
        } else if (!e.drawn) {
            release(i);
        }
    }
    // The moving maps, after the views of pages.
    planMoving(out);

    // The page table: this frame's draws (in the pool before the lit
    // passes sample it) and the pages that held depth before.
    for (const int i : drawPages) {
        Entry& e = entries_[static_cast<size_t>(i)];
        if (!inView[static_cast<size_t>(i)]) continue;
        drawnNow_.push_back(i);
        ++stats_.drawn;
        // (Its still depth alone: what moves goes in over it next frame.)
        e.fresh = !e.drawn;
        if (chosen[static_cast<size_t>(i)] == 1 + static_cast<int>(ShadowPart::Still)) continue;
        touched_.push_back(i);
        e.drawn = true;
        e.dirty = e.moved = false;
        e.pure = e.crossed != serial_;
    }
    // The page table, and the world service's jobs (every needed page not
    // drawn or stale; the clipmap built's are planNext's, under a pixel: what
    // the shown one leaves), in one pass over the shown maps' entries: it
    // reads tens of thousands of them, and the pass is bound by their memory.
    wants_.clear();
    const int sway = swayLevel();
    for (size_t mi = 0; mi < maps_.size(); ++mi) {
        const Map& m = maps_[mi];
        if (m.next) continue;   // (planNext's)
        const bool clip = m.kind == SP_KIND_CLIPMAP;
        const int count = clip ? SP_LEVEL_ENTRIES : SP_LOCAL_ENTRIES;
        for (int i = m.first; i < m.first + count; ++i) {
            const Entry& e = entries_[static_cast<size_t>(i)];
            const bool needed = neededNow(e);
            stats_.needed += needed;
            // (A stale page no one needs is not sampled: a coarser one is.)
            if (e.drawn && e.physical >= 0 && !(stale(e) && !needed)) {
                out.table[static_cast<size_t>(i)] = SP_RESIDENT | static_cast<uint32_t>(e.physical);
                stats_.resident += needed;
            }
            if (!needed || (e.drawn && !stale(e))) continue;
            int level = clip ? m.level : 0;
            if (!clip) mapOfEntry(i, level);
            const int top = clip ? config_.levels - 1 : SP_LOCAL_MIPS - 1;
            // Its ancestors: the nearest drawn (what shows in its place) and
            // whether any is needed (else this is the top of its chain).
            int shown = -1;
            bool neededAbove = false;
            for (int k = 1; level + k <= top; ++k) {
                int a;
                if (clip) {
                    a = clipmapEntry(level + k, e.x >> k, e.y >> k, m.next);
                } else {
                    const int n = SP_LOCAL >> (level + k);
                    a = m.first + SP_LOCAL_MIP_FIRST(level + k) + static_cast<int>((e.y >> k) * n + (e.x >> k));
                }
                if (a < 0) continue;
                const Entry& anc = entries_[static_cast<size_t>(a)];
                if (shown < 0 && anc.drawn) shown = k;
                neededAbove = neededAbove || neededNow(anc);
            }
            ShadowPageWant w;
            w.key = static_cast<uint64_t>(i);
            w.error = e.drawn ? 1.0f : shown > 0 ? std::min(std::ldexp(1.0f, shown), 64.0f) : 64.0f;
            w.size = std::ldexp(1.0, level);
            w.required = !e.drawn && !neededAbove;
            w.plants = clip && level > sway;
            if (clip) w.order = blockOrder(e.x - sunOf(false).ox[level], e.y - sunOf(false).oy[level]);
            wants_.push_back(w);
        }
    }
    // Required only while the pool can hold what is needed: past it a
    // required page would be granted every frame and find no page to draw
    // into, holding back every other producer's work.
    const uint32_t pool = static_cast<uint32_t>(config_.poolColumns * config_.poolRows);
    // (While the sun turns on and on, two clipmaps are held whole, one shown
    // and one built: a level coarser throughout looks steady, where one that
    // found no page would be shown with holes.)
    const uint32_t held = building_ && turning_ >= kSteadyRun ? 2 * stats_.needed : stats_.needed;
    if (stats_.needed > pool)
        for (ShadowPageWant& w : wants_) w.required = false;
    stats_.wanted = static_cast<uint32_t>(wants_.size());
    planNext();
    priceBlocks(wants_);

    // More pages needed than the pool holds: the levels are taken a level
    // coarser for a pixel, and finer again once a level finer would fit
    // (a level finer about quadruples the near pages). Held a few frames
    // after each step, while the requests that read it come back.
    const int least = std::max(least_, slow_);
    if (biasHeld_ > 0) {
        --biasHeld_;
    } else if (held > pool * 9 / 10 && bias_ < kMaxBias) {
        ++bias_;
        biasHeld_ = kBiasHold;
    } else if (bias_ < least) {
        bias_ = least;
        biasHeld_ = kBiasHold;
    } else if (held < pool / 5 && bias_ > least) {
        --bias_;
        biasHeld_ = kBiasHold;
    }
}

void ShadowPages::planNext() {
    stats_.building = 0;
    ready_ = false;
    if (!building_ || newestRequest_ < begun_) return;
    // How many frames it has: until the shown one is visibly behind the sun
    // (kTurnShown), and once it is, kTurnFrames from its beginning.
    const double elapsed = static_cast<double>(serial_ - begun_);
    const double until = turnRate_ > 1e-9 ? (kTurnShown - behind_) / turnRate_ : (behind_ < kTurnShown ? 1e9 : 0.0);
    const double left = std::max(until, std::max(kTurnFrames - elapsed, 4.0));
    // The pages it is drawn at: the ones asked for, or where they are more
    // than the grants draw in that time, the ones so many levels coarser
    // (each its pages' ancestors, a quarter as many a level). It stays as
    // coarse as it was begun: finer again once it is the one shown.
    // While the sun turns on and on it is drawn as fine as asked, or every
    // turn would blur the shadows and sharpen them again: where that comes
    // too late, all levels are taken coarser instead (slow_) and stay so.
    const bool steady = turning_ >= kSteadyRun;
    std::vector<int> pages;
    const int first = clipFirst(true), count = config_.levels * SP_LEVEL_ENTRIES;
    std::vector<uint8_t> in(static_cast<size_t>(count));
    size_t whole = 0;   // the pages it is drawn at, drawn or not
    for (;; ++coarser_) {
        pages.clear();
        std::fill(in.begin(), in.end(), uint8_t{0});
        size_t undrawn = 0;
        whole = 0;
        for (int i = first; i < first + count; ++i) {
            const Entry& e = entries_[static_cast<size_t>(i)];
            if (!neededNow(e)) continue;
            const int level = (i - first) / SP_LEVEL_ENTRIES;
            const int up = std::min(coarser_, config_.levels - 1 - level);
            int a = up > 0 ? clipmapEntry(level + up, e.x >> up, e.y >> up, true) : i;
            if (a < 0) a = i;
            if (in[static_cast<size_t>(a - first)]) continue;
            in[static_cast<size_t>(a - first)] = 1;
            ++whole;
            const Entry& p = entries_[static_cast<size_t>(a)];
            if (p.drawn && !p.dirty) continue;
            pages.push_back(a);
            ++undrawn;
        }
        if (steady || coarser_ >= kMaxCoarser || static_cast<double>(undrawn) <= drawRate_ * left) break;
    }
    // Ahead of the shown one's finer pages while that is (soon) behind the
    // sun, whose shadows they would only show where they no longer are; else
    // in what it leaves.
    const float error = until < kTurnSoon ? kTurnError : kNextError;
    const int sway = swayLevel();
    // While the sun turns on and on a whole clipmap is drawn for every turn:
    // no faster than the turn needs, its pages spread over the frames until
    // the sun has turned steadyTurn past the one shown (each frame its share
    // of what is left), not as many as there is room for.
    size_t offered = pages.size();
    if (steady && !outgrown_ && turnRate_ > 1e-9) {
        const double due = std::min((static_cast<double>(config_.steadyTurn) * thrift_ - behind_) / turnRate_,
                                    static_cast<double>(kSpreadMost) - elapsed);
        if (due > 1.0) offered = std::min(offered, static_cast<size_t>(std::ceil(static_cast<double>(pages.size()) / due)) + 1);
    }
    if (offered < pages.size()) {
        // The coarsest first, along the curve: what lies together shares a view.
        std::vector<std::pair<uint64_t, int>> byPlace;
        byPlace.reserve(pages.size());
        for (const int i : pages) {
            const Entry& e = entries_[static_cast<size_t>(i)];
            const int level = (i - first) / SP_LEVEL_ENTRIES;
            byPlace.emplace_back(static_cast<uint64_t>(SP_MAX_LEVELS - level) << 32 |
                                     blockOrder(e.x - next_.ox[level], e.y - next_.oy[level]), i);
        }
        std::partial_sort(byPlace.begin(), byPlace.begin() + static_cast<std::ptrdiff_t>(offered), byPlace.end());
        for (size_t k = 0; k < offered; ++k) pages[k] = byPlace[k].second;
    }
    size_t put = 0;
    for (const int i : pages) {
        if (put++ >= offered) break;
        Entry& e = entries_[static_cast<size_t>(i)];
        e.needed = std::max(e.needed, newestRequest_);   // (an ancestor may not have been asked for)
        const int level = (i - first) / SP_LEVEL_ENTRIES;
        ShadowPageWant w;
        w.key = static_cast<uint64_t>(i);
        w.error = error;
        w.size = std::ldexp(1.0, level);
        w.plants = level > sway;
        w.order = blockOrder(e.x - next_.ox[level], e.y - next_.oy[level]);
        wants_.push_back(w);
    }
    stats_.building = static_cast<uint32_t>(pages.size());
    // (An eye on the move asks for a few more every frame: those are drawn
    // once it is shown, as they would be of the shown one.)
    ready_ = pages.size() * 50 <= whole;
    if (steady && !ready_ && !late_ && behind_ >= kTurnShown) {
        late_ = true;
        if (++lates_ >= 2) {
            slow_ = std::min(slow_ + 1, kMaxSlow);
            lates_ = 0;
        }
    } else if (ready_ && !late_) {
        lates_ = 0;
    }
}

}  // namespace bro::scene
