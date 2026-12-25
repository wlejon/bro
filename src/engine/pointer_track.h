#pragma once
// Where one pointer has lately been and when, and where it is about to be:
// PointerEvent.getPredictedEvents().

#include "dom/event.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace bro::engine {

class PointerTrack {
public:
    // One report at `ms`, on a clock of the device's own. One from before the
    // last, or long after it (another clock, a pointer that rested), begins
    // the track anew.
    void add(double ms, double x, double y) {
        if (count_ > 0 && (ms < last().ms || ms - last().ms > kWindowMs)) count_ = 0;
        points_[next_] = {ms, x, y};
        next_ = (next_ + 1) % points_.size();
        count_ = std::min(count_ + 1, points_.size());
    }
    void clear() { count_ = 0; }

    // Up to 16 ms on from the last report, soonest first, at the pace the
    // reports came in: each point is `last` moved on. The motion is the
    // straight line that fits the last 48 ms best, so one jittering report
    // does not throw it. Empty for a pointer that rests, or that has not been
    // followed for long enough.
    std::vector<dom::PointerPoint> predict(const dom::PointerPoint& last) const {
        std::vector<dom::PointerPoint> ahead;
        if (count_ < 3) return ahead;
        const Point& end = this->last();
        double n = 0, st = 0, sx = 0, sy = 0, stt = 0, stx = 0, sty = 0, span = 0;
        for (std::size_t i = 0; i < count_; ++i) {
            const Point& p = points_[(next_ + points_.size() - 1 - i) % points_.size()];
            const double t = p.ms - end.ms, x = p.x - end.x, y = p.y - end.y;
            if (-t > kWindowMs) break;
            span = -t;
            n += 1;
            st += t;
            sx += x;
            sy += y;
            stt += t * t;
            stx += t * x;
            sty += t * y;
        }
        const double det = n * stt - st * st;
        if (n < 3 || span < 8.0 || det <= 0.0) return ahead;
        const double vx = (n * stx - st * sx) / det, vy = (n * sty - st * sy) / det;  // px per ms
        if (std::hypot(vx, vy) < 0.01) return ahead;
        const double step = std::clamp(span / (n - 1), 4.0, kAheadMs);
        for (double t = step; t <= kAheadMs + 1e-6; t += step) {
            dom::PointerPoint p = last;
            p.clientX += vx * t;
            p.clientY += vy * t;
            ahead.push_back(p);
        }
        return ahead;
    }

private:
    struct Point { double ms = 0, x = 0, y = 0; };
    static constexpr double kWindowMs = 48.0;
    static constexpr double kAheadMs = 16.0;

    const Point& last() const { return points_[(next_ + points_.size() - 1) % points_.size()]; }

    std::array<Point, 128> points_{};
    std::size_t next_ = 0, count_ = 0;
};

}  // namespace bro::engine
