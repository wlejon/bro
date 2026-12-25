#include "gfx/font.h"

#include "gfx/cpu.h"
#include "gfx/woff.h"
#include "util/log.h"

#include <hb-ot.h>
#include <hb.h>

#include <array>
#include <list>

namespace bro::gfx {

// ---- Face ------------------------------------------------------------------------

static std::atomic<uint32_t> g_nextFace{1};

Face::Face() : id_(g_nextFace.fetch_add(1, std::memory_order_relaxed)) {}
Face::~Face() {
    if (hb_) hb_face_destroy(hb_);
}

hb_face_t* Face::harfbuzz() const {
    std::call_once(once_, [this] {
        hb_ = hb_face_create_for_tables(
            [](hb_face_t*, hb_tag_t tag, void* self) -> hb_blob_t* {
                auto* bytes = new std::vector<uint8_t>(static_cast<const Face*>(self)->table(tag));
                return hb_blob_create(reinterpret_cast<const char*>(bytes->data()), unsigned(bytes->size()),
                                      HB_MEMORY_MODE_READONLY, bytes,
                                      [](void* p) { delete static_cast<std::vector<uint8_t>*>(p); });
            },
            const_cast<Face*>(this), nullptr);
        hb_face_set_upem(hb_, unsigned(unitsPerEm_));
        colored_ = hb_ot_color_has_paint(hb_) || hb_ot_color_has_layers(hb_) || hb_ot_color_has_png(hb_);
    });
    return hb_;
}

bool Face::colored() const {
    harfbuzz();
    return colored_;
}

FaceRef loadFontFile(std::shared_ptr<const void> keep, const void* data, size_t size) {
    const std::span<const uint8_t> file(static_cast<const uint8_t*>(data), size);
    if (!isWoff(file)) return loadFace(std::move(keep), data, size);
    std::string error;
    auto font = std::make_shared<std::vector<uint8_t>>(unpackWoff(file, error));
    if (font->empty()) {
        LOG_WARN("A web font is damaged: %s", error.c_str());
        return nullptr;
    }
    const void* at = font->data();
    const size_t length = font->size();
    return loadFace(std::move(font), at, length);
}

// ---- Font ------------------------------------------------------------------------

namespace {

// How much wider than it is a bolder glyph's outline is drawn.
float boldness(float size) {
    const float t = std::clamp((size - 9) / (36 - 9), 0.0f, 1.0f);
    return size * (1 / 24.0f + t * (1 / 32.0f - 1 / 24.0f));
}

Path outlineAt(const Font& f, uint16_t glyph, float size, Hint hint) {
    Path p = f.face->outline(glyph, size, hint);
    return f.bold && !p.empty() ? bolder(p, size) : p;
}

Rect inkOf(const GlyphMask& m) {
    const int w = m.bounds.width(), h = m.bounds.height(), n = m.color ? 4 : 1;
    IRect r{w, h, 0, 0};
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (m.pixels[size_t((y * w + x) * n + n - 1)] == 0) continue;
            r = {std::min(r.left, x), std::min(r.top, y), std::max(r.right, x + 1), std::max(r.bottom, y + 1)};
        }
    }
    if (r.empty()) return {};
    return Rect::of({r.left + m.bounds.left, r.top + m.bounds.top, r.right + m.bounds.left, r.bottom + m.bounds.top});
}

} // namespace

