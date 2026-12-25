// Bodymovin's JSON into a model. What is read but cannot be drawn is noted in
// Animation::unsupported.

#include "lottie/model.h"
#include "util/json_in.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <unordered_map>

namespace bro::lottie {

namespace {

using J = util::JsonValue;

float number(const J& j, float otherwise = 0) {
    if (j.isNumber()) return std::isfinite(j.number) ? static_cast<float>(j.number) : otherwise;
    if (j.type == J::Type::Bool) return j.boolean ? 1.0f : 0.0f;
    if (j.isArray() && !j.array.empty()) return number(j.array[0], otherwise);
    return otherwise;
}
int whole(const J& j, int otherwise = 0) {
    return static_cast<int>(std::clamp(number(j, static_cast<float>(otherwise)), -1.0e6f, 1.0e6f));
}
std::vector<float> numbers(const J& j) {
    std::vector<float> out;
    if (j.isArray()) {
        out.reserve(j.array.size());
        for (const J& e : j.array) out.push_back(number(e));
    } else if (j.isNumber()) {
        out.push_back(number(j));
    }
    return out;
}
bool truthy(const J& j) { return j.type == J::Type::Bool ? j.boolean : j.isNumber() && j.number != 0; }

Color hexColour(const std::string& s) {
    uint32_t v = 0;
    size_t digits = 0;
    for (const char ch : s) {
        const int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
        if (d < 0) continue;
        v = v << 4 | static_cast<uint32_t>(d);
        ++digits;
    }
    if (digits == 3) v = (v >> 8 & 15) * 0x110000 + (v >> 4 & 15) * 0x1100 + (v & 15) * 0x11;
    return Color::rgba8(static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v));
}

gfx::Blend blendOf(int bm) {
    using B = gfx::Blend;
    static constexpr B kModes[] = {B::SrcOver, B::Multiply, B::Screen, B::Overlay, B::Darken, B::Lighten, B::ColorDodge, B::ColorBurn,
                                   B::HardLight, B::SoftLight, B::Difference, B::Exclusion, B::Hue, B::Saturation, B::Color,
                                   B::Luminosity, B::Plus};
    return bm >= 0 && bm < static_cast<int>(std::size(kModes)) ? kModes[bm] : B::SrcOver;
}

/// The points of the curve from `a` to `b`, evenly spaced.
Track::Way wayBetween(Point a, Point leave, Point arrive, Point b) {
    constexpr int kFine = 128, kKept = 48;
    const Point c1 = a + leave, c2 = b + arrive;
    std::vector<Point> fine{a};
    std::vector<float> length{0};
    for (int i = 1; i <= kFine; ++i) {
        const float t = static_cast<float>(i) / kFine, u = 1 - t;
        fine.push_back(a * (u * u * u) + c1 * (3 * u * u * t) + c2 * (3 * u * t * t) + b * (t * t * t));
        length.push_back(length.back() + (fine[fine.size() - 1] - fine[fine.size() - 2]).length());
    }
    Track::Way w;
    size_t k = 1;
    for (int i = 0; i <= kKept; ++i) {
        const float want = length.back() * static_cast<float>(i) / kKept;
        while (k < fine.size() - 1 && length[k] < want) ++k;
        const float step = length[k] - length[k - 1];
        w.points.push_back(gfx::lerp(fine[k - 1], fine[k], step > 0 ? std::clamp((want - length[k - 1]) / step, 0.0f, 1.0f) : 0));
    }
    w.points.back() = b;
    return w;
}

class Reader {
public:
    Reader(Animation& a, const J& root, const Outside& outside) : a_(a), root_(root), outside_(outside) {}

