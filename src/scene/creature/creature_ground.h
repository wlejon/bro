#pragma once

// Where the ground is, for what walks on it. A creature's rig asks a
// GroundSource the height under each foot and under its body; HeightPatches
// is one made of height grids the app lays down where its creatures go.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::scene::creature {

class GroundSource {
public:
    virtual ~GroundSource() = default;
    /// The ground's height at (x, z); false where it is not known.
    virtual bool heightAt(float x, float z, float& y) const = 0;
};

/// Height grids by name. A query takes the most recently laid grid that holds
/// the point, read bilinearly; past every grid, the nearest grid's edge.
class HeightPatches final : public GroundSource {
public:
    struct Patch {
        std::string key;
        float x0 = 0, z0 = 0, cell = 1;
        int cols = 0, rows = 0;
        std::vector<float> heights;   // rows * cols, row-major along x
        uint64_t serial = 0;
    };

    /// Lay (or replace) the grid named `key`: `cols` x `rows` heights from
    /// (x0, z0), `cell` m apart. False when the sizes do not agree.
    bool set(const std::string& key, float x0, float z0, float cell, int cols, int rows,
             const float* heights, size_t count);
    bool remove(const std::string& key);
    void clear() { patches_.clear(); }
    size_t size() const { return patches_.size(); }

    bool heightAt(float x, float z, float& y) const override;

private:
    std::vector<Patch> patches_;
    uint64_t serial_ = 0;
};

using GroundRef = std::shared_ptr<const GroundSource>;

} // namespace bro::scene::creature
