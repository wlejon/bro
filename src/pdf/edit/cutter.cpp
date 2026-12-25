#include "pdf/edit/cutter.h"

#include "pdf/edit/annotations.h"
#include "pdf/edit/save.h"
#include "pdf/read/image.h"
#include "pdf/write/doc.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace bro::pdf::edit {

namespace {

constexpr int kDeepest = 24;
constexpr size_t kMostStates = 4096;

float number(const std::vector<Object>& a, size_t i) { return i < a.size() ? static_cast<float>(std::clamp(a[i].number(), -1e9, 1e9)) : 0.0f; }

gfx::Matrix matrixOf(const std::vector<double>& v) {
    const auto f = [&](size_t i) { return static_cast<float>(std::clamp(v[i], -1e9, 1e9)); };
    return v.size() >= 6 ? gfx::Matrix{f(0), f(1), f(2), f(3), f(4), f(5)} : gfx::Matrix{};
}

std::optional<gfx::Rect> boxOf(const std::vector<double>& v) {
    const auto f = [&](size_t i) { return static_cast<float>(std::clamp(v[i], -1e9, 1e9)); };
    if (v.size() < 4) return std::nullopt;
    return gfx::Rect{f(0), f(1), f(2), f(3)}.sorted();
}

gfx::Rect boundsOf(const std::vector<gfx::Point>& points) {
    gfx::Rect r{points[0].x, points[0].y, points[0].x, points[0].y};
    for (const gfx::Point& p : points) r = {std::min(r.left, p.x), std::min(r.top, p.y), std::max(r.right, p.x), std::max(r.bottom, p.y)};
    return r;
}

/// They have a point in common, be it of an edge: a line is a box of no height.
bool meet(const gfx::Rect& a, const gfx::Rect& b) { return a.left <= b.right && b.left <= a.right && a.top <= b.bottom && b.top <= a.bottom; }

/// What of the polygon has `sign * (x or y) <= sign * limit`.
std::vector<gfx::Point> half(const std::vector<gfx::Point>& in, bool vertical, float limit, float sign) {
    std::vector<gfx::Point> out;
    const auto over = [&](const gfx::Point& p) { return sign * ((vertical ? p.y : p.x) - limit); };
    for (size_t i = 0; i < in.size(); ++i) {
        const gfx::Point &a = in[i], &b = in[(i + 1) % in.size()];
        const float da = over(a), db = over(b);
        if (da <= 0) out.push_back(a);
        if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
            gfx::Point p = gfx::lerp(a, b, da / (da - db));
            (vertical ? p.y : p.x) = limit;
            out.push_back(p);
        }
    }
    return out;
}

} // namespace

void cutArea(std::vector<std::vector<gfx::Point>>& contours, const gfx::Rect& box) {
    std::vector<std::vector<gfx::Point>> out;
    const auto keep = [&](std::vector<gfx::Point> p) { if (p.size() >= 3) out.push_back(std::move(p)); };
    for (std::vector<gfx::Point>& c : contours) {
        if (c.size() < 3) continue;
        if (!meet(boundsOf(c), box)) {
            out.push_back(std::move(c));
            continue;
        }
        keep(half(c, false, box.left, 1));
        keep(half(c, false, box.right, -1));
        // What is above and below reaches into those beside it, so that no seam shows.
        const std::vector<gfx::Point> middle = half(half(c, false, box.left - 0.5f, -1), false, box.right + 0.5f, 1);
        keep(half(middle, true, box.top, 1));
        keep(half(middle, true, box.bottom, -1));
    }
    contours = std::move(out);
}