    void read() {
        a_.name = root_.get("nm").string;
        a_.version = root_.get("v").string;
        a_.width = std::max(0.0f, number(root_.get("w")));
        a_.height = std::max(0.0f, number(root_.get("h")));
        a_.rate = number(root_.get("fr"), 60);
        if (!(a_.rate > 0)) a_.rate = 60;
        a_.in = number(root_.get("ip"));
        a_.out = number(root_.get("op"));
        for (const J& m : root_.get("markers").array) a_.markers.push_back({m.get("cm").string, number(m.get("tm")), number(m.get("dr"))});
        for (const J& f : root_.get("fonts").get("list").array) font(f);
        for (const J& c : root_.get("chars").array) character(c);
        a_.comps.emplace_back();
        for (const J& asset : root_.get("assets").array) {
            const std::string& id = asset.get("id").string;
            if (asset.get("layers").isArray()) {
                compAt_.emplace(id, static_cast<int>(a_.comps.size()));
                a_.comps.emplace_back().id = id;
            } else if (asset.get("p").isString() && (asset.find("w") || asset.find("h"))) {
                Picture p;
                p.id = id;
                p.width = number(asset.get("w"));
                p.height = number(asset.get("h"));
                const std::string& file = asset.get("p").string;
                if (outside_.picture) p.image = outside_.picture(file.starts_with("data:") ? file : asset.get("u").string + file);
                if (!p.image) note("the image '" + (file.starts_with("data:") ? id : file) + "' could not be read");
                imageAt_.emplace(id, static_cast<int>(a_.images.size()));
                a_.images.push_back(std::move(p));
            }
        }
        a_.comps[0].layers = layers(root_.get("layers"));
        size_t at = 1;
        for (const J& asset : root_.get("assets").array)
            if (asset.get("layers").isArray()) a_.comps[at++].layers = layers(asset.get("layers"));
        if (root_.get("audio").isArray()) note("sound");
    }

private:
    Animation& a_;
    const J& root_;
    const Outside& outside_;
    std::unordered_map<std::string, int> compAt_, imageAt_;

    void note(const std::string& what) {
        auto& u = a_.unsupported;
        if (std::find(u.begin(), u.end(), what) == u.end()) u.push_back(what);
    }

    /// A property, through the slot it names if it does.
    const J& property(const J& p) {
        if (const J& sid = p.get("sid"); sid.isString())
            if (const J& slot = root_.get("slots").get(sid.string).get("p"); slot.isObject()) return slot;
        return p;
    }

    void ease(const J& key, int most, std::vector<Ease>& out, int& dims) {
        const auto& ox = key.get("o").get("x");
        const auto& oy = key.get("o").get("y");
        const auto& ix = key.get("i").get("x");
        const auto& iy = key.get("i").get("y");
        const auto nth = [](const J& j, size_t n, float otherwise) {
            if (!j.isArray()) return number(j, otherwise);
            return j.array.empty() ? otherwise : number(j.array[std::min(n, j.array.size() - 1)], otherwise);
        };
        dims = std::clamp(static_cast<int>(std::max(ox.array.size(), ix.array.size())), 1, std::max(1, most));
        for (int n = 0; n < dims; ++n) {
            const auto k = static_cast<size_t>(n);
            out.push_back({std::clamp(nth(ox, k, 0), 0.0f, 1.0f), nth(oy, k, 0), std::clamp(nth(ix, k, 1), 0.0f, 1.0f), nth(iy, k, 1)});
        }
    }

