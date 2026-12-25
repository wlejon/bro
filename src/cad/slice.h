#pragma once

// Layers of plastic: walls, filling and supports, and the G-code that lays them.

#include "cad/body.h"

namespace bro::cad {

/// How a layer is filled within its walls. Lines cross from one layer to the next;
/// the others hold one another up on every layer.
enum class Pattern : uint8_t { Lines, Grid, Triangles, Honeycomb, Gyroid, Concentric };

struct SliceOptions {
    Pattern pattern = Pattern::Lines;
    double layer = 0.2, width = 0.45, nozzle = 0.4, filament = 1.75;
    int walls = 3, top = 4, bottom = 4;
    double infill = 0.15;
    bool supports = false;
    double supportAngle = 50 * kPi / 180;  // hung further over than this from upright, held up
    double supportGap = 0.4;               // beside the part
    int skirt = 1;    // lines round the first layer, not touching it
    double brim = 0;  // how far the first layer goes on round the part; then there is no skirt
    double hot = 210, bed = 60;
    double speed = 50, wallSpeed = 30, firstSpeed = 20, bridgeSpeed = 25, travel = 150;  // mm/s
    double retract = 0.8, retractSpeed = 35;
    double x = 110, y = 110;  // where the middle of the part goes on the bed
    double bedX = 220, bedY = 220, height = 250;
    int fan = 255;
};

struct SliceStats {
    int layers = 0;
    double seconds = 0, filament = 0, volume = 0;  // mm of filament, mm3
    std::vector<std::string> warnings;
};

enum class Bead : uint8_t { Outer, Inner, Solid, Sparse, Support, Skirt, Brim, Bridge };
struct Path {
    Bead bead = Bead::Outer;
    int layer = 0;
    bool closed = false;
    std::vector<V2> pts;
};

struct Sliced {
    std::string gcode;
    SliceStats stats;
    std::vector<Path> paths;  // on the bed
};

/// The part as it stands, z up, put down on the bed.
Sliced slice(const Body& b, const SliceOptions& o);

}  // namespace bro::cad