Path bolder(const Path& p, float size) {
    // Each point moves out along the corner it makes, so a contour stays one
    // contour: stroked, it shows no line but its edge. A hole winds the other
    // way, and closes by as much.
    const Path from = simplified(p);
    const std::span<const Point> all = from.points();
    std::vector<std::span<const Point>> contours;
    size_t start = 0, at = 0;
    for (const Path::Verb v : from.verbs()) {
        if (v == Path::Verb::Move && at > start) contours.push_back(all.subspan(start, at - start)), start = at;
        at += v == Path::Verb::Close ? 0 : v == Path::Verb::Cubic ? 3 : v == Path::Verb::Quad ? 2 : 1;
    }
    if (at > start) contours.push_back(all.subspan(start, at - start));

    // Fonts have their outlines either way round.
    float area = 0;
    for (const auto& c : contours) {
        for (size_t k = 0; k < c.size(); ++k) area += cross(c[k] - c[0], c[(k + 1) % c.size()] - c[0]);
    }
    const float r = boldness(size) * 0.5f, out = area < 0 ? -r : r;

    std::vector<Point> moved, q;
    std::vector<size_t> which;   // of q's points, which each of the contour's is
    for (const auto& c : contours) {
        q.clear(), which.clear();
        const float same = size * 1e-5f;
        for (const Point& a : c) {
            if (q.empty() || (a - q.back()).length() > same) q.push_back(a);
            which.push_back(q.size() - 1);
        }
        if (q.size() > 1 && (q.back() - q.front()).length() <= same) {
            for (size_t& k : which) k = k == q.size() - 1 ? 0 : k;
            q.pop_back();
        }
        const size_t n = q.size();
        std::vector<Point> to = q;
        for (size_t k = 0; n > 2 && k < n; ++k) {
            const Point in = q[k] - q[(k + n - 1) % n], on = q[(k + 1) % n] - q[k];
            const float li = in.length(), lo = on.length();
            const Point u = in * (1 / li), v = on * (1 / lo);
            const float along = 1 + dot(u, v), turn = cross(u, v);
            const Point side{u.y + v.y, -u.x - v.x};   // to the left of the way
            if (along < 1.0f / 8) {   // nearly back the way it came: no longer a spike than Stroke's miter
                if (const float l = side.length(); l > 1e-6f) to[k] = q[k] + side * (out / l);
                continue;
            }
            float by = out / along;
            // An inner corner goes no further than its shorter side is long.
            const float reach = std::fabs(turn) * r, room = std::min(li, lo) * along;
            if ((turn > 0) != (out > 0) && reach > room) by *= room / reach;
            to[k] = q[k] + side * by;
        }
        for (const size_t k : which) moved.push_back(to[k]);
    }

    Path made;
    const Point* next = moved.data();
    for (const Path::Verb v : from.verbs()) {
        switch (v) {
            case Path::Verb::Move: made.moveTo(next[0]), next += 1; break;
            case Path::Verb::Line: made.lineTo(next[0]), next += 1; break;
            case Path::Verb::Quad: made.quadTo(next[0], next[1]), next += 2; break;
            case Path::Verb::Cubic: made.cubicTo(next[0], next[1], next[2]), next += 3; break;
            case Path::Verb::Close: made.close(); break;
        }
    }
    return made;
}

Path Font::outline(uint16_t g) const {
    if (!face) return {};
    Path p = outlineAt(*this, g, size, fitted());
    return scaleX == 1 && skewX == 0 ? p : p.transformed({scaleX, 0, skewX, 1, 0, 0});
}

Rect Font::inkBounds(uint16_t g) const {
    if (!face) return {};
    if (face->colored()) {
        const DisplayList::Glyph m = Strike::find(*this, {}, {})->glyph(g, {});
        if (m.mask && m.mask->color) return inkOf(*m.mask);
    }
    const Path p = outline(g);
    return p.empty() ? Rect{} : p.bounds();
}

// ---- Contrast --------------------------------------------------------------------

namespace {

// Coverage is mixed as if colours were light, which they are not, and thin
// strokes come out too faint or too heavy. For text of a given lightness the
// table gives the coverage that comes out right over the opposite background,
// with a little contrast added for dark text.
using Table = std::array<uint8_t, 256>;

float toLight(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float fromLight(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f; }

constexpr float kContrast = 0.5f;

// Which table a glyph goes through: one of eight, by how light the text is.
#ifdef __APPLE__
// What CoreGraphics has smoothed it has made heavier itself, and more so for
// dark text: that has eight tables of its own, without contrast.
constexpr unsigned kTables = 16;
bool smoothed(Hint hint) { return hint != Hint::None && systemSmoothsGlyphs(); }
#else
constexpr unsigned kTables = 8;
constexpr bool smoothed(Hint) { return false; }
#endif

const Table& contrastFor(unsigned table) {
    static const std::array<Table, kTables> tables = [] {
        std::array<Table, kTables> all;
        for (unsigned n = 0; n < kTables; ++n) {
            const unsigned k = n & 7;
            const float contrast = n < 8 ? kContrast : 0;
            const float src = float(k << 5 | k << 2 | k >> 1) / 255, dst = 1 - src;
            const float lightSrc = toLight(src), lightDst = toLight(dst);
            for (int i = 0; i < 256; ++i) {
                float a = float(i) / 255;
                a += (1 - a) * contrast * lightDst * a;
                if (std::fabs(src - dst) >= 1 / 256.0f) {
                    a = (fromLight(lightSrc * a + lightDst * (1 - a)) - dst) / (src - dst);
                }
                all[n][size_t(i)] = uint8_t(std::floor(255 * a + 0.5f));
            }
        }
        return all;
    }();
    return tables[table];
}

unsigned channel(float v) { return unsigned(std::clamp(v, 0.0f, 1.0f) * 255 + 0.5f); }

unsigned tableFor(unsigned r, unsigned g, unsigned b, bool smoothed) {
    auto coarse = [](unsigned v) { return v >> 5 << 5 | v >> 5 << 2 | v >> 6; };
    if (!smoothed) return (coarse(r) * 54 + coarse(g) * 183 + coarse(b) * 19) >> 13;
    // Smoothed text counts as half as light as it is.
    auto half = [&](unsigned v) { return coarse(coarse(v) / 2); };
    return 8 + ((half(r) * 54 + half(g) * 183 + half(b) * 19) >> 13);
}

} // namespace

// ---- Strike ----------------------------------------------------------------------

struct Strike::Key {
    Font font;
    float m[4];
    uint32_t ink;   // which contrast table, and for coloured fonts the colour
    Color color;
    // Stroked, in the target's pixels; 0 for filled glyphs.
    float strokeWidth = 0, miterLimit = 0;
    unsigned strokeEnds = 0;   // cap and join