    /// `dims` 0: as many as the file has.
    Track track(const J& given, int dims) {
        Track t;
        const J& p = property(given);
        if (p.get("x").isString()) note("expressions: what they work out is as the keyframes have it");
        const J& k = p.isObject() ? p.get("k") : p;
        const auto fit = [&](std::vector<float> v) {
            if (!dims) dims = static_cast<int>(v.size());
            const float last = v.empty() ? 0 : v.back();
            v.resize(static_cast<size_t>(dims), last);
            return v;
        };
        const auto put = [](std::vector<float>& to, const std::vector<float>& v) { to.insert(to.end(), v.begin(), v.end()); };
        if (!k.isArray() || k.array.empty() || !k.array[0].isObject()) {
            std::vector<float> v = numbers(k);
            if (v.empty()) return t;
            t.from = fit(std::move(v));
            t.dims = dims;
            return t;
        }
        const size_t n = k.array.size();
        std::vector<std::vector<Ease>> eases(n);
        std::vector<float> before;
        for (size_t i = 0; i < n; ++i) {
            const J& key = k.array[i];
            std::vector<float> s = numbers(key.get("s"));
            if (s.empty()) s = before;            // an old file's last key has its time alone
            if (s.empty()) s.push_back(0);
            s = fit(std::move(s));
            std::vector<float> e = numbers(key.get("e"));
            if (e.empty() && i + 1 < n) e = numbers(k.array[i + 1].get("s"));
            e = e.empty() ? s : fit(std::move(e));
            const bool hold = truthy(key.get("h"));
            t.keys.push_back({number(key.get("t")), hold});
            put(t.from, s);
            put(t.to, e);
            int d = 1;
            ease(key, dims, eases[i], d);
            t.easeDims = std::max(t.easeDims, d);
            const std::vector<float> leave = numbers(key.get("to")), arrive = numbers(key.get("ti"));
            const auto turned = [](const std::vector<float>& v) { return v.size() >= 2 && (v[0] != 0 || v[1] != 0); };
            if (!hold && dims == 2 && (turned(leave) || turned(arrive))) {
                t.ways.resize(n);
                const auto pt = [](const std::vector<float>& v) { return v.size() >= 2 ? Point{v[0], v[1]} : Point{}; };
                t.ways[i] = wayBetween({s[0], s[1]}, pt(leave), pt(arrive), {e[0], e[1]});
            }
            before = std::move(e);
        }
        for (const auto& e : eases)
            for (int d = 0; d < t.easeDims; ++d) t.ease.push_back(e[std::min(static_cast<size_t>(d), e.size() - 1)]);
        t.dims = dims;
        sorted(t.keys);
        return t;
    }

    /// Times that go back (a damaged file's) are held to the one before.
    static void sorted(std::vector<KeyTime>& keys) {
        for (size_t i = 1; i < keys.size(); ++i) keys[i].t = std::max(keys[i].t, keys[i - 1].t);
    }

    Track colour(const J& p) {
        Track t = track(p, 3);
        fromBytes(t.from);
        fromBytes(t.to);
        return t;
    }
    /// The files of Bodymovin before 4.1.9 have colours of 0 to 255.
    static void fromBytes(std::vector<float>& v) {
        if (std::any_of(v.begin(), v.end(), [](float f) { return f > 1.01f; }))
            for (float& f : v) f /= 255;
    }

    static Curve curve(const J& given, bool closedOtherwise) {
        const J& j = given.isArray() && !given.array.empty() ? given.array[0] : given;
        Curve c;
        const auto& v = j.get("v").array;
        const auto& in = j.get("i").array;
        const auto& out = j.get("o").array;
        c.closed = j.find("c") ? truthy(j.get("c")) : closedOtherwise;
        const auto pt = [](const std::vector<J>& a, size_t i) {
            return i < a.size() && a[i].array.size() >= 2 ? Point{number(a[i].array[0]), number(a[i].array[1])} : Point{};
        };
        if (v.empty()) return c;
        c.pts.push_back(pt(v, 0));
        const size_t n = v.size(), sides = c.closed ? n : n - 1;
        for (size_t i = 0; i < sides; ++i) {
            const size_t next = (i + 1) % n;
            const Point a = pt(v, i), b = pt(v, next);
            c.pts.push_back(a + pt(out, i));
            c.pts.push_back(b + pt(in, next));
            c.pts.push_back(b);
        }
        return c;
    }

    PathTrack pathTrack(const J& given, bool closedOtherwise = true) {
        PathTrack t;
        const J& p = property(given);
        if (p.get("x").isString()) note("expressions: what they work out is as the keyframes have it");
        const J& k = p.get("k");
        if (!k.isArray() || k.array.empty() || !k.array[0].find("t")) {
            if (k.isObject() || (k.isArray() && !k.array.empty())) t.from.push_back(curve(k, closedOtherwise));
            return t;
        }
        const size_t n = k.array.size();
        for (size_t i = 0; i < n; ++i) {
            const J& key = k.array[i];
            Curve s = key.find("s") ? curve(key.get("s"), closedOtherwise) : i ? t.to.back() : Curve{};
            Curve e = key.find("e") ? curve(key.get("e"), closedOtherwise)
                      : i + 1 < n && k.array[i + 1].find("s") ? curve(k.array[i + 1].get("s"), closedOtherwise) : s;
            t.keys.push_back({number(key.get("t")), truthy(key.get("h"))});
            t.from.push_back(std::move(s));
            t.to.push_back(std::move(e));
            int d = 1;
            ease(key, 1, t.ease, d);
        }
        sorted(t.keys);
        return t;
    }