void cutLine(std::vector<gfx::Polyline>& lines, const gfx::Rect& box) {
    std::vector<gfx::Polyline> out;
    for (gfx::Polyline& line : lines) {
        if (line.points.empty()) continue;
        if (!meet(boundsOf(line.points), box)) {
            out.push_back(std::move(line));
            continue;
        }
        std::vector<gfx::Point> p = std::move(line.points);
        if (line.closed) p.push_back(p[0]);
        gfx::Polyline piece;
        const auto end = [&] {
            if (piece.points.size() >= 2) out.push_back(std::move(piece));
            piece = {};
        };
        for (size_t i = 0; i + 1 < p.size(); ++i) {
            const gfx::Point a = p[i], d = p[i + 1] - a;
            float in = 0, until = 1;   // the part of it within the box
            const auto slab = [&](float from, float step, float low, float high) {
                if (step == 0) {
                    if (from < low || from > high) in = 2;
                    return;
                }
                const float t0 = (low - from) / step, t1 = (high - from) / step;
                in = std::max(in, std::min(t0, t1));
                until = std::min(until, std::max(t0, t1));
            };
            slab(a.x, d.x, box.left, box.right);
            slab(a.y, d.y, box.top, box.bottom);
            if (piece.points.empty()) piece.points.push_back(a);
            if (in > until) {
                piece.points.push_back(p[i + 1]);
                continue;
            }
            if (in > 0) piece.points.push_back(a + d * in);
            end();
            if (until < 1) piece.points = {a + d * until, p[i + 1]};
        }
        end();
    }
    lines = std::move(out);
}

// ---- One content stream ----------------------------------------------------

struct Cutter::Run {
    Object resources;
    State s;
    gfx::Matrix parent;              // patterns are laid out in it
    std::string out;
    std::vector<State> stack;
    std::vector<Marked> marked;
    gfx::Matrix tm, lm;
    bool inText = false;
    gfx::Path path;
    std::string pathCode;
    std::optional<gfx::FillRule> clip;
    struct Used {
        std::set<std::string> kept;   // of those it had, what is still named
        Dict made;                    // for it
    };
    Used objects, states, patterns;
    bool lends = false;              // something drawn as it was takes its resources from here
    std::map<std::string, std::string> patternNames;   // as they were, as they are now
};

bool Cutter::hits(const gfx::Rect& r) const {
    if (!r.finite()) return true;
    return std::any_of(boxes_.begin(), boxes_.end(), [&](const gfx::Rect& b) { return meet(r, b); });
}

/// A character is taken when a good part of it is within a box: its neighbours,
/// which only touch it, stay.
bool Cutter::covers(const gfx::Rect& g) const {
    const float w = std::max(g.width(), 0.01f), h = std::max(g.height(), 0.01f);
    for (const gfx::Rect& b : boxes_) {
        const float x = std::min(g.left + w, b.right) - std::max(g.left, b.left), y = std::min(g.top + h, b.bottom) - std::max(g.top, b.top);
        if (x > 0.2f * std::min(w, b.width()) && y > 0.25f * std::min(h, b.height())) return true;
    }
    return !g.finite();
}

std::shared_ptr<read::Font> Cutter::fontOf(const Object& dict) {
    const int num = dict.ref().num;
    if (const auto it = doc_.fonts.find(num); num && it != doc_.fonts.end()) return it->second;
    std::shared_ptr<read::Font> f = read::Font::load(doc_, dict);
    if (num && doc_.fonts.size() < 500) doc_.fonts[num] = f;
    return f;
}

