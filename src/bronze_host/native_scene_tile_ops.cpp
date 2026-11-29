// native_scene_tile_ops.cpp — TileWorld graph search, region, and coordinate
// operations mounted onto `TileWorld` via installTileWorldOpsMethods.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_values.h"
#include "scene/nodes/tile_world.h"
#include "tile/pathfind.h"
#include "tile/region.h"
#include "tile/coord.h"
#include <string>
#include <vector>

namespace bro::bronze_host {
namespace {

const bro::tile::TileGrid* gridOf(Value self) {
    auto* c = static_cast<HostTileWorldCell*>(g_tileWorldClass.unwrap(self));
    return (c && c->tileWorld()) ? c->tileWorld()->grid() : nullptr;
}

bro::tile::Conn parseConnVal(Value v) {
    if (ev::isString(v) && ev::toUtf8(v) == "vertex") return bro::tile::Conn::Vertex;
    return bro::tile::Conn::Edge;
}

Value makeCellObj(int32_t x, int32_t y) {
    ev::ObjectBuilder ob;
    ob.set("x", x);
    ob.set("y", y);
    return ob.get();
}

Value makeCellArray(const std::vector<bro::tile::Cell>& cells, const bro::tile::TileGrid* filterGrid = nullptr) {
    std::vector<bro::tile::Cell> filtered;
    const std::vector<bro::tile::Cell>* src = &cells;
    if (filterGrid) {
        filtered.reserve(cells.size());
        for (const auto& cell : cells) {
            if (filterGrid->inBounds(cell)) filtered.push_back(cell);
        }
        src = &filtered;
    }
    return hostArrayOf(src->size(), [src](size_t i) {
        return makeCellObj((*src)[i].x, (*src)[i].y);
    });
}

void parseMatchOpts(Value optsIn, bro::tile::Conn& conn, int& layer, bro::tile::MatchFn& match) {
    if (!ev::isObject(optsIn)) return;
    const ev::Persistent opts(optsIn);
    Value connV = ev::getProperty(opts.get(), "conn");
    if (ev::isString(connV)) conn = parseConnVal(connV);
    Value layerV = ev::getProperty(opts.get(), "layer");
    if (ev::isNumber(layerV)) layer = satCast<int>(ev::toDouble(layerV));
    Value flagV = ev::getProperty(opts.get(), "flag");
    if (ev::isNumber(flagV)) {
        match = bro::tile::matchFlag(static_cast<uint32_t>(static_cast<int64_t>(ev::toDouble(flagV))));
    } else {
        Value idV = ev::getProperty(opts.get(), "id");
        if (ev::isNumber(idV)) match = bro::tile::matchTile(layer, satCast<uint16_t>(ev::toDouble(idV)));
    }
}

Value opDistanceField(Value self, std::span<const Value> args) {
    const auto* grid = gridOf(self);
    if (!grid) return makeInt32Array(nullptr, 0);

    std::vector<bro::tile::Cell> sources;
    if (!args.empty() && ev::isObject(args[0])) {
        const ev::Persistent srcP(args[0]);
        Value lenV = ev::getProperty(srcP.get(), "length");
        if (ev::isNumber(lenV)) {
            int32_t n = std::max(0, satCast<int32_t>(ev::toDouble(lenV)));
            for (int32_t i = 0; i < n; ++i) {
                const ev::Persistent item(ev::getElement(srcP.get(), static_cast<uint32_t>(i)));
                if (!ev::isObject(item.get())) continue;
                Value xv = ev::getProperty(item.get(), "x");
                Value yv = ev::getProperty(item.get(), "y");
                if (ev::isNumber(xv) && ev::isNumber(yv)) {
                    sources.push_back({satCast<int>(ev::toDouble(xv)), satCast<int>(ev::toDouble(yv))});
                }
            }
        } else {
            Value xv = ev::getProperty(srcP.get(), "x");
            Value yv = ev::getProperty(srcP.get(), "y");
            if (ev::isNumber(xv) && ev::isNumber(yv)) {
                sources.push_back({satCast<int>(ev::toDouble(xv)), satCast<int>(ev::toDouble(yv))});
            }
        }
    }
    if (sources.empty()) sources.push_back({0, 0});

    uint32_t blockMask = 0;
    bool allowDiag = false;
    bool returnFloats = false;
    std::vector<float> costs;
    if (args.size() > 1 && ev::isObject(args[1])) {
        const ev::Persistent opts(args[1]);
        Value bm = ev::getProperty(opts.get(), "blockMask");
        if (ev::isNumber(bm)) blockMask = static_cast<uint32_t>(static_cast<int64_t>(ev::toDouble(bm)));
        Value ad = ev::getProperty(opts.get(), "allowDiagonal");
        if (ev::isBool(ad)) allowDiag = ev::toBool(ad);
        const ev::Persistent cVal(ev::getProperty(opts.get(), "costs"));
        returnFloats = ev::toBool(cVal.get());
        if (ev::isObject(cVal.get())) readFloatVector(cVal.get(), costs);
    }

    bro::tile::Conn conn = allowDiag ? bro::tile::Conn::Vertex : bro::tile::Conn::Edge;
    bro::tile::PassFn pass = [blockMask](const bro::tile::TileGrid& g, bro::tile::Cell cell) {
        if (g.tile(0, cell) == 0) return false;
        if (blockMask != 0 && (g.flags(cell) & blockMask) != 0) return false;
        return true;
    };

    if (!costs.empty()) {
        bro::tile::CostFn costFn = [&costs](const bro::tile::TileGrid& g, bro::tile::Cell, bro::tile::Cell to) -> float {
            uint16_t tid = g.tile(0, to);
            return (tid < costs.size()) ? costs[tid] : 1.0f;
        };
        auto field = bro::tile::distanceFieldWeighted(*grid, sources, pass, costFn, conn);
        return makeFloat32Array(field);
    }
    auto field = bro::tile::distanceField(*grid, sources, pass, conn);
    if (returnFloats) {
        std::vector<float> ff(field.size());
        for (size_t i = 0; i < field.size(); ++i) ff[i] = static_cast<float>(field[i]);
        return makeFloat32Array(ff);
    }
    return makeInt32Array(field);
}

Value opFloodFill(Value self, std::span<const Value> args) {
    const auto* grid = gridOf(self);
    if (!grid || args.size() < 2) return makeEmptyArray();
    bro::tile::Cell seed{satCast<int>(ev::toDouble(args[0])), satCast<int>(ev::toDouble(args[1]))};
    bro::tile::MatchFn match;
    bro::tile::Conn conn = bro::tile::Conn::Edge;
    int layer = 0;
    if (args.size() > 2) parseMatchOpts(args[2], conn, layer, match);
    if (!match) {
        uint16_t seedId = grid->inBounds(seed) ? grid->tile(layer, seed) : 0;
        match = bro::tile::matchSameTile(layer, seedId);
    }
    return makeCellArray(bro::tile::floodFill(*grid, seed, match, conn));
}

Value opComponents(Value self, std::span<const Value> args) {
    const auto* grid = gridOf(self);
    if (!grid) return makeEmptyArray();
    bro::tile::MatchFn match;
    bro::tile::Conn conn = bro::tile::Conn::Edge;
    int layer = 0;
    if (!args.empty()) parseMatchOpts(args[0], conn, layer, match);
    if (!match) {
        match = [](const bro::tile::TileGrid& g, bro::tile::Cell cell) { return g.tile(0, cell) != 0; };
    }
    auto comps = bro::tile::components(*grid, match, conn);
    return hostArrayOf(comps.size(), [&comps](size_t i) { return makeCellArray(comps[i]); });
}

Value opCellDistance(Value self, std::span<const Value> args) {
    const auto* grid = gridOf(self);
    if (!grid || args.size() < 4) return ev::fromDouble(0);
    return ev::fromDouble(bro::tile::distance(
        grid->topology(),
        {satCast<int>(ev::toDouble(args[0])), satCast<int>(ev::toDouble(args[1]))},
        {satCast<int>(ev::toDouble(args[2])), satCast<int>(ev::toDouble(args[3]))},
        parseConnVal(args.size() > 4 ? args[4] : ev::undefined())));
}

Value opCellRing(Value self, std::span<const Value> args) {
    const auto* grid = gridOf(self);
    if (!grid || args.size() < 3) return makeEmptyArray();
    auto cells = bro::tile::ring(
        grid->topology(),
        {satCast<int>(ev::toDouble(args[0])), satCast<int>(ev::toDouble(args[1]))},
        satCast<int>(ev::toDouble(args[2])),
        parseConnVal(args.size() > 3 ? args[3] : ev::undefined()));
    return makeCellArray(cells, grid);
}

Value opCellsInRange(Value self, std::span<const Value> args) {
    const auto* grid = gridOf(self);
    if (!grid || args.size() < 3) return makeEmptyArray();
    auto cells = bro::tile::range(
        grid->topology(),
        {satCast<int>(ev::toDouble(args[0])), satCast<int>(ev::toDouble(args[1]))},
        satCast<int>(ev::toDouble(args[2])),
        parseConnVal(args.size() > 3 ? args[3] : ev::undefined()));
    return makeCellArray(cells, grid);
}

Value opCellLine(Value self, std::span<const Value> args) {
    const auto* grid = gridOf(self);
    if (!grid || args.size() < 4) return makeEmptyArray();
    return makeCellArray(bro::tile::line(
        grid->topology(),
        {satCast<int>(ev::toDouble(args[0])), satCast<int>(ev::toDouble(args[1]))},
        {satCast<int>(ev::toDouble(args[2])), satCast<int>(ev::toDouble(args[3]))}));
}

Value opCellNeighbors(Value self, std::span<const Value> args) {
    const auto* grid = gridOf(self);
    if (!grid || args.size() < 2) return makeEmptyArray();
    auto nb = bro::tile::neighbors(
        grid->topology(),
        {satCast<int>(ev::toDouble(args[0])), satCast<int>(ev::toDouble(args[1]))},
        parseConnVal(args.size() > 2 ? args[2] : ev::undefined()));
    std::vector<bro::tile::Cell> out;
    out.reserve(static_cast<size_t>(nb.count));
    for (int i = 0; i < nb.count; ++i) out.push_back(nb.items[i]);
    return makeCellArray(out, grid);
}

}  // namespace

void installTileWorldOpsMethods(ev::ClassBinding<HostTileWorldCell>& cls) {
    cls.rawMethod("distanceField", 2, opDistanceField)
       .rawMethod("floodFill", 3, opFloodFill)
       .rawMethod("components", 1, opComponents)
       .rawMethod("cellDistance", 5, opCellDistance)
       .rawMethod("cellRing", 4, opCellRing)
       .rawMethod("cellsInRange", 4, opCellsInRange)
       .rawMethod("cellLine", 4, opCellLine)
       .rawMethod("cellNeighbors", 3, opCellNeighbors);
}

}  // namespace bro::bronze_host