    Transform transform(const J& j) {
        Transform t;
        t.anchor = track(j.get("a"), 2);
        const J& p = j.get("p");
        if (truthy(p.get("s")) || (p.find("x") && p.get("x").isObject())) {
            t.split = true;
            t.x = track(p.get("x"), 1);
            t.y = track(p.get("y"), 1);
        } else {
            t.position = track(p, 2);
        }
        t.scale = track(j.get("s"), 2);
        t.rotation = track(j.find("rz") ? j.get("rz") : j.get("r"), 1);
        t.opacity = track(j.get("o"), 1);
        t.skew = track(j.get("sk"), 1);
        t.skewAxis = track(j.get("sa"), 1);
        return t;
    }

    void paint(const J& j, Item& it, bool stroked) {
        it.b = track(j.get("o"), 1);
        it.blend = blendOf(whole(j.get("bm")));
        it.rule = whole(j.get("r"), 1) == 2 ? gfx::FillRule::EvenOdd : gfx::FillRule::NonZero;
        if (!stroked) return;
        using S = gfx::Stroke;
        it.c = track(j.get("w"), 1);
        const int cap = whole(j.get("lc"), 1), join = whole(j.get("lj"), 1);
        it.stroke.cap = cap == 2 ? S::Cap::Round : cap == 3 ? S::Cap::Square : S::Cap::Butt;
        it.stroke.join = join == 2 ? S::Join::Round : join == 3 ? S::Join::Bevel : S::Join::Miter;
        it.stroke.miterLimit = std::max(1.0f, number(j.get("ml"), 4));
        for (const J& d : j.get("d").array) {
            if (d.get("n").string == "o") it.dashOffset = track(d.get("v"), 1);
            else it.dashes.push_back(track(d.get("v"), 1));
        }
        if (it.dashes.size() % 2)
            for (size_t i = 0, n = it.dashes.size(); i < n; ++i) it.dashes.push_back(Track(it.dashes[i]));
    }
    void gradient(const J& j, Item& it) {
        it.radial = whole(j.get("t"), 1) == 2;
        it.d = track(j.get("s"), 2);
        it.e = track(j.get("e"), 2);
        it.f = track(j.get("h"), 1);
        it.g = track(j.get("a"), 1);
        it.colours = std::max(0, whole(j.get("g").get("p")));
        it.stops = track(j.get("g").get("k"), 0);
        const auto k = static_cast<size_t>(it.colours) * 4;
        if (it.stops.dims < static_cast<int>(k)) it.colours = it.stops.dims / 4;
    }

