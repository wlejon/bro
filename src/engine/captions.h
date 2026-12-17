#pragma once

// Captions and sound indicators, for a viewer who can't hear the app (or
// can't hear it well). An app captions what it plays (bro.audio.caption):
// speech with its speaker, or a sound described ("door slams"), placed in
// the world or not. The engine keeps them for their time and the viewer's
// captions overlay (system/captions.html, the captions.* settings) shows
// them, with the direction of each placed one, and marks at the screen's
// edge toward the loudest world sounds (WorldAudio::heard).

#include <cstdint>
#include <string>
#include <vector>

namespace bro::engine {

class WorldAudio;

// Where a point lies from the listener: `yaw` radians from straight ahead
// (positive to the right), `pitch` above the horizon, `distance` metres.
struct HeardDirection {
    float yaw = 0.0f;
    float pitch = 0.0f;
    float distance = 0.0f;
};
HeardDirection directionFrom(const float listenerPos[3], const float fwd[3], const float up[3], const float pos[3]);

class Captions {
public:
    struct Line {
        uint64_t id = 0;
        std::string text;
        std::string speaker;   // speech: who says it
        bool sound = false;    // a sound described, not speech
        bool placed = false;
        float pos[3] = {0, 0, 0};
        double until = 0.0;    // engine clock ms
    };
    struct Shown {
        const Line* line = nullptr;
        bool placed = false;
        HeardDirection dir;
    };
    struct Indicator {
        HeardDirection dir;
        float level = 0.0f;    // 0 - 1
        std::string label;     // a sound caption's text, or the material
    };

    // A line shown from `now` for `durationMs` (by default long enough to
    // read: 1.5 s plus 60 ms a character, at most 8 s). Returns its id.
    uint64_t add(std::string text, std::string speaker, bool sound, const float* pos, double durationMs, double now);
    // A line taken down early (speech cut off).
    void remove(uint64_t id);
    void clear() { lines_.clear(); }

    // What shows at `now`: the lines in order (oldest first; past ones
    // dropped), and the indicators: every placed sound line, then the
    // loudest world sounds, merged where they lie within 20 degrees.
    std::vector<Shown> lines(double now, const WorldAudio* world);
    std::vector<Indicator> indicators(double now, const WorldAudio* world) const;
    // Changes whenever a line comes or goes.
    uint64_t generation() const { return generation_; }

private:
    std::vector<Line> lines_;
    uint64_t nextId_ = 1;
    uint64_t generation_ = 0;
};

} // namespace bro::engine