    bool operator==(const Key& o) const {
        return font.face == o.font.face && font.size == o.font.size && font.scaleX == o.font.scaleX &&
               font.skewX == o.font.skewX && font.bold == o.font.bold && font.hint == o.font.hint && ink == o.ink &&
               strokeWidth == o.strokeWidth && miterLimit == o.miterLimit && strokeEnds == o.strokeEnds &&
               std::equal(m, m + 4, o.m);
    }
};

namespace {

struct KeyHash {
    size_t operator()(const Strike::Key& k) const {
        size_t h = k.font.face->id();
        auto mix = [&h](size_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); };
        const std::hash<float> f;
        mix(f(k.font.size)), mix(f(k.font.scaleX)), mix(f(k.font.skewX));
        mix(size_t(k.font.bold) * 4 + size_t(k.font.hint)), mix(k.ink);
        if (k.strokeWidth > 0) mix(f(k.strokeWidth)), mix(f(k.miterLimit)), mix(k.strokeEnds);
        for (float v : k.m) mix(f(v));
        return h;
    }
};

struct Strikes {
    static constexpr size_t kBytes = 32u << 20, kMost = 2048;
    std::mutex mutex;
    std::list<std::pair<Strike::Key, std::shared_ptr<Strike>>> recent;   // the latest first
    std::unordered_map<Strike::Key, decltype(recent)::iterator, KeyHash> at;
    int sinceSweep = 0;
};
Strikes& strikes() {
    static Strikes* s = new Strikes;   // outlives whatever draws at exit
    return *s;
}

} // namespace

std::shared_ptr<Strike> Strike::find(const Font& font, const Matrix& m, const Paint& paint) {
    Key key{font, {}, 0, paint.color};
    const float from[4] = {m.a, m.b, m.c, m.d};
    // Transforms that differ by less than shows share their masks.
    for (int k = 0; k < 4; ++k) key.m[k] = std::floor(from[k] * 1024 + 0.5f) / 1024;
    const Color c = paint.shader ? Color{0.5f, 0.5f, 0.5f, 1} : paint.color;
    const unsigned r = channel(c.r), g = channel(c.g), b = channel(c.b);
    key.ink = tableFor(r, g, b, smoothed(font.hint));
    if (font.face->colored()) key.ink |= 16 | (r << 24 | g << 16 | b << 8);

    if (paint.stroke) {
        key.ink = 0;   // (plain coverage: a stroke is no thin letter)
        key.strokeWidth = std::floor(paint.stroke->width * m.maxScale() * 1024 + 0.5f) / 1024;
        key.miterLimit = paint.stroke->miterLimit;
        key.strokeEnds = unsigned(paint.stroke->cap) * 4 + unsigned(paint.stroke->join);
    }

    Strikes& s = strikes();
    std::lock_guard lock(s.mutex);
    if (auto it = s.at.find(key); it != s.at.end()) {
        s.recent.splice(s.recent.begin(), s.recent, it->second);
        return it->second->second;
    }
    s.recent.emplace_front(key, std::make_shared<Strike>(key));
    s.at.emplace(key, s.recent.begin());
    if (++s.sinceSweep >= 32 || s.recent.size() > Strikes::kMost) {
        s.sinceSweep = 0;
        size_t bytes = 0, count = 0;
        for (auto it = s.recent.begin(); it != s.recent.end();) {
            bytes += it->second->bytes();
            if (++count > 1 && (bytes > Strikes::kBytes || count > Strikes::kMost)) {
                s.at.erase(it->first);
                it = s.recent.erase(it);
            } else {
                ++it;
            }
        }
    }
    return s.recent.front().second;
}