    std::vector<Item> items(const J& list) {
        std::vector<Item> out;
        for (const J& j : list.array) {
            const std::string& ty = j.get("ty").string;
            Item it;
            it.name = j.get("nm").string;
            it.hidden = truthy(j.get("hd"));
            it.reversed = whole(j.get("d")) == 3;
            if (ty == "gr") {
                it.kind = Item::Kind::Group;
                it.items = items(j.get("it"));
                for (const J& child : j.get("it").array)
                    if (child.get("ty").string == "tr") it.transform = transform(child);
            } else if (ty == "rc") {
                it.kind = Item::Kind::Rect;
                it.a = track(j.get("p"), 2);
                it.b = track(j.get("s"), 2);
                it.c = track(j.get("r"), 1);
            } else if (ty == "el") {
                it.kind = Item::Kind::Ellipse;
                it.a = track(j.get("p"), 2);
                it.b = track(j.get("s"), 2);
            } else if (ty == "sr") {
                it.kind = whole(j.get("sy"), 1) == 2 ? Item::Kind::Polygon : Item::Kind::Star;
                it.a = track(j.get("p"), 2);
                it.b = track(j.get("pt"), 1);
                it.c = track(j.get("r"), 1);
                it.d = track(j.get("or"), 1);
                it.e = track(j.get("os"), 1);
                it.f = track(j.get("ir"), 1);
                it.g = track(j.get("is"), 1);
            } else if (ty == "sh") {
                it.kind = Item::Kind::Path;
                it.path = pathTrack(j.get("ks"), !j.find("closed") || truthy(j.get("closed")));
            } else if (ty == "fl" || ty == "st") {
                it.kind = ty == "fl" ? Item::Kind::Fill : Item::Kind::Stroke;
                it.a = colour(j.get("c"));
                paint(j, it, ty == "st");
            } else if (ty == "gf" || ty == "gs") {
                it.kind = ty == "gf" ? Item::Kind::GradientFill : Item::Kind::GradientStroke;
                paint(j, it, ty == "gs");
                gradient(j, it);
            } else if (ty == "tm") {
                it.kind = Item::Kind::Trim;
                it.a = track(j.get("s"), 1);
                it.b = track(j.get("e"), 1);
                it.c = track(j.get("o"), 1);
                it.mode = whole(j.get("m"), 1);
            } else if (ty == "rp") {
                it.kind = Item::Kind::Repeater;
                it.a = track(j.get("c"), 1);
                it.b = track(j.get("o"), 1);
                it.mode = whole(j.get("m"), 1);
                it.transform = transform(j.get("tr"));
                it.c = track(j.get("tr").get("so"), 1);
                it.d = track(j.get("tr").get("eo"), 1);
            } else if (ty == "rd") {
                it.kind = Item::Kind::Round;
                it.a = track(j.get("r"), 1);
            } else if (ty == "pb") {
                it.kind = Item::Kind::Bloat;
                it.a = track(j.get("a"), 1);
            } else if (ty == "mm") {
                it.kind = Item::Kind::Merge;
                it.mode = whole(j.get("mm"), 1);
            } else if (ty == "op") {
                using Join = gfx::Stroke::Join;
                it.kind = Item::Kind::Offset;
                it.a = track(j.get("a"), 1);
                it.b = track(j.get("ml"), 1);
                const int join = whole(j.get("lj"), 1);
                it.stroke.join = join == 2 ? Join::Round : join == 3 ? Join::Bevel : Join::Miter;
            } else if (ty == "zz") {
                it.kind = Item::Kind::ZigZag;
                it.a = track(j.get("s"), 1);
                it.b = track(j.get("r"), 1);
                it.mode = static_cast<int>(track(j.get("pt"), 1).one(0, 1));
            } else if (ty == "tw") {
                it.kind = Item::Kind::Twist;
                it.a = track(j.get("a"), 1);
                it.b = track(j.get("c"), 2);
            } else {
                if (ty != "tr" && !ty.empty()) note("shape items of the type '" + ty + "'");
                continue;
            }
            out.push_back(std::move(it));
        }
        return out;
    }

    std::vector<Mask> masks(const J& list) {
        std::vector<Mask> out;
        for (const J& j : list.array) {
            Mask m;
            const std::string& mode = j.get("mode").string;
            const char c = mode.empty() ? 'a' : mode[0];
            m.mode = c == 'a' ? Mask::Mode::Add : c == 's' ? Mask::Mode::Subtract : c == 'i' ? Mask::Mode::Intersect
                     : c == 'l' ? Mask::Mode::Lighten : c == 'd' ? Mask::Mode::Darken : c == 'f' ? Mask::Mode::Difference : Mask::Mode::None;
            m.inverted = truthy(j.get("inv"));
            m.path = pathTrack(j.get("pt"), !j.find("cl") || truthy(j.get("cl")));
            m.opacity = track(j.get("o"), 1);
            m.expansion = track(j.get("x"), 1);
            m.feather = track(j.get("f"), 2);
            // A text's path may be a mask that masks nothing.
            out.push_back(std::move(m));
        }
        return out;
    }

