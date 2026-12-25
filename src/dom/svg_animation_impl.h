#pragma once

// Internal to svg_animation*.cpp: one animation element as read, and where it is.

#include "dom/css_easing.h"
#include "dom/svg_animation.h"

#include "gfx/path.h"

#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace bro::dom {

enum class SmilCalc : unsigned char { Discrete, Linear, Paced, Spline };

/// The stretch between two of `n` values a progress falls in.
struct SmilPlace {
    size_t index = 0;
    double t = 0;
};
SmilPlace locateSmil(size_t n, const std::vector<double>& times, const std::vector<TimingFunction>& splines,
                     bool discrete, double progress);

struct SvgAnimations::Animation {
    Element* element = nullptr;
    uint32_t nodeId = 0;
    Tag tag = Tag::Animate;

    // ---- As read ---------------------------------------------------------
    uint64_t version = 0;     // 0: not read yet
    uint64_t readAt = 0;      // the paint epoch it was read in
    std::string name;         // attributeName, lower case
    std::string transformType;
    SmilTiming timing;
    SmilCalc calc = SmilCalc::Linear;
    bool additive = false;
    bool accumulate = false;
    bool toOnly = false;      // from what is there to `to`
    bool byOnly = false;
    bool valid = false;       // it has values its timing can place
    std::vector<std::string> raw;   // the values, or from and to
    std::string rawBy;              // from-by: `to` is from + by
    std::vector<double> keyTimes, keyPoints;
    std::vector<TimingFunction> splines;

    // The values under one font size and colour (em units, currentColor).
    bool haveValues = false;
    std::string valuesFont, valuesColor;
    std::vector<SmilValue> values;
    std::vector<double> paced;      // paced animation's key times
    bool steps = false;             // some neighbours have no between
    std::vector<std::vector<double>> transforms;

    // <animateMotion>'s path.
    std::string motionKey;
    std::unique_ptr<gfx::PathMeasure> path;
    gfx::Point pathStart;
    std::vector<double> vertices;   // each one's fraction of the length
    enum class Rotate : unsigned char { Fixed, Auto, AutoReverse } rotate = Rotate::Fixed;
    double angle = 0;               // degrees

    // ---- Where it is ------------------------------------------------------
    std::vector<double> beginTimes, endTimes;    // from events and calls
    std::vector<double> pendingBegins, pendingEnds;   // their offsets, until the next sample
    std::vector<SmilInterval> past;
    SmilInterval current;
    bool hasCurrent = false;
    bool begun = false;
    int lastIteration = 0;
    std::string timingText;         // the timing attributes the intervals are from
    // The clock was set, or the timing: the next sample fires no events for
    // what lies between, only those for having begun or ended since.
    bool quiet = false;
    bool wasActive = false;
    double wasBegin = 0;

    /// Before such a change.
    void hold() {
        if (quiet) return;
        quiet = true;
        wasActive = hasCurrent && begun;
        wasBegin = current.begin;
    }

    /// Nothing of it moves while it is active.
    bool constant() const {
        return tag == Tag::Set || std::isinf(timing.dur) || (tag != Tag::Motion && raw.size() < 2 && !toOnly && !byOnly);
    }
};

} // namespace bro::dom