Cutter::Cut Cutter::contents(const read::Bytes& code, const Object& resources, const State& state) {
    if (depth_ >= kDeepest) throw Refused{"its contents are nested too deep"};
    ++depth_;
    Run r;
    r.resources = resources;
    r.s = state;
    r.parent = state.ctm;
    r.out.reserve(code.size() + 64);
    const size_t before = cuts_;

    read::Parser in(code.data(), code.size(), 0, false);
    std::vector<Object> args;
    for (uint32_t n = 0;;) {
        const size_t at = in.at;
        Object o = in.next();
        if (o.kind() == Object::Kind::End) break;
        if (o.kind() != Object::Kind::Keyword) {
            if (args.size() < 4096) args.push_back(std::move(o));
            continue;
        }
        if (!(++n & 63)) check();
        if (o.isKeyword("BI")) {
            const Object image = read::inlineImage(doc_, in, code, resources);
            if (!image.isStream()) break;
            picture(r, image, std::string(code.begin() + static_cast<std::ptrdiff_t>(at), code.begin() + static_cast<std::ptrdiff_t>(std::min(in.at, code.size()))) + "\n");
        } else {
            operate(r, o.text(), args);
        }
        args.clear();
    }
    if (r.inText) r.out += "ET\n";
    while (!r.marked.empty()) endMarked(r);
    for (size_t i = r.stack.size(); i--;) r.out += "Q\n";
    --depth_;
    Cut cut;
    cut.changed = cuts_ != before;
    if (cut.changed) cut.resources = finished(r);
    cut.code = std::move(r.out);
    return cut;
}

/// The resources with what was made, and of what can hold text or pictures only
/// that which is still used: the rest would keep in the file what was cut.
Object Cutter::finished(const Run& r) const {
    const auto now = [&](const char* key, const Run::Used& used) {
        const Object had = doc_.at(r.resources, key);
        Dict all = used.made;
        for (const auto& [k, v] : had.dict().entries())
            if (used.kept.count(k) || (r.lends && !(v.isRef() && replaced.count(v.ref().num)))) all.add(k, v);
        all.settle();
        return all.empty() ? Object() : Object::ofDict(std::move(all));
    };
    return withKeys(r.resources, {{"XObject", now("XObject", r.objects)}, {"ExtGState", now("ExtGState", r.states)}, {"Pattern", now("Pattern", r.patterns)}});
}

