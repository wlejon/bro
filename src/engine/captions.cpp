#include "engine/captions.h"

#include "engine/audio_emitter_manager.h"

#include <algorithm>
#include <cmath>

namespace bro::engine {

namespace {
float dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

void listener(const WorldAudio* world, float pos[3], float fwd[3], float up[3])
{
    pos[0] = pos[1] = pos[2] = 0.0f;
    fwd[0] = 0.0f; fwd[1] = 0.0f; fwd[2] = -1.0f;
    up[0] = 0.0f; up[1] = 1.0f; up[2] = 0.0f;
    if (world) world->listenerPose(pos, fwd, up);
}
} // namespace

HeardDirection directionFrom(const float lp[3], const float fwd[3], const float up[3], const float pos[3])
{
    const float rel[3] = {pos[0] - lp[0], pos[1] - lp[1], pos[2] - lp[2]};
    // right = fwd x up
    const float right[3] = {fwd[1] * up[2] - fwd[2] * up[1], fwd[2] * up[0] - fwd[0] * up[2],
                            fwd[0] * up[1] - fwd[1] * up[0]};
    HeardDirection d;
    const float x = dot3(rel, right), y = dot3(rel, up), z = dot3(rel, fwd);
    d.distance = std::sqrt(x * x + y * y + z * z);
    d.yaw = std::atan2(x, z);
    d.pitch = std::atan2(y, std::sqrt(x * x + z * z));
    return d;
}

uint64_t Captions::add(std::string text, std::string speaker, bool sound, const float* pos, double durationMs,
                       double now)
{
    Line l;
    l.id = nextId_++;
    if (!(durationMs > 0.0)) durationMs = std::min(8000.0, 1500.0 + 60.0 * static_cast<double>(text.size()));
    l.text = std::move(text);
    l.speaker = std::move(speaker);
    l.sound = sound;
    if (pos) {
        l.placed = true;
        for (int k = 0; k < 3; ++k) l.pos[k] = pos[k];
    }
    l.until = now + durationMs;
    lines_.push_back(std::move(l));
    // A screenful at most: the oldest go first.
    if (lines_.size() > 6) lines_.erase(lines_.begin());
    ++generation_;
    return lines_.back().id;
}

void Captions::remove(uint64_t id)
{
    const size_t before = lines_.size();
    std::erase_if(lines_, [&](const Line& l) { return l.id == id; });
    if (lines_.size() != before) ++generation_;
}

std::vector<Captions::Shown> Captions::lines(double now, const WorldAudio* world)
{
    const size_t before = lines_.size();
    std::erase_if(lines_, [&](const Line& l) { return l.until <= now; });
    if (lines_.size() != before) ++generation_;
    float lp[3], fwd[3], up[3];
    listener(world, lp, fwd, up);
    std::vector<Shown> out;
    for (const Line& l : lines_) {
        Shown s;
        s.line = &l;
        s.placed = l.placed;
        if (l.placed) s.dir = directionFrom(lp, fwd, up, l.pos);
        out.push_back(s);
    }
    return out;
}

std::vector<Captions::Indicator> Captions::indicators(double now, const WorldAudio* world) const
{
    float lp[3], fwd[3], up[3];
    listener(world, lp, fwd, up);
    std::vector<Indicator> out;
    auto merge = [&](Indicator ind) {
        for (Indicator& o : out) {
            float dy = std::fabs(o.dir.yaw - ind.dir.yaw);
            dy = std::min(dy, 6.2831853f - dy);
            if (dy < 0.349f) {   // 20 degrees
                if (ind.level > o.level) {
                    if (o.label.empty() || !ind.label.empty()) o.label = ind.label;
                    o.dir = ind.dir;
                    o.level = ind.level;
                }
                return;
            }
        }
        out.push_back(std::move(ind));
    };
    for (const Line& l : lines_) {
        if (!l.placed || l.until <= now) continue;
        Indicator ind;
        ind.dir = directionFrom(lp, fwd, up, l.pos);
        ind.level = 1.0f;
        ind.label = l.sound ? l.text : l.speaker;
        merge(std::move(ind));
    }
    if (world)
        for (const WorldAudio::HeardSound& h : world->heard()) {
            Indicator ind;
            ind.dir = directionFrom(lp, fwd, up, h.pos);
            ind.level = h.level;
            ind.label = h.material;
            merge(std::move(ind));
        }
    return out;
}

} // namespace bro::engine
