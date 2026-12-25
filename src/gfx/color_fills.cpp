#include "gfx/color_fills.h"

#include <map>

namespace bro::gfx {

Color inFormat(const Color& c, PixelFormat to, Space from) {
    const Conversion change{{from, true}, to};
    if (!change.needed()) return c;
    float v[3] = {c.r, c.g, c.b};
    change.straight(v);
    return {v[0], v[1], v[2], c.a};
}

ShaderRef inFormat(const ShaderRef& shader, PixelFormat to) {
    if (!shader || shader->stops.empty() || !Conversion{{Space::Srgb, true}, to}.needed()) return shader;
    auto out = std::make_shared<Shader>(*shader);
    for (GradientStop& s : out->stops) s.color = inFormat(s.color, to);
    return out;
}

namespace {

using Done = std::map<const Filter*, FilterRef>;   // one may be read more than once

FilterRef turned(const FilterRef& f, PixelFormat to, Done& done) {
    if (!f) return f;
    if (const auto it = done.find(f.get()); it != done.end()) return it->second;
    auto out = std::make_shared<Filter>(*f);
    for (FilterRef& in : out->in) in = turned(in, to, done);
    out->color = f->linear && isLinear(to.space) ? inFormat(f->color, to, Space::SrgbLinear)
                 : f->linear                     ? f->color
                                                 : inFormat(f->color, to);
    out->shader = inFormat(f->shader, to);
    if (isLinear(to.space) && (f->kind == Filter::Kind::ToLinear || f->kind == Filter::Kind::ToSrgb)) {
        out->kind = Filter::Kind::Offset;   // by nothing
        out->p = {};
    }
    FilterRef made = std::move(out);
    done[f.get()] = made;
    return made;
}

} // namespace

FilterRef inFormat(const FilterRef& filter, PixelFormat to) {
    if (!filter || !Conversion{{Space::Srgb, true}, to}.needed()) return filter;
    Done done;
    return turned(filter, to, done);
}

} // namespace bro::gfx