void Cutter::operate(Run& r, const std::string& op, std::vector<Object>& a) {
    const auto n = [&](size_t i) { return number(a, i); };
    const auto p = [&](size_t i) { return gfx::Point{n(i), n(i + 1)}; };
    std::string plain;   // it, as it was
    for (const Object& o : a) {
        append(plain, o);
        plain += ' ';
    }
    plain += op;
    plain += '\n';
    State& s = r.s;

    // Paths wait for the operator that paints them.
    if (op == "m") r.path.moveTo(p(0));
    else if (op == "l") r.path.lineTo(p(0));
    else if (op == "c") r.path.cubicTo(p(0), p(2), p(4));
    else if (op == "v") r.path.cubicTo(r.path.lastPoint().value_or(p(0)), p(0), p(2));
    else if (op == "y") r.path.cubicTo(p(0), p(2), p(2));
    else if (op == "h") r.path.close();
    else if (op == "re") {
        const float x = n(0), y = n(1), w = n(2), h = n(3);
        r.path.moveTo(x, y).lineTo(x + w, y).lineTo(x + w, y + h).lineTo(x, y + h).close();
    } else if (op == "W" || op == "W*") {
        r.clip = op == "W" ? gfx::FillRule::NonZero : gfx::FillRule::EvenOdd;
        return;
    } else if (op == "S" || op == "s" || op == "f" || op == "F" || op == "f*" || op == "B" || op == "B*" || op == "b" || op == "b*" || op == "n") {
        paint(r, op);
        return;
    } else {
        const auto nextLine = [&](float x, float y) { r.tm = r.lm = r.lm * gfx::Matrix::translate(x, y); };
        const auto name = [&] { return a.empty() ? std::string() : a.back().text(); };
        if (op == "q") {
            if (r.stack.size() >= kMostStates) return;
            r.stack.push_back(s);
        } else if (op == "Q") {
            if (r.stack.empty()) return;
            s = std::move(r.stack.back());
            r.stack.pop_back();
        } else if (op == "cm") {
            if (a.size() >= 6) s.ctm = s.ctm * gfx::Matrix{n(0), n(1), n(2), n(3), n(4), n(5)};
        } else if (op == "w") s.width = std::fabs(n(0));
        else if (op == "BT") {
            r.tm = r.lm = {};
            r.inText = true;
        } else if (op == "ET") r.inText = false;
        else if (op == "Tf") {
            if (a.size() >= 2) {
                const Object fonts = doc_.at(r.resources, "Font");
                const Object& f = fonts.dict()[a[0].text()];
                if (!f.isNull() || !s.font) s.font = fontOf(f);
                s.size = n(1);
            }
        } else if (op == "Tc") s.charSpace = n(0);
        else if (op == "Tw") s.wordSpace = n(0);
        else if (op == "Tz") s.across = n(0) / 100;
        else if (op == "TL") s.leading = n(0);
        else if (op == "Ts") s.rise = n(0);
        else if (op == "Td") nextLine(n(0), n(1));
        else if (op == "TD") {
            s.leading = -n(1);
            nextLine(n(0), n(1));
        } else if (op == "Tm") {
            if (a.size() >= 6) r.tm = r.lm = {n(0), n(1), n(2), n(3), n(4), n(5)};
        } else if (op == "T*") nextLine(0, -s.leading);
        else if (op == "Tj") {
            show(r, a, "", plain);
            return;
        } else if (op == "TJ") {
            show(r, a.empty() ? a : a[0].items(), "", plain);
            return;
        } else if (op == "'" || op == "\"") {
            std::string before;
            if (op == "\"" && a.size() >= 3) {
                s.wordSpace = n(0);
                s.charSpace = n(1);
                before = write::num(s.wordSpace, 6) + " Tw " + write::num(s.charSpace, 6) + " Tc ";
            }
            nextLine(0, -s.leading);
            show(r, a.empty() ? a : std::vector<Object>{a.back()}, before + "T* ", plain);
            return;
        } else if (op == "gs") {
            graphicsState(r, name(), plain);
            return;
        } else if (op == "Do") {
            drawObject(r, name(), plain);
            return;
        } else if ((op == "scn" || op == "SCN") && !a.empty() && a.back().isName()) {
            const auto [it, fresh] = r.patternNames.try_emplace(name());
            if (fresh) {
                const Object patterns = doc_.at(r.resources, "Pattern");
                const Object& pattern = patterns.dict()[it->first];
                if (const int made = cutPattern(doc_.resolve(pattern), r.parent)) {
                    it->second = "BroP" + std::to_string(made);
                    r.patterns.made.add(it->second, refOf(made));
                    r.patterns.made.settle();
                    if (pattern.isRef()) replaced.insert(pattern.ref().num);
                } else {
                    r.patterns.kept.insert(it->first);
                }
            }
            if (!it->second.empty()) {
                a.back() = nameOf(it->second);
                plain.clear();
                for (const Object& o : a) {
                    append(plain, o);
                    plain += ' ';
                }
                plain += op + "\n";
            }
        } else if (op == "BMC" || op == "BDC") {
            Marked m;
            m.from = r.out.size();
            m.to = m.from + plain.size();
            m.cuts = cuts_;
            if (op == "BDC" && a.size() >= 2 && !a[0].isName("OC")) {
                const Object properties = a[1].isName() ? doc_.at(doc_.at(r.resources, "Properties"), a[1].text()) : a[1];
                const Dict& d = properties.dict();
                if (d.has("ActualText") || d.has("Alt") || d.has("E")) {
                    m.tag = a[0];
                    m.properties = properties;
                }
            }
            r.marked.push_back(std::move(m));
        } else if (op == "EMC") {
            if (!r.marked.empty()) endMarked(r);
            return;
        }
        r.out += plain;
        return;
    }
    r.pathCode += plain;
}