Strike::Strike(const Key& key) : key_(std::make_unique<Key>(key)) {
    const Font& f = key.font;
    const Matrix all = Matrix{key.m[0], key.m[1], key.m[2], key.m[3], 0, 0} * Matrix{f.scaleX, 0, f.skewX, 1, 0, 0};
    // The system draws upright glyphs best, so it is asked for as tall a letter
    // as this comes to, and left the widening, the slant and the turn.
    const float along = std::hypot(all.a, all.b), area = std::fabs(all.a * all.d - all.b * all.c);
    const float tall = along > 0 ? area / along : 0;
    size_ = f.size * tall;
    if (tall > 0) rest_ = {all.a / tall, all.b / tall, all.c / tall, all.d / tall, 0, 0};
    if (f.hint == Hint::None) stepY_ = true;
    else if (key.m[1] != 0) stepY_ = true, stepX_ = key.m[0] != 0;
}
Strike::~Strike() = default;

DisplayList::Glyph Strike::glyph(uint16_t g, Point at) {
    const auto place = [](float v, bool steps, int& whole) {
        whole = int(std::floor(v + (steps ? 0.125f : 0.5f)));
        return steps ? std::min(3u, unsigned((v + 0.125f - float(whole)) * 4)) : 0u;
    };
    DisplayList::Glyph out;
    const unsigned fx = place(at.x, stepX_, out.x), fy = place(at.y, stepY_, out.y);
    std::lock_guard lock(mutex_);
    auto [it, fresh] = masks_.try_emplace(uint32_t(g) | fx << 16 | fy << 18);
    if (fresh) {
        it->second = make(g, {float(fx) / 4, float(fy) / 4});
        bytes_.fetch_add(64 + (it->second ? it->second->pixels.size() + sizeof(GlyphMask) : 0), std::memory_order_relaxed);
    }
    out.mask = it->second.get();
    return out;
}

std::unique_ptr<GlyphMask> Strike::make(uint16_t g, Point origin) const {
    const Font& f = key_->font;
    if (!(size_ > 0) || !std::isfinite(size_)) return nullptr;
    auto out = std::make_unique<GlyphMask>();
    if (key_->strokeWidth > 0) {
        const bool upright = (rest_.b == 0 && rest_.c == 0) || (rest_.a == 0 && rest_.d == 0);
        Matrix m = rest_;
        m.e = origin.x, m.f = origin.y;
        Stroke stroke;
        stroke.width = key_->strokeWidth;
        stroke.miterLimit = key_->miterLimit;
        stroke.cap = Stroke::Cap(key_->strokeEnds / 4);
        stroke.join = Stroke::Join(key_->strokeEnds % 4);
        const Path p = strokeOutline(outlineAt(f, g, size_, upright ? f.hint : Hint::None).transformed(m), stroke);
        if (p.empty()) return nullptr;
        const IRect b = p.controlBounds().roundOut();
        if (b.empty() || b.width() > 4096 || b.height() > 4096) return nullptr;
        out->bounds = b;
        out->pixels.assign(size_t(b.width()) * size_t(b.height()), 0);
        Coverage::fill(p, {}, b).writeTo(out->pixels.data(), size_t(b.width()), b);
        return out;
    }
    if (f.face->colored() && !f.face->drawsColor(g)) {
        DisplayList list;
        // Large enough for any glyph, then cut to what was drawn.
        const int reach = int(std::ceil(f.size * std::max(rest_.maxScale(), 1.0f) * size_ / f.size * 2)) + 2;
        Canvas canvas(list, 2 * reach, 2 * reach);
        canvas.translate(float(reach) + origin.x, float(reach) + origin.y);
        canvas.concat(rest_);
        Font sized = f;
        sized.size = size_, sized.scaleX = 1, sized.skewX = 0;
        if (drawColorGlyph(canvas, sized, g, {key_->color.r, key_->color.g, key_->color.b, 1})) {
            canvas.restoreToCount(1);
            IRect ink;
            for (const Op& op : list.ops) ink = ink.join(op.bounds);
            if (ink.empty()) return nullptr;
            out->color = true;
            out->bounds = {ink.left - reach, ink.top - reach, ink.right - reach, ink.bottom - reach};
            out->pixels.resize(size_t(ink.width()) * size_t(ink.height()) * 4);
            draw(list, {out->pixels.data(), size_t(ink.width()) * 4, ink});
            return out;
        }
    }
    if (!(f.bold && !f.face->drawsColor(g) ? f.face->widerMask(g, size_, boldness(size_), rest_, origin, f.hint, *out)
                                           : f.face->mask(g, size_, rest_, origin, f.hint, *out))) {
        const bool upright = (rest_.b == 0 && rest_.c == 0) || (rest_.a == 0 && rest_.d == 0);
        const Path p = outlineAt(f, g, size_, upright ? f.hint : Hint::None);
        if (p.empty()) return nullptr;
        Matrix m = rest_;
        m.e = origin.x, m.f = origin.y;
        const IRect b = m.map(p.controlBounds()).roundOut();
        if (b.empty() || b.width() > 4096 || b.height() > 4096) return nullptr;
        out->color = false;
        out->bounds = b;
        out->pixels.assign(size_t(b.width()) * size_t(b.height()), 0);
        Coverage::fill(p, m, b).writeTo(out->pixels.data(), size_t(b.width()), b);
    }
    if (out->bounds.empty()) return nullptr;
    if (!out->color) {
        const Table& table = contrastFor(key_->ink & 15);
        for (uint8_t& v : out->pixels) v = table[v];
    }
    return out;
}

