#pragma once

#include "bronze_host/host_tiles.h"
#include "embed/embed_host_class.h"
#include "tilecache/tile_tree.h"

#include <brokernel/api.h>

#include "render/vulkan_compute.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host::tiles_detail {

inline constexpr uint32_t kRecordInts = 16;
inline constexpr uint32_t kTableWords = 36;

// The f32 anchor of a tile and what places its cells about it.
struct TileAnchor {
    float base[3];      // the frame's centre in base coordinates, rounded
    float lost[3];      // the centre less base
    float dirHi[3];     // the base surface's normal at the anchor (cube-sphere: normalize(base)), rounded
    float dirLo[3];     // what the rounding lost
    float point[3];     // the anchor's surface point less the tile's center
};

struct Layer {
    std::string name;
    uint32_t cellBytes = 4;
    size_t tileBytes = 0;
    std::shared_ptr<brokernel::api::GpuBuffer> pool;
};

struct Cache {
    explicit Cache(const tilecache::Config& c);
    ~Cache();
    Cache(const Cache&) = delete;
    Cache& operator=(const Cache&) = delete;
    tilecache::TileTree tree;
    bool destroyed = false;      // destroy(): its GPU memory is released
    bool inUpdate = false;       // re-entrancy guard around JS produce() callback
    uint64_t clearGen = 0;       // bumped by clear() to detect clearing inside produce()
    uint32_t border = 0;
    uint32_t cells = 0;          // a tile's cells along an edge, borders included
    uint32_t producePerUpdate = 8;
    std::vector<Layer> layers;
    std::vector<std::string> invalidatedLayers; // selective layer subset for stale refreshes (empty = all layers)
    std::shared_ptr<brokernel::api::GpuBuffer> drawList;
    std::vector<tilecache::DrawTile> drawn;
    std::vector<int32_t> drawRecords;   // what drawList holds (writeDrawList)
    std::shared_ptr<brokernel::api::GpuBuffer> lookup;
    // The update's batch on the GPU, producePerUpdate records, and its
    // KernelBuffer, made once.
    std::shared_ptr<brokernel::api::GpuBuffer> table;
    bronze::embed::Persistent tableValue;

    // `ranges`: two float32 a slot, the [lo, hi] its producer wrote at
    // 2 * slot; `detail`: one float32 a slot, the error its split would take
    // away. Each batch's are read back without waiting and given to the tree.
    std::shared_ptr<brokernel::api::GpuBuffer> rangePool;
    std::shared_ptr<brokernel::api::GpuBuffer> detailPool;
    struct ReportSlice {
        uint32_t firstSlot = 0;
        uint32_t count = 0;
        std::shared_ptr<render::ComputeReadback> ranges, detail;
        std::vector<tilecache::Production> tiles;
        bool ready() const { return (!ranges || ranges->ready()) && (!detail || detail->ready()); }
    };
    struct Report {
        std::vector<ReportSlice> slices;
        uint64_t batchId = 0;
        bool ready() const {
            for (const ReportSlice& s : slices)
                if (!s.ready()) return false;
            return true;
        }
    };
    std::deque<Report> reports;

    // The next batch's most tiles (pace()): up to producePerUpdate.
    uint32_t batchSize = 1;
    double tileMs = -1.0;
    std::vector<double> levelMs;
    double batchMs = 0.0;
    double fitW = 0.0, fitN = 0.0, fitM = 0.0, fitNN = 0.0, fitNM = 0.0;
    double wantMs = 0.0;
    double credit = 0.0;
    double spendMs = std::numeric_limits<double>::infinity();
    // A level's cost, else the nearest level's timed (the finer first: a
    // descent reaches levels finer than any timed), else the mean.
    double costOf(uint32_t level) const {
        const int32_t n = static_cast<int32_t>(levelMs.size());
        for (int32_t d = 0; d < n + static_cast<int32_t>(level); ++d) {
            const int32_t finer = static_cast<int32_t>(level) + d, coarser = static_cast<int32_t>(level) - d;
            if (finer < n && levelMs[finer] > 0.0) return levelMs[finer];
            if (coarser >= 0 && coarser < n && levelMs[coarser] > 0.0) return levelMs[coarser];
        }
        return tileMs;
    }

    struct InFlight {
        std::vector<tilecache::Production> tiles;
        std::vector<bool> layerMask; // empty = all layers; else per-layer dirty flag
        uint64_t batchId = 0;
        uint64_t ticket = 0;
        std::shared_ptr<render::ComputeSpan> span;   // its GPU time, when timestamps are there
    };
    std::deque<InFlight> inFlight;
    uint64_t nextBatchId = 0;
    uint64_t retiredBatchId = 0;
};

TileAnchor anchorOf(const tilecache::Domain& d, const tilecache::Domain::Frame& f, const tilecache::Vec3d& center);
Cache* cacheOf(bronze::Value self, const char* what);
double numberOr(bronze::Value obj, const char* key, double fallback);
bool numbers(bronze::Value obj, const char* key, double* out, uint32_t n);
bronze::Value vec3(const tilecache::Vec3d& v);
uint32_t clampLength(double len);
void collectReports(Cache& c);
bronze::Value tileObject(Cache& c, const tilecache::Production& p);
void writeLookup(Cache& c);
void writeDrawList(Cache& c);
void pace(Cache& c);
bool retireBatches(Cache& c);

bronze::Value js_update(bronze::Value self, std::span<const bronze::Value> args);
bronze::Value js_drawn(bronze::Value self, std::span<const bronze::Value>);
bronze::Value js_drawnNear(bronze::Value self, std::span<const bronze::Value> args);
bronze::Value js_invalidate(bronze::Value self, std::span<const bronze::Value> args);
bronze::Value js_refreshRegion(bronze::Value self, std::span<const bronze::Value> args);

}  // namespace bro::bronze_host::tiles_detail