/// What something says in the place of its text goes when any of that did.
void Cutter::endMarked(Run& r) {
    const Marked m = std::move(r.marked.back());
    r.marked.pop_back();
    if (!m.properties.isNull() && m.cuts != cuts_) {
        std::string begin;
        append(begin, m.tag);
        Dict left;   // no references: they are not for contents
        const Object whole = doc_.whole(m.properties);
        for (const auto& [k, v] : whole.dict().entries()) if (k != "ActualText" && k != "Alt" && k != "E" && !v.isStream()) left.add(k, v);
        left.settle();
        append(begin, Object::ofDict(std::move(left)));
        r.out.replace(m.from, m.to - m.from, begin + " BDC\n");
    }
    r.out += "EMC\n";
}

void Cutter::graphicsState(Run& r, const std::string& name, const std::string& plain) {
    const Object states = doc_.at(r.resources, "ExtGState"), gs = doc_.at(states, name);
    if (gs.dict().has("LW")) r.s.width = static_cast<float>(std::clamp(std::fabs(doc_.at(gs, "LW").number()), 0.0, 1e9));
    const std::vector<Object> font = doc_.at(gs, "Font").items();
    if (font.size() >= 2) {
        r.s.font = fontOf(font[0]);
        r.s.size = static_cast<float>(doc_.resolve(font[1]).number());
    }
    const Object mask = doc_.at(gs, "SMask"), group = doc_.at(mask, "G");
    if (group.isStream()) {
        State fresh;
        fresh.ctm = r.s.ctm;
        if (const int made = cutForm(group, Object(), fresh)) {
            const int num = doc_.add(withKeys(gs, {{"SMask", withKeys(mask, {{"G", refOf(made)}})}}));
            const std::string now = "BroG" + std::to_string(num);
            r.states.made.add(now, refOf(num));
            r.states.made.settle();
            if (const Object& old = states.dict()[name]; old.isRef()) replaced.insert(old.ref().num);
            r.out += "/" + now + " gs\n";
            return;
        }
    }
    r.states.kept.insert(name);
    r.out += plain;
}

// ---- Paths -----------------------------------------------------------------

void Cutter::paint(Run& r, const std::string& op) {
    const bool closes = op == "s" || op == "b" || op == "b*";
    const bool fill = op[0] == 'f' || op[0] == 'F' || op[0] == 'B' || op[0] == 'b', stroke = op[0] == 'S' || op[0] == 's' || op[0] == 'B' || op[0] == 'b';
    gfx::Path path = std::exchange(r.path, gfx::Path());
    const std::string code = std::exchange(r.pathCode, std::string());
    const std::optional<gfx::FillRule> clip = std::exchange(r.clip, std::nullopt);
    if (closes) path.close();
    const gfx::Matrix& m = r.s.ctm;
    const float scale = m.meanScale(), wide = stroke ? std::max(r.s.width * m.maxScale() / 2, 0.25f) : 0;
    bool ok = false;
    const gfx::Matrix back = m.inverse(&ok);
    if (path.empty() || (path.finite() && ok && !hits(m.map(path.controlBounds()).outset(wide, wide)))) {
        r.out += code;
        if (clip) r.out += *clip == gfx::FillRule::NonZero ? "W " : "W* ";
        r.out += op + "\n";
        return;
    }
    ++cuts_;
    if (fill || stroke) ++removed.shapes;
    if (!path.finite() || !ok) {   // it cannot be told where it is
        if (clip) r.out += "0 0 0 0 re W n\n";
        return;
    }
    const int decimals = std::clamp(static_cast<int>(std::ceil(std::log10(std::max(scale, 1e-3f)))) + 3, 2, 9);
    const auto put = [&](const std::vector<gfx::Point>& points, bool closed) {
        for (size_t i = 0; i < points.size(); ++i) {
            const gfx::Point q = back.map(points[i]);
            write::putNums(r.out, {q.x, q.y}, decimals);
            r.out += i ? "l\n" : "m\n";
        }
        if (closed) r.out += "h\n";
    };
    const auto area = [&](gfx::FillRule rule) {
        gfx::Path shown = path.transformed(m);
        shown.rule = rule;
        if (rule == gfx::FillRule::EvenOdd) shown = gfx::simplified(shown);
        std::vector<std::vector<gfx::Point>> contours;
        for (gfx::Polyline& l : gfx::flatten(shown, {}, 0.02f)) contours.push_back(std::move(l.points));
        for (const gfx::Rect& b : boxes_) cutArea(contours, b);
        for (const auto& c : contours) put(c, true);
        return !contours.empty();
    };
    if (fill && area(op.back() == '*' ? gfx::FillRule::EvenOdd : gfx::FillRule::NonZero)) r.out += "f\n";
    if (stroke) {
        std::vector<gfx::Polyline> lines = gfx::flatten(path, m, 0.02f);
        for (const gfx::Rect& b : boxes_) cutLine(lines, b.outset(wide, wide));
        for (const gfx::Polyline& l : lines) put(l.points, l.closed);
        if (!lines.empty()) r.out += "S\n";
    }
    if (clip) r.out += area(*clip) ? "W n\n" : "0 0 0 0 re W n\n";
    check();
}

