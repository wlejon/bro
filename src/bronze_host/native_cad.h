#pragma once

// bro.cad: the native half, on `__bro_cad` for js/cad*.js. The solid and what is
// asked of it are in native_cad.cpp, what makes solids in native_cad_make.cpp, and
// sketches, files, drawings and slicing in native_cad_files.cpp; all over src/cad.

#include "bronze_host/host_builder.h"
#include "cad/check.h"
#include "cad/files.h"
#include "cad/tree.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bro::bronze_host {

/// The install of the deferred group (host_js_modules.cpp).
void installCadModule();

/// What a CadSolid in script holds. It does not change, so what is worked out from
/// it stays.
struct CadSolid {
    explicit CadSolid(cad::Body from) : b(std::move(from)) {}
    /// `like`, moved by `m` or given names. All that come from one solid so are
    /// measured once: what it weighs goes along.
    CadSolid(cad::Body from, const CadSolid& like, const cad::Motion& m) : b(std::move(from)) {
        if (m.mirrored() || b.faces.size() != like.b.faces.size()) return;
        weighed_ = like.weighed_, at_ = cad::then(like.at_, m);
    }
    cad::Body b;

    const cad::Mass& mass() {
        if (mass_) return *mass_;
        if (weighed_->mass) return mass_.emplace(cad::movedMass(*weighed_->mass, cad::then(cad::inverse(weighed_->at), at_)));
        mass_ = cad::massOf(b);
        weighed_->mass = mass_, weighed_->at = at_;
        return *mass_;
    }
    const cad::Bounds& box() {
        if (!box_) box_ = cad::boxOf(b);
        return *box_;
    }
    /// The skin as fine as `chord` in a tree of boxes: the last one asked for stays.
    const cad::Tree& tree(double chord) {
        if (!tree_ || chord != chord_) tree_ = std::make_unique<cad::Tree>(cad::skin(b, chord)), chord_ = chord;
        return *tree_;
    }

private:
    struct Weighed {
        std::optional<cad::Mass> mass;
        cad::Motion at;   // where the one that was measured is
    };
    std::shared_ptr<Weighed> weighed_ = std::make_shared<Weighed>();
    cad::Motion at_;      // where this one is, of those that share it
    std::optional<cad::Mass> mass_;
    std::optional<cad::Bounds> box_;
    std::unique_ptr<cad::Tree> tree_;
    double chord_ = 0;
};

Value makeCadSolid(cad::Body b);
/// `b`, which is `like` moved by `m`.
Value makeCadSolid(cad::Body b, const CadSolid& like, const cad::Motion& m);
/// Argument `i` as a solid, or a TypeError.
CadSolid& cadSolidAt(std::span<const Value> a, size_t i);
std::vector<const cad::Body*> cadSolidsAt(std::span<const Value> a, size_t i);
std::string cadTextAt(std::span<const Value> a, size_t i);
std::vector<std::string> cadTextsAt(std::span<const Value> a, size_t i);
/// An array of finite numbers or a typed array, copied; at least `least` of them.
std::vector<double> cadNumbersAt(std::span<const Value> a, size_t i, size_t least = 0);
std::vector<int> cadIdsAt(std::span<const Value> a, size_t i);
/// Nine numbers: the origin, x and z.
cad::Frame cadFrameAt(std::span<const Value> a, size_t i);
/// An outline in numbers, with its pieces' names at `i` + 1: how many rings; for
/// each, how many pieces; for each, 0 and a line's two ends, 1 and an arc's two
/// ends, middle and sweep, or 2 and a spline's points after their number.
cad::Profile cadProfileOf(const std::vector<double>& v, const std::vector<std::string>& names);

Value cadPoint(cad::V3 p);  // [x, y, z]
Value cadNumbers(const std::vector<double>& v);  // a Float64Array

void installCadMake(ObjectBuilder& cad);
void installCadFiles(ObjectBuilder& cad);

}  // namespace bro::bronze_host
