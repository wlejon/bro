#include "pdf/write/content.h"

#include "pdf/write/doc.h"

#include <cmath>

namespace bro::pdf::write {

void putMatrix(std::string& out, const gfx::Matrix& m) {
    putNums(out, {m.a, m.b, m.c, m.d}, 6);
    putNums(out, {m.e, m.f}, 3);
}

bool putPath(std::string& out, const gfx::Path& p, const gfx::Matrix& m, int decimals) {
    using Verb = gfx::Path::Verb;
    if (p.empty() || !p.finite()) return false;
    const auto verbs = p.verbs();
    const auto pts = p.points();

    // Four corners, closed, along the axes.
    if (m.keepsRects() && (verbs.size() == 5 || verbs.size() == 6) && verbs[0] == Verb::Move &&
        verbs[1] == Verb::Line && verbs[2] == Verb::Line && verbs[3] == Verb::Line && verbs.back() == Verb::Close &&
        (verbs.size() == 5 || (verbs[4] == Verb::Line && pts[4] == pts[0]))) {
        const bool across = pts[0].y == pts[1].y && pts[1].x == pts[2].x && pts[2].y == pts[3].y && pts[3].x == pts[0].x;
        const bool down = pts[0].x == pts[1].x && pts[1].y == pts[2].y && pts[2].x == pts[3].x && pts[3].y == pts[0].y;
        if (across || down) {
            const gfx::Rect r = m.map(gfx::Rect{pts[0].x, pts[0].y, pts[2].x, pts[2].y}.sorted());
            putNums(out, {r.left, r.top, r.width(), r.height()}, decimals);
            out += "re\n";
            return true;
        }
    }

    const auto put = [&](gfx::Point q) { putNums(out, {q.x, q.y}, decimals); };
    size_t at = 0;
    gfx::Point last, start;
    for (Verb v : verbs) {
        switch (v) {
        case Verb::Move:
            last = start = m.map(pts[at++]);
            put(last);
            out += "m\n";
            break;
        case Verb::Line:
            last = m.map(pts[at++]);
            put(last);
            out += "l\n";
            break;
        case Verb::Quad: {
            const gfx::Point c = m.map(pts[at]), to = m.map(pts[at + 1]);
            at += 2;
            put(gfx::lerp(last, c, 2.0f / 3.0f));
            put(gfx::lerp(to, c, 2.0f / 3.0f));
            put(to);
            out += "c\n";
            last = to;
            break;
        }
        case Verb::Cubic: {
            const gfx::Point to = m.map(pts[at + 2]);
            put(m.map(pts[at]));
            put(m.map(pts[at + 1]));
            put(to);
            out += "c\n";
            at += 3;
            last = to;
            break;
        }
        case Verb::Close:
            out += "h\n";
            last = start;
            break;
        }
    }
    return true;
}

} // namespace bro::pdf::write