// ---- Text ------------------------------------------------------------------

void Cutter::show(Run& r, const std::vector<Object>& items, const std::string& before, const std::string& plain) {
    State& s = r.s;
    if (!s.font) return;   // nothing can be shown
    read::Font& font = *s.font;
    r.lends = r.lends || (font.type3() && !font.resources().isDict());
    std::string line = "[", kept;
    double shift = 0;      // since the last that was kept, in thousandths
    bool cut = false;
    const auto put = [&] {
        if (shift != 0) line += write::num(shift, 3) + " ";
        shift = 0;
    };
    const auto flush = [&] {
        if (kept.empty()) return;
        append(line, bytesOf(kept));
        line += ' ';
        kept.clear();
    };
    for (const Object& o : items) {
        if (o.isNumber()) {
            const float by = -static_cast<float>(std::clamp(o.number(), -1e6, 1e6)) / 1000 * s.size;
            r.tm = r.tm * (font.vertical() ? gfx::Matrix::translate(0, by) : gfx::Matrix::translate(by * s.across, 0));
            flush();
            shift += o.number();
            continue;
        }
        const std::string& text = o.text();
        for (size_t at = 0; at < text.size();) {
            const size_t from = at;
            const read::Font::Char c = font.next(text, at);
            at = std::min(at, text.size());
            const gfx::Matrix place = s.ctm * r.tm * gfx::Matrix{s.size * s.across, 0, 0, s.size, 0, s.rise};
            const gfx::Rect em = font.vertical() ? gfx::Rect{-0.5f, c.width, 0.5f, 0} : gfx::Rect{0, font.descent(), c.width, font.ascent()};
            const float advance = c.width * s.size + s.charSpace + (c.space ? s.wordSpace : 0);
            r.tm = r.tm * (font.vertical() ? gfx::Matrix::translate(0, advance) : gfx::Matrix::translate(advance * s.across, 0));
            if (covers(place.map(em.sorted()))) {
                flush();
                if (s.size != 0) shift -= static_cast<double>(advance) * 1000 / s.size;
                cut = true;
                ++cuts_;
                const std::u32string said = font.text(c);
                if (!said.empty() && said != U" ") ++removed.characters;
            } else {
                if (kept.empty()) put();
                kept.append(text, from, at - from);
            }
        }
        check();
    }
    if (!cut) {
        r.out += plain;
        return;
    }
    flush();
    put();
    r.out += before + line + "] TJ\n";
}

// ---- Pictures and forms ----------------------------------------------------