    void effects(const J& list, std::vector<Effect>& out) {
        for (const J& j : list.array) {
            if (j.find("en") && !truthy(j.get("en"))) continue;
            Effect e;
            switch (whole(j.get("ty"))) {
                case 20: e.kind = Effect::Kind::Tint; break;
                case 21: e.kind = Effect::Kind::Fill; break;
                case 23: e.kind = Effect::Kind::Tritone; break;
                case 25: e.kind = Effect::Kind::Shadow; break;
                case 29: e.kind = Effect::Kind::Blur; break;
                default: {
                    // Controls draw nothing: expressions read them.
                    const std::string& match = j.get("mn").string;
                    if (match.find("Control") == std::string::npos && !match.starts_with("Pseudo/"))
                        note("the effect '" + (match.empty() ? j.get("nm").string : match) + "'");
                    continue;
                }
            }
            for (const J& v : j.get("ef").array) {
                const J& value = v.get("v");
                const int type = whole(v.get("ty"));
                e.values.push_back(type == 2 ? colour(value) : track(value, 1));
            }
            out.push_back(std::move(e));
        }
    }
    /// A layer style that is a drop shadow, as the effect's values.
    void styles(const J& list, std::vector<Effect>& out) {
        for (const J& j : list.array) {
            if (whole(j.get("ty"), -1) != 1) {
                note("the layer style '" + j.get("nm").string + "'");
                continue;
            }
            Effect e;
            e.kind = Effect::Kind::Shadow;
            Track alpha = track(j.get("o"), 1), softness = track(j.get("s"), 1), turn = track(j.get("a"), 1);
            for (auto* v : {&alpha.from, &alpha.to})
                for (float& f : *v) f *= 2.55f;
            for (auto* v : {&softness.from, &softness.to})
                for (float& f : *v) f *= 2;
            // Its angle is that of the light; the effect's, the way the shadow falls.
            for (auto* v : {&turn.from, &turn.to})
                for (float& f : *v) f = 270 - f;
            Track no;
            no.set({0});
            e.values = {colour(j.get("c")), std::move(alpha), std::move(turn), track(j.get("d"), 1), std::move(softness), std::move(no)};
            out.push_back(std::move(e));
        }
    }

    // ---- text ---------------------------------------------------------------

    void font(const J& j) {
        Font f;
        f.name = j.get("fName").string;
        f.family = j.get("fFamily").string;
        f.style = j.get("fStyle").string;
        f.ascent = number(j.get("ascent"), 75);
        std::string s = f.style;
        for (char& ch : s) ch = ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 32) : ch;
        const auto has = [&](const char* w) { return s.find(w) != std::string::npos; };
        f.italic = has("italic") || has("oblique");
        const J& w = j.get("fWeight");
        const int given = w.isString() ? std::atoi(w.string.c_str()) : whole(w);
        f.weight = given >= 1 && given <= 1000 ? given : has("thin") ? 100 : has("extralight") || has("ultralight") ? 200 : has("light") ? 300
                   : has("medium") ? 500 : has("semibold") || has("demi") ? 600 : has("extrabold") || has("ultrabold") ? 800
                   : has("black") || has("heavy") ? 900 : has("bold") ? 700 : 400;
        a_.fonts.push_back(std::move(f));
    }

    void character(const J& j) {
        Character c;
        c.text = j.get("ch").string;
        c.family = j.get("fFamily").string;
        c.style = j.get("style").string;
        c.size = std::max(1.0f, number(j.get("size"), 100));
        c.width = number(j.get("w"));
        const std::vector<Item> shapes = items(j.get("data").get("shapes"));
        const Drawn d = shapesAt(shapes, 0);
        for (const Outline& o : d.outlines)
            for (const Curve& k : o.curves) append(c.path, k, o.at);
        a_.characters.push_back(std::move(c));
    }