// ---- Drawing ---------------------------------------------------------------------

namespace {

// Whether stroked glyphs can be drawn one by one from masks as filled ones
// are: neighbours' strokes overlap, which shows unless they are opaque, and a
// stroke scaled unevenly is not one of an even width.
bool strokesAsMasks(const Font& font, const Matrix& m, const Paint& paint) {
    const Stroke& s = *paint.stroke;
    const float along = std::hypot(m.a, m.b), across = std::hypot(m.c, m.d);
    return s.width > 0 && s.width * along <= 64 && s.dash.empty() && !paint.shader && paint.color.a >= 1 &&
           paint.blend == Blend::SrcOver && !font.face->colored() && std::fabs(along - across) <= along * 1e-4f &&
           std::fabs(m.a * m.c + m.b * m.d) <= along * along * 1e-4f;
}

} // namespace

void drawGlyphs(Canvas& canvas, const Font& font, std::span<const uint16_t> glyphs, std::span<const Point> at,
                const Paint& paint) {
    if (!font.face || !(font.size > 0) || glyphs.empty()) return;
    const Matrix m = canvas.toPixels();
    // Beyond this a mask is mostly solid, and costs more than its outline.
    const bool masks = !m.perspective() && (!paint.stroke || strokesAsMasks(font, m, paint)) && paint.blur <= 0 &&
                       font.size * std::max(1.0f, std::fabs(font.scaleX)) * m.maxScale() <= Font::kLargestMask;
    if (masks) {
        if (m.determinant() == 0) return;
        auto strike = Strike::find(font, m, paint);
        std::vector<DisplayList::Glyph> list;
        list.reserve(glyphs.size());
        for (size_t k = 0; k < glyphs.size(); ++k) {
            const Point p = m.map(at[k]);
            if (!(std::fabs(p.x) < 1e6f && std::fabs(p.y) < 1e6f)) continue;
            if (const DisplayList::Glyph g = strike->glyph(glyphs[k], p); g.mask) list.push_back(g);
        }
        canvas.drawGlyphs(list, std::move(strike), paint);
        return;
    }
    Path all;
    Font plain = font;
    plain.hint = Hint::None;   // (fitted to the pixels of one size, it would show at another)
    for (size_t k = 0; k < glyphs.size(); ++k) {
        if (font.face->colored()) {
            const int count = canvas.save();
            canvas.translate(at[k].x, at[k].y);
            const bool drawn = drawColorGlyph(canvas, font, glyphs[k], paint.color);
            canvas.restoreToCount(count);
            if (drawn) continue;
        }
        all.addPath(plain.outline(glyphs[k]), Matrix::translate(at[k].x, at[k].y));
    }
    if (!all.empty()) canvas.drawPath(all, paint);
}

} // namespace bro::gfx