void Cutter::drawObject(Run& r, const std::string& name, const std::string& plain) {
    const Object objects = doc_.at(r.resources, "XObject");
    const Object &raw = objects.dict()[name], o = doc_.resolve(raw);
    if (!o.isStream()) return;
    if (doc_.at(o, "Subtype").isName("Image")) {
        const size_t before = cuts_;
        picture(r, o, plain);
        if (cuts_ == before) r.objects.kept.insert(name);
        else if (raw.isRef()) replaced.insert(raw.ref().num);
        return;
    }
    const int num = raw.ref().num;
    if (num && !open_.insert(num).second) return;   // within itself
    const int made = cutForm(o, r.resources, r.s);
    open_.erase(num);
    if (!made) {
        r.objects.kept.insert(name);
        r.lends = r.lends || !o.dict().has("Resources");
        r.out += plain;
        return;
    }
    if (num) replaced.insert(num);
    const std::string now = "BroX" + std::to_string(made);
    r.objects.made.add(now, refOf(made));
    r.objects.made.settle();
    r.out += "/" + now + " Do\n";
}

int Cutter::cutForm(const Object& form, const Object& resources, State state) {
    state.ctm = state.ctm * matrixOf(doc_.numbers(form.dict()["Matrix"]));
    if (const std::optional<gfx::Rect> box = boxOf(doc_.numbers(form.dict()["BBox"])); box && !hits(state.ctm.map(*box))) return 0;
    const Object own = doc_.at(form, "Resources");
    const read::Bytes code = doc_.bytes(form);
    Cut cut = contents(code, own.isDict() ? own : resources, state);
    if (!cut.changed) return 0;
    const Dict d = with(form.dict(), {{"Resources", cut.resources}, {"PieceInfo", {}}, {"Metadata", {}}, {"Ref", {}}, {"OPI", {}}, {"PS", {}}});
    return doc_.add(streamOf(d, cut.code));
}

/// A pattern that shows a few times on the page can be what holds a picture or
/// some text; one that repeats more often is decoration, and stays.
int Cutter::cutPattern(const Object& pattern, const gfx::Matrix& parent) {
    const std::optional<gfx::Rect> cell = boxOf(doc_.numbers(pattern.dict()["BBox"]));
    if (!pattern.isStream() || !cell || cell->empty()) return 0;
    const gfx::Matrix m = parent * matrixOf(doc_.numbers(pattern.dict()["Matrix"]));
    bool ok = false;
    const gfx::Rect seen = m.inverse(&ok).map(page_);
    if (!ok) return 0;
    const auto step = [&](const char* key, float other) {
        const float v = static_cast<float>(std::clamp(std::fabs(doc_.at(pattern, key).number()), 0.0, 1e9));
        return v > 0 ? v : other;
    };
    const float dx = step("XStep", cell->width()), dy = step("YStep", cell->height());
    const float x0 = std::floor((seen.left - cell->right) / dx) + 1, x1 = std::ceil((seen.right - cell->left) / dx);
    const float y0 = std::floor((seen.top - cell->bottom) / dy) + 1, y1 = std::ceil((seen.bottom - cell->top) / dy);
    if (!(x1 > x0) || !(y1 > y0) || (x1 - x0) * (y1 - y0) > 4) return 0;
    std::vector<gfx::Rect> boxes;   // as they lie on the cell itself
    for (float j = y0; j < y1; ++j)
        for (float i = x0; i < x1; ++i) {
            const gfx::Point by = m.mapVector({i * dx, j * dy});
            for (const gfx::Rect& b : boxes_) if (meet(m.map(*cell).offset(by.x, by.y), b)) boxes.push_back(b.offset(-by.x, -by.y));
        }
    if (boxes.empty()) return 0;
    std::swap(boxes, boxes_);
    State fresh;
    fresh.ctm = m;
    const Cut cut = contents(doc_.bytes(pattern), doc_.at(pattern, "Resources"), fresh);
    std::swap(boxes, boxes_);
    return cut.changed ? doc_.add(streamOf(with(pattern.dict(), {{"Resources", cut.resources}}), cut.code)) : 0;
}

void Cutter::picture(Run& r, const Object& o, const std::string& plain) {
    if (!hits(r.s.ctm.map(gfx::Rect{0, 0, 1, 1}))) {
        r.out += plain;
        return;
    }
    const int made = cutPicture(o, r.resources, r.s.ctm);
    if (made < 0) {
        r.out += plain;
        return;
    }
    ++cuts_;
    ++removed.pictures;
    if (!made) return;
    const std::string now = "BroX" + std::to_string(made);
    r.objects.made.add(now, refOf(made));
    r.objects.made.settle();
    r.out += "/" + now + " Do\n";
}