    TextDoc document(const J& j) {
        TextDoc d;
        d.text = j.get("t").string;
        d.font = j.get("f").string;
        d.size = number(j.get("s"), 12);
        d.justify = whole(j.get("j")) % 3;
        if (whole(j.get("j")) > 2) note("justified text");
        d.tracking = number(j.get("tr"));
        d.lineHeight = number(j.get("lh"), d.size * 1.2f);
        d.shift = number(j.get("ls"));
        d.caps = whole(j.get("ca")) == 1;
        if (whole(j.get("ca")) == 2) note("small capitals");
        const auto rgb = [](const J& c) -> std::optional<Color> {
            const std::vector<float> v = numbers(c);
            if (v.size() < 3) return std::nullopt;
            return Color{v[0], v[1], v[2], 1};
        };
        d.fill = rgb(j.get("fc"));
        d.stroke = rgb(j.get("sc"));
        d.strokeWidth = number(j.get("sw"));
        d.strokeOver = truthy(j.get("of"));
        const std::vector<float> size = numbers(j.get("sz")), at = numbers(j.get("ps"));
        if (size.size() >= 2) d.box = gfx::Rect::xywh(at.size() >= 2 ? at[0] : 0, at.size() >= 2 ? at[1] : 0, size[0], size[1]);
        layText(a_, d, outside_);
        return d;
    }

    Text text(const J& t) {
        Text out;
        const J& d = property(t.get("d"));
        if (d.get("x").isString()) note("expressions: what they work out is as the keyframes have it");
        for (const J& k : d.get("k").array) {
            out.keys.push_back({number(k.get("t")), true});
            out.docs.push_back(document(k.get("s")));
        }
        sorted(out.keys);
        out.grouping = whole(t.get("m").get("g"), 1);
        out.alignment = track(t.get("m").get("a"), 2);
        if (const J& p = t.get("p"); p.find("m")) {
            out.along = whole(p.get("m"), -1);
            out.reversed = truthy(property(p.get("r")).isObject() ? p.get("r").get("k") : p.get("r"));
            const J& upright = p.get("p");
            out.upright = !truthy(upright.isObject() ? upright.get("k") : upright);
            out.firstMargin = track(p.get("f"), 1);
        }
        for (const J& j : t.get("a").array) {
            Animator a;
            const J& s = j.get("s");
            if (s.isObject()) {
                Selector& sel = a.selector;
                sel.present = true;
                if (whole(s.get("t")) != 0) note("text selectors that are not ranges");
                sel.percent = whole(s.get("r"), 1) == 1;
                sel.based = whole(s.get("b"), 1);
                sel.shape = whole(s.get("sh"), 1);
                sel.random = truthy(s.get("rn"));
                sel.start = track(s.get("s"), 1);
                sel.end = track(s.get("e"), 1);
                sel.offset = track(s.get("o"), 1);
                sel.amount = track(s.get("a"), 1);
                sel.easeHigh = track(s.get("ne"), 1);
                sel.easeLow = track(s.get("xe"), 1);
            }
            const J& v = j.get("a");
            a.position = track(v.get("p"), 2);
            a.anchor = track(v.get("a"), 2);
            a.scale = track(v.get("s"), 2);
            a.rotation = track(v.find("rz") ? v.get("rz") : v.get("r"), 1);
            a.opacity = track(v.get("o"), 1);
            a.fill = colour(v.get("fc"));
            a.stroke = colour(v.get("sc"));
            a.strokeWidth = track(v.get("sw"), 1);
            a.tracking = track(v.get("t"), 1);
            a.skew = track(v.get("sk"), 1);
            a.skewAxis = track(v.get("sa"), 1);
            if (v.find("bl")) note("the blur of a text animator");
            out.animators.push_back(std::move(a));
        }
        return out;
    }

    // ---- layers -------------------------------------------------------------

