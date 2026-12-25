#pragma once

// SMIL's timing attributes as read (begin, end, dur, min, max, repeatCount,
// repeatDur, restart, fill) and the arithmetic on them. Times are in ms;
// infinity is "indefinite".

#include <string>
#include <string_view>
#include <vector>

namespace bro::dom {

/// One entry of a begin or end list.
struct SmilCondition {
    enum class Kind : unsigned char {
        Offset,       // from the container's start
        Event,        // `event` at `id` (the animation's target without one)
        SyncBegin,    // another animation's begin, or its end
        SyncEnd,
        Repeat,       // another's `count`th repeat
        Key,          // accessKey(k)
        Indefinite,   // beginElement(), endElement()
    };
    Kind kind = Kind::Indefinite;
    std::string id;
    std::string event;   // or the key
    int count = 0;
    double offset = 0;
};

struct SmilInterval {
    double begin = 0, end = 0;
};

struct SmilTiming {
    enum class Restart : unsigned char { Always, WhenNotActive, Never };
    std::vector<SmilCondition> begin, end;
    double dur = 0;             // of one iteration
    double min = 0, max = 0;    // infinity: no maximum
    double repeatCount = -1;    // negative: not given
    double repeatDur = -1;
    Restart restart = Restart::Always;
    bool freeze = false;
    bool hasEnd = false;

    /// How long the iterations go on: without `end`, min and max.
    double repeating() const;
    /// The end of an interval from `begin`, whose first end instance is `end`.
    double activeEnd(double begin, double end) const;
    /// Where an active time falls. `atEnd`: the last moment of what repeated,
    /// which is the end of an iteration rather than the start of another.
    void place(double activeTime, bool atEnd, double& iteration, double& progress) const;
};

std::vector<SmilCondition> parseSmilConditions(std::string_view list, bool emptyIsZero);

} // namespace bro::dom