/// The picture with those pixels blank: its number, 0 when nothing is left of
/// it, -1 when none of them are in a box.
int Cutter::cutPicture(const Object& o, const Object& resources, const gfx::Matrix& ctm) {
    const gfx::Rect whole = ctm.map(gfx::Rect{0, 0, 1, 1});
    if (std::any_of(boxes_.begin(), boxes_.end(), [&](const gfx::Rect& b) { return b.contains(whole); })) return 0;
    const bool stencil = doc_.at(o, o.dict().has("ImageMask") ? "ImageMask" : "IM").boolean();
    const read::Picture p = read::loadImage(doc_, o, resources, {0, 0, 0, 1}, 1e9f, 1e9f);
    check();
    const uint8_t* from = p.image ? p.image->pixels() : nullptr;
    if (!from) {
        doc_.problem("a picture that reaches into what was redacted cannot be read, and is taken out whole");
        return 0;
    }
    const int w = p.image->width(), h = p.image->height();
    const size_t bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
    doc_.budget.take(bytes);
    check();
    std::vector<uint8_t> px(from, from + bytes);
    const gfx::Matrix place = ctm * gfx::Matrix{1.0f / static_cast<float>(w), 0, 0, -1.0f / static_cast<float>(h), 0, 1};
    bool ok = false, any = false, clear = stencil;
    const gfx::Matrix back = place.inverse(&ok);
    if (!ok) return 0;
    for (size_t i = 3; i < bytes && !clear; i += 4) clear = px[i] != 255;
    for (const gfx::Rect& b : boxes_) {
        // Every pixel that has a part in it.
        const gfx::Rect reach = b.outset((std::fabs(place.a) + std::fabs(place.c)) / 2, (std::fabs(place.b) + std::fabs(place.d)) / 2);
        const gfx::IRect r = back.map(reach).roundOut().intersect({0, 0, w, h});
        for (int y = r.top; y < r.bottom; ++y)
            for (int x = r.left; x < r.right; ++x) {
                const gfx::Point at = place.map(gfx::Point{static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f});
                if (!reach.contains(at.x, at.y)) continue;
                uint8_t* q = px.data() + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4;
                q[0] = q[1] = q[2] = 255;
                q[3] = clear ? 0 : 255;
                any = true;
            }
    }
    if (!any) return -1;
    if (stencil) {
        const size_t stride = (static_cast<size_t>(w) + 7) / 8;
        std::string rows(stride * static_cast<size_t>(h), '\0');
        for (size_t y = 0; y < static_cast<size_t>(h); ++y)
            for (size_t x = 0; x < static_cast<size_t>(w); ++x)
                if (px[4 * (y * static_cast<size_t>(w) + x) + 3] < 128) rows[y * stride + x / 8] = static_cast<char>(rows[y * stride + x / 8] | 0x80 >> (x & 7));   // 1 paints nothing
        return doc_.add(streamOf(with(Dict(), {{"Type", nameOf("XObject")}, {"Subtype", nameOf("Image")}, {"Width", intOf(w)}, {"Height", intOf(h)},
                                               {"ImageMask", Object::ofBool(true)}, {"BitsPerComponent", intOf(1)}}), rows));
    }
    const Object given = doc_.resolve(o.dict().has("Filter") ? o.dict()["Filter"] : o.dict()["F"]);
    const Object last = given.isArray() ? given.items().empty() ? Object() : doc_.resolve(given.items().back()) : given;
    const bool lossy = last.isName("DCTDecode") || last.isName("DCT") || last.isName("JPXDecode");
    return addPicture(doc_, px.data(), w, h, lossy);
}

} // namespace bro::pdf::edit