    std::vector<Layer> layers(const J& list) {
        std::vector<Layer> out;
        out.reserve(list.array.size());
        for (const J& j : list.array) out.push_back(layer(j));
        for (size_t i = 0; i < out.size(); ++i) {
            Layer& l = out[i];
            const auto placed = [&](int index) {
                for (size_t k = 0; k < out.size(); ++k)
                    if (k != i && out[k].index == index) return static_cast<int>(k);
                return -1;
            };
            if (l.parent >= 0) l.parentAt = placed(l.parent);
            if (l.matte != Layer::Matte::None) {
                const J& tp = list.array[i].get("tp");
                l.matteAt = tp.isNumber() ? placed(whole(tp)) : static_cast<int>(i) - 1;
                if (l.matteAt < 0) l.matte = Layer::Matte::None;
            }
        }
        // Parents that go round in a ring have none.
        for (Layer& l : out) {
            size_t steps = 0;
            for (int p = l.parentAt; p >= 0 && steps <= out.size(); p = out[static_cast<size_t>(p)].parentAt) ++steps;
            if (steps > out.size()) l.parentAt = -1;
        }
        return out;
    }

    Layer layer(const J& j) {
        Layer l;
        l.name = j.get("nm").string;
        l.index = whole(j.get("ind"), -1);
        l.parent = whole(j.get("parent"), -1);
        l.hidden = truthy(j.get("hd"));
        l.matteSource = truthy(j.get("td"));
        l.orient = truthy(j.get("ao"));
        l.in = number(j.get("ip"));
        l.out = number(j.get("op"));
        l.start = number(j.get("st"));
        l.stretch = number(j.get("sr"), 1);
        if (l.stretch == 0) l.stretch = 1;
        l.blend = blendOf(whole(j.get("bm")));
        if (whole(j.get("bm")) > 16) note("the blend mode Hard Mix");
        const int tt = whole(j.get("tt"));
        l.matte = tt >= 1 && tt <= 4 ? static_cast<Layer::Matte>(tt) : Layer::Matte::None;
        l.transform = transform(j.get("ks"));
        if (truthy(j.get("ddd"))) note("3D layers: they are drawn flat, turned about z alone");
        l.masks = masks(j.get("masksProperties"));
        effects(j.get("ef"), l.effects);
        styles(j.get("sy"), l.effects);
        const std::string& ref = j.get("refId").string;
        const auto find = [&](const std::unordered_map<std::string, int>& in) {
            const auto it = in.find(ref);
            return it == in.end() ? -1 : it->second;
        };
        switch (whole(j.get("ty"), -1)) {
            case 0:
                l.kind = Layer::Kind::Comp;
                l.ref = find(compAt_);
                l.width = number(j.get("w"));
                l.height = number(j.get("h"));
                l.remap = track(j.get("tm"), 1);
                break;
            case 1:
                l.kind = Layer::Kind::Solid;
                l.width = number(j.get("sw"));
                l.height = number(j.get("sh"));
                l.color = hexColour(j.get("sc").string);
                break;
            case 2:
                l.kind = Layer::Kind::Image;
                l.ref = find(imageAt_);
                break;
            case 3: break;
            case 4:
                l.kind = Layer::Kind::Shapes;
                l.items = items(j.get("shapes"));
                break;
            case 5:
                l.kind = Layer::Kind::Text;
                l.text = text(j.get("t"));
                break;
            case 6: note("sound"); break;
            case 13: note("cameras"); break;
            default: note("layers of the type " + std::to_string(whole(j.get("ty"), -1))); break;
        }
        return l;
    }
};

}  // namespace

std::shared_ptr<Animation> parse(std::string_view json, const Outside& outside, std::string& error) {
    J root;
    if (json.starts_with("\xEF\xBB\xBF")) json.remove_prefix(3);
    if (!util::parseJson(json, root, &error)) return nullptr;
    if (!root.get("layers").isArray()) {
        error = "there are no layers: this is not a Lottie animation";
        return nullptr;
    }
    auto a = std::make_shared<Animation>();
    Reader(*a, root, outside).read();
    if (!(a->width > 0 && a->height > 0)) {
        error = "it has no size";
        return nullptr;
    }
    if (!(a->out > a->in)) {
        error = "it has no duration";
        return nullptr;
    }
    settle(*a);
    return a;
}

}  // namespace bro::lottie
