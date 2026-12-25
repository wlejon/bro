// A plot read back into numbers: the labels along its axes give the scales, the
// ticks where exactly they hold, and its lines, marks and bars the values.

#include "pdf/read/vectors.h"
#include "util/from_chars.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>
#include <tuple>

namespace bro::pdf::read {

namespace {

using Scale = Chart::Axis::Scale;

/// "1,200", "−0.5", "45%", "$3.5", "2k", "10^3": the number it is, if it is one.
std::optional<double> numberOf(const std::string& text) {
    std::string s;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text.compare(i, 3, "\xE2\x88\x92") == 0 || text.compare(i, 3, "\xE2\x80\x93") == 0) {   // a minus sign, or a dash for one
            s += '-';
            i += 2;
        } else if (text.compare(i, 3, "\xE2\x82\xAC") == 0) {   // euro
            i += 2;
        } else if (text.compare(i, 2, "\xC2\xA3") == 0) {       // pound
            ++i;
        } else if (text[i] != '$' && text[i] != ' ') {
            s += text[i];
        }
    }
    double by = 1;
    if (!s.empty()) {
        const char last = s.back();
        if (last == '%') s.pop_back();
        else if (last == 'k' || last == 'K') by = 1e3, s.pop_back();
        else if (last == 'M') by = 1e6, s.pop_back();
        else if (last == 'B') by = 1e9, s.pop_back();
    }
    if (s.empty()) return std::nullopt;
    // A comma before three digits parts thousands; a lone one is a decimal point.
    if (const size_t comma = s.find(','); comma != std::string::npos) {
        bool thousands = true;
        for (size_t c = comma; c != std::string::npos; c = s.find(',', c + 1)) {
            size_t digits = 0;
            while (c + 1 + digits < s.size() && s[c + 1 + digits] >= '0' && s[c + 1 + digits] <= '9') ++digits;
            thousands = thousands && digits == 3;
        }
        if (thousands) std::erase(s, ',');
        else if (s.find(',', comma + 1) == std::string::npos && s.find('.') == std::string::npos) s[comma] = '.';
        else return std::nullopt;
    }
    const auto parsed = [](std::string_view v) -> std::optional<double> {
        if (!v.empty() && v[0] == '+') v.remove_prefix(1);
        double out = 0;
        const auto [end, error] = util::from_chars(v.data(), v.data() + v.size(), out);
        return error == std::errc() && end == v.data() + v.size() && std::isfinite(out) ? std::optional<double>(out) : std::nullopt;
    };
    if (const size_t power = s.find('^'); power != std::string::npos) {
        const std::optional<double> base = parsed(std::string_view(s).substr(0, power)), up = parsed(std::string_view(s).substr(power + 1));
        if (!base || !up || !(*base > 0) || std::fabs(*up) > 300) return std::nullopt;
        return std::pow(*base, *up);
    }
    const std::optional<double> v = parsed(s);
    return v ? std::optional<double>(*v * by) : std::nullopt;
}

struct Label {
    std::string text;
    gfx::Rect box;
    double value = 0;
};

/// Where the labels say their values are: value, or its logarithm, = a + b * place.
struct Fit {
    Scale scale = Scale::None;
    double a = 0, b = 0;
    double at(double place) const {
        const double v = a + b * place;
        return scale == Scale::Log ? std::pow(10.0, v) : v;
    }
};

Fit fitOf(const std::vector<std::pair<double, double>>& points) {   // place, value
    const auto line = [&](bool log) {
        Fit f;
        double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0, low = 1e300, high = -1e300;
        for (const auto& [p, value] : points) {
            if (log && !(value > 0)) return f;
            const double v = log ? std::log10(value) : value;
            n += 1, sx += p, sy += v, sxx += p * p, sxy += p * v;
            low = std::min(low, v), high = std::max(high, v);
        }
        const double d = n * sxx - sx * sx;
        if (!(high > low) || !(d > 1e-6)) return f;
        f.b = (n * sxy - sx * sy) / d;
        f.a = (sy - f.b * sx) / n;
        for (const auto& [p, value] : points)
            if (std::fabs(f.a + f.b * p - (log ? std::log10(value) : value)) > 0.02 * (high - low)) return f;
        f.scale = log ? Scale::Log : Scale::Linear;
        return f;
    };
    const Fit plain = line(false);
    // Two points lie on any line.
    return plain.scale != Scale::None || points.size() < 3 ? plain : line(true);
}

/// Labels in a row or a column, and what they measure.
struct Ruler {
    std::vector<Label> labels;
    Fit fit;
    gfx::Rect box;
};

class Reader {
public:
    Reader(const Vectors& page, const PageText& text, const gfx::Rect& box) : page_(page), text_(text), box_(box.outset(3, 3)) {}

    std::optional<Chart> read() {
        gather();
        if (!axes()) return std::nullopt;
        shapes();
        bars();
        points();
        lines();
        legend();
        titles();
        std::erase_if(series_, [](const Found& f) { return f.sample || f.places.empty(); });
        if (series_.empty()) return std::nullopt;
        for (Found& f : series_) {
            Chart::Series s;
            s.kind = f.kind;
            s.name = f.name;
            s.color = f.color;
            for (const gfx::Point& p : f.places) s.values.push_back({valueOf(x_, chart_.x, p.x, true), valueOf(y_, chart_.y, p.y, false)});
            chart_.series.push_back(std::move(s));
        }
        return std::move(chart_);
    }

private:
    struct Shape {
        std::vector<gfx::Point> points;   // the ends of its segments, in points
        gfx::Rect box;
        gfx::Color color;
        float width = 0;                  // of its line; 0 when it is filled
        bool closed = false, rectangle = false, used = false;
    };
    struct Found {
        Chart::Series::Kind kind;
        gfx::Color color;
        std::vector<gfx::Point> places;
        std::string name;
        bool sample = false;              // only the legend's
    };

    void gather() {
        // Words close together on a line are one label.
        std::vector<const Word*> words;
        for (const Word& w : text_.words) if (!w.hidden && box_.contains(w.box.center().x, w.box.center().y)) words.push_back(&w);
        for (const Word* w : words) {
            if (std::fabs(w->angle) > 45) {
                upright_.push_back({w->text, w->box, 0});
                continue;
            }
            Label* before = level_.empty() ? nullptr : &level_.back();
            if (before && std::fabs(before->box.center().y - w->box.center().y) < w->size * 0.3f && w->box.left >= before->box.right - 1 && w->box.left - before->box.right < w->size * 0.45f &&
                !(numberOf(before->text) && numberOf(w->text))) {
                before->text += ' ' + w->text;
                before->box = before->box.join(w->box);
            } else if (before && w->size < 0.85f * before->box.height() && std::fabs(w->box.left - before->box.right) < w->size * 0.4f && w->box.center().y < before->box.center().y &&
                       w->box.bottom > before->box.top && before->text == "10" && numberOf(w->text)) {
                before->text += '^' + w->text;   // a power, raised
            } else {
                level_.push_back({w->text, w->box, 0});
            }
        }
    }

    /// The labels of `all` that make the best row (or column) of numbers.
    std::vector<Ruler> rulers(bool across) const {
        std::vector<Ruler> out;
        std::vector<Label> numbers;
        for (const Label& l : level_) if (const std::optional<double> v = numberOf(l.text)) numbers.push_back({l.text, l.box, *v});
        const auto line = [&](const gfx::Rect& r, int how) { return across ? r.center().y : how == 0 ? r.right : how == 1 ? r.left : r.center().x; };
        for (int how = 0; how < (across ? 1 : 3); ++how)
            for (const Label& seed : numbers) {
                Ruler r;
                for (const Label& l : numbers) if (std::fabs(line(l.box, how) - line(seed.box, how)) < 1.5f) r.labels.push_back(l);
                if (r.labels.size() < 2) continue;
                std::sort(r.labels.begin(), r.labels.end(), [&](const Label& a, const Label& b) { return across ? a.box.left < b.box.left : a.box.top < b.box.top; });
                r.fit = fitOf(places(r.labels, across));
                if (r.fit.scale == Scale::None) continue;
                for (const Label& l : r.labels) r.box = r.box.join(l.box);
                if (std::none_of(out.begin(), out.end(), [&](const Ruler& o) { return o.box == r.box; })) out.push_back(std::move(r));
            }
        return out;
    }

    /// Where each label holds: at its tick, where each of them has one.
    std::vector<std::pair<double, double>> places(const std::vector<Label>& labels, bool across) const {
        std::vector<std::pair<double, double>> middle, tick;
        for (const Label& l : labels) {
            const float at = across ? l.box.center().x : l.box.center().y;
            middle.emplace_back(at, l.value);
            float best = across ? std::min(6.0f, l.box.width() / 2 + 1) : l.box.height() / 2;
            std::optional<float> found;
            for (const Vectors::Item& i : page_.items) {
                if (i.kind != Vectors::Item::Kind::Path || !i.stroke || i.path.points().size() < 2 || i.path.points().size() > 400) continue;
                size_t k = 0;
                gfx::Point from;
                for (const gfx::Path::Verb v : i.path.verbs()) {
                    if (v == gfx::Path::Verb::Close) continue;
                    if (v == gfx::Path::Verb::Quad || v == gfx::Path::Verb::Cubic) break;
                    const gfx::Point to = i.place.map(i.path.points()[k++]);
                    if (v == gfx::Path::Verb::Line) {
                        const float along = across ? std::fabs(to.x - from.x) : std::fabs(to.y - from.y), out = across ? std::fabs(to.y - from.y) : std::fabs(to.x - from.x);
                        // It begins or ends beside the label.
                        const float off = across ? std::min(std::fabs(from.y - l.box.top), std::fabs(to.y - l.box.top)) : std::min({std::fabs(from.x - l.box.right), std::fabs(to.x - l.box.right), std::fabs(from.x - l.box.left), std::fabs(to.x - l.box.left)});
                        const float d = std::fabs((across ? to.x : to.y) - at);
                        if (along < 0.1f && out > 1 && off < 14 && d < best) best = d, found = across ? to.x : to.y;
                    }
                    from = to;
                }
            }
            if (found) tick.emplace_back(*found, l.value);
        }
        return tick.size() == middle.size() ? tick : middle;
    }

    bool axes() {
        const std::vector<Ruler> rows = rulers(true), columns = rulers(false);
        // The row is below the column, or above it, and reaches beside it.
        float best = 0;
        for (const Ruler& r : rows)
            for (const Ruler& c : columns) {
                const float wide = r.box.width(), high = c.box.height();
                const bool below = r.box.center().y > c.box.bottom - high * 0.1f - 2, above = r.box.center().y < c.box.top + high * 0.1f + 2;
                const bool beside = c.box.right < r.box.left + wide * 0.15f + 10 || c.box.left > r.box.right - wide * 0.15f - 10;
                if (!(below || above) || !beside || wide < 20 || high < 20 || wide * high <= best) continue;
                best = wide * high;
                x_ = r;
                y_ = c;
            }
        if (best <= 0) {   // numbers one way, and names the other
            const Ruler* column = nullptr;
            for (const Ruler& c : columns) if (c.box.height() > 20 && (!column || c.box.height() > column->box.height())) column = &c;
            if (column) {
                y_ = *column;
                if (names(true)) best = 1;
            }
            if (best <= 0) {
                y_ = {};
                const Ruler* row = nullptr;
                for (const Ruler& r : rows) if (r.box.width() > 20 && (!row || r.box.width() > row->box.width())) row = &r;
                if (!row) return false;
                x_ = *row;
                if (!names(false)) return false;
            }
        }
        describe(x_, chart_.x);
        describe(y_, chart_.y);
        // The plot is between the labels: as far as the lines and marks beside them reach.
        plot_ = box_;
        if (x_.box.center().y > y_.box.center().y) plot_.bottom = std::min(plot_.bottom, x_.box.top);
        else plot_.top = std::max(plot_.top, x_.box.bottom);
        if (y_.box.center().x < x_.box.center().x) plot_.left = std::max(plot_.left, y_.box.right);
        else plot_.right = std::min(plot_.right, y_.box.left);
        return !plot_.empty();
    }

    /// The other axis has names: labels in a row under the plot, or in a column beside it.
    bool names(bool across) {
        const Ruler& other = across ? y_ : x_;
        std::vector<Label> best;
        for (const Label& seed : level_) {
            const auto line = [&](const gfx::Rect& r, int how) { return across ? r.top : how ? r.left : r.right; };
            for (int how = 0; how < (across ? 1 : 2); ++how) {
                std::vector<Label> some;
                for (const Label& l : level_) {
                    if (std::fabs(line(l.box, how) - line(seed.box, how)) > 1.5f) continue;
                    const bool out = across ? l.box.center().y > other.box.bottom - 2 && l.box.left > other.box.right - 2
                                            : l.box.center().x < other.box.left + 2 && l.box.bottom < other.box.top + 2;
                    if (out) some.push_back(l);
                }
                if (some.size() > best.size()) best = std::move(some);
            }
        }
        if (best.size() < 2) return false;
        std::sort(best.begin(), best.end(), [&](const Label& a, const Label& b) { return across ? a.box.left < b.box.left : a.box.top < b.box.top; });
        Ruler& r = across ? x_ : y_;
        r = {};
        r.labels = std::move(best);
        for (const Label& l : r.labels) r.box = r.box.join(l.box);
        r.fit.scale = Scale::Names;
        return true;
    }

    static void describe(const Ruler& r, Chart::Axis& axis) {
        axis.scale = r.fit.scale;
        if (axis.scale == Scale::Names) {
            for (const Label& l : r.labels) axis.names.push_back(l.text);
            axis.to = static_cast<double>(axis.names.size()) - 1;
            return;
        }
        const auto [low, high] = std::minmax_element(r.labels.begin(), r.labels.end(), [](const Label& a, const Label& b) { return a.value < b.value; });
        axis.from = low->value;
        axis.to = high->value;
    }

    static double valueOf(const Ruler& r, const Chart::Axis& axis, float at, bool across) {
        if (axis.scale == Scale::Names) {
            size_t nearest = 0;
            float least = 1e9f;
            for (size_t i = 0; i < r.labels.size(); ++i) {
                const gfx::Point c = r.labels[i].box.center();
                if (const float d = std::fabs((across ? c.x : c.y) - at); d < least) least = d, nearest = i;
            }
            return static_cast<double>(nearest);
        }
        const double v = r.fit.at(at);
        // No more digits than the drawing has: a hundredth of a point.
        const double step = std::fabs(r.fit.at(at + 0.01) - v);
        if (!(step > 0) || !std::isfinite(v)) return v;
        const double unit = std::pow(10.0, std::floor(std::log10(step)));
        return unit > 0 ? unit >= 1 ? std::round(v / unit) * unit : std::round(v * std::round(1 / unit)) / std::round(1 / unit) : v;
    }

    /// The painted paths about the plot, contour by contour.
    void shapes() {
        for (const Vectors::Item& i : page_.items) {
            if (i.kind != Vectors::Item::Kind::Path || i.shader || i.color.a < 0.05f || shapes_.size() > 200'000) continue;
            if (std::min({i.color.r, i.color.g, i.color.b}) > 0.98f) continue;   // paper
            const std::span<const gfx::Point> p = i.path.points();
            size_t k = 0;
            Shape s;
            bool curved = false;
            const auto finish = [&] {
                if (s.points.size() >= 2 && s.box.finite() && box_.contains(s.box.center().x, s.box.center().y)) {
                    if (s.closed || !i.stroke)
                        if (s.points.size() > 2 && (s.points.front() - s.points.back()).length() < 0.05f) s.points.pop_back();
                    s.rectangle = !curved && s.points.size() == 4 && isLevel(s.points);
                    s.color = i.color;
                    s.color.a = 1;
                    s.width = i.stroke ? std::max(0.1f, i.stroke->width * i.place.meanScale()) : 0;
                    shapes_.push_back(s);
                }
                s = {};
                curved = false;
            };
            for (const gfx::Path::Verb v : i.path.verbs()) {
                if (v == gfx::Path::Verb::Close) {
                    s.closed = true;
                    continue;
                }
                if (v == gfx::Path::Verb::Move) finish();
                if (v == gfx::Path::Verb::Quad) k += 1, curved = true;
                if (v == gfx::Path::Verb::Cubic) k += 2, curved = true;
                const gfx::Point q = i.place.map(p[k++]);
                s.box = s.points.empty() ? gfx::Rect{q.x, q.y, q.x, q.y} : gfx::Rect{std::min(s.box.left, q.x), std::min(s.box.top, q.y), std::max(s.box.right, q.x), std::max(s.box.bottom, q.y)};
                s.points.push_back(q);
            }
            finish();
        }
    }
    static bool isLevel(const std::vector<gfx::Point>& p) {
        for (size_t i = 0; i < p.size(); ++i) {
            const gfx::Point d = p[(i + 1) % p.size()] - p[i];
            if (std::fabs(d.x) > 0.05f && std::fabs(d.y) > 0.05f) return false;
        }
        return true;
    }
    bool inPlot(const gfx::Rect& r) const { return plot_.outset(2, 2).contains(r); }

    static std::tuple<int, int, int> keyOf(const gfx::Color& c) {
        const auto byte = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255)); };
        return {byte(c.r), byte(c.g), byte(c.b)};
    }
    Found& add(Chart::Series::Kind kind, const gfx::Color& color) {
        series_.push_back({kind, color, {}, {}, false});
        return series_.back();
    }

    /// Filled boxes of one colour that stand on one line.
    void bars() {
        const bool lying = chart_.y.scale == Scale::Names;
        std::map<std::tuple<int, int, int>, std::vector<Shape*>> all;
        for (Shape& s : shapes_)
            if (s.rectangle && !s.width && inPlot(s.box) && std::max(s.box.width(), s.box.height()) > 0.2f && s.box.width() * s.box.height() < 0.6f * plot_.width() * plot_.height()) all[keyOf(s.color)].push_back(&s);
        // The line they stand on is the one most of them share, of all the colours: 0 where the axis has it.
        const auto foot = [&](const Shape& s) { return lying ? s.box.left : s.box.bottom; };
        const auto head = [&](const Shape& s) { return lying ? s.box.right : s.box.top; };
        std::map<int, int> feet;
        for (const auto& [color, some] : all) for (const Shape* s : some) {
            ++feet[static_cast<int>(std::lround(foot(*s) * 2))];
            ++feet[static_cast<int>(std::lround(head(*s) * 2))];
        }
        int most = 0;
        float base = 0;
        for (const auto& [at, n] : feet) if (n > most) most = n, base = static_cast<float>(at) / 2;
        if (most < 2) return;
        for (auto& [color, some] : all) {
            std::vector<Shape*> standing;
            for (Shape* s : some) if (std::fabs(foot(*s) - base) < 0.6f || std::fabs(head(*s) - base) < 0.6f) standing.push_back(s);
            // A few squares alike are marks.
            if (standing.empty() || (standing.size() < 2 && chart_.x.scale != Scale::Names && !lying)) continue;
            std::sort(standing.begin(), standing.end(), [&](const Shape* a, const Shape* b) { return lying ? a->box.top < b->box.top : a->box.left < b->box.left; });
            Found& f = add(Chart::Series::Kind::Bars, standing[0]->color);
            for (Shape* s : standing) {
                s->used = true;
                const float end = std::fabs(foot(*s) - base) < 0.6f ? head(*s) : foot(*s);
                f.places.push_back(lying ? gfx::Point{end, s->box.center().y} : gfx::Point{s->box.center().x, end});
            }
        }
    }

    /// Small shapes of one colour and size.
    void points() {
        std::map<std::tuple<int, int, int, int, int>, std::vector<Shape*>> all;
        for (Shape& s : shapes_) {
            const float w = s.box.width(), h = s.box.height();
            if (s.used || !inPlot(s.box) || w > 14 || h > 14 || w < 0.8f || h < 0.8f || (s.width && !s.closed && s.points.size() < 5)) continue;
            const auto [r, g, b] = keyOf(s.color);
            all[{r, g, b, static_cast<int>(std::lround(w * 2)), static_cast<int>(std::lround(h * 2))}].push_back(&s);
        }
        for (auto& [key, some] : all) {
            if (some.size() < 3) continue;
            std::vector<gfx::Point> at;
            for (Shape* s : some) {
                s->used = true;
                const gfx::Point c = s->box.center();
                // Its filling and its edge are one mark.
                if (at.empty() || (at.back() - c).length() > 0.05f) at.push_back(c);
            }
            // An edge of another colour around marks that are there already.
            if (std::any_of(series_.begin(), series_.end(), [&](const Found& f) { return f.kind == Chart::Series::Kind::Points && f.places.size() == at.size() && (f.places[0] - at[0]).length() < 0.1f; })) continue;
            add(Chart::Series::Kind::Points, some[0]->color).places = std::move(at);
        }
    }

    /// Lines of three points and more, those drawn piece by piece put together.
    void lines() {
        std::vector<Found> found;
        std::map<std::tuple<int, int, int>, size_t> last;   // the line of a colour that may go on
        for (Shape& s : shapes_) {
            if (s.used || !s.width || s.closed || !inPlot(s.box)) continue;
            const auto key = keyOf(s.color);
            if (const auto it = last.find(key); it != last.end() && (found[it->second].places.back() - s.points.front()).length() < 0.05f) {
                std::vector<gfx::Point>& p = found[it->second].places;
                p.insert(p.end(), s.points.begin() + 1, s.points.end());
                continue;
            }
            last[key] = found.size();
            found.push_back({Chart::Series::Kind::Line, s.color, s.points, {}, false});
        }
        for (Found& f : found) {
            gfx::Rect r{f.places[0].x, f.places[0].y, f.places[0].x, f.places[0].y};
            bool slanted = false;
            for (size_t i = 0; i < f.places.size(); ++i) {
                const gfx::Point& p = f.places[i];
                r = {std::min(r.left, p.x), std::min(r.top, p.y), std::max(r.right, p.x), std::max(r.bottom, p.y)};
                slanted = slanted || (i && std::fabs(p.x - f.places[i - 1].x) > 0.05f && std::fabs(p.y - f.places[i - 1].y) > 0.05f);
            }
            // The frame, the grid, ticks and error bars are level and upright; a flat line of many points is none of them.
            if (f.places.size() < 3 && !(slanted && r.width() > 0.2f * plot_.width())) continue;
            if (!slanted && f.places.size() < 6) continue;
            if (r.width() < 0.05f * plot_.width() && r.height() < 0.05f * plot_.height()) continue;
            // Marks on the line's own points say the same.
            for (Found& m : series_) {
                if (m.kind != Chart::Series::Kind::Points || keyOf(m.color) != keyOf(f.color)) continue;
                const size_t on = static_cast<size_t>(std::count_if(m.places.begin(), m.places.end(), [&](const gfx::Point& p) {
                    return std::any_of(f.places.begin(), f.places.end(), [&](const gfx::Point& q) { return (p - q).length() < 0.6f; });
                }));
                if (on * 10 >= m.places.size() * 9) m.places.clear();
            }
            series_.push_back(std::move(f));
        }
    }

    /// Names beside a short piece of a series, in its colour.
    void legend() {
        for (const Label& l : level_) {
            if (numberOf(l.text) && std::any_of(y_.labels.begin(), y_.labels.end(), [&](const Label& o) { return o.box == l.box; })) continue;
            const Shape* sample = nullptr;
            for (const Shape& s : shapes_) {
                const float gap = l.box.left - s.box.right;
                if (gap < 0 || gap > 14 || s.box.width() > 50 || s.box.height() > l.box.height() * 1.6f || std::fabs(s.box.center().y - l.box.center().y) > l.box.height() * 0.45f) continue;
                if (!sample || s.box.width() > sample->box.width()) sample = &s;
            }
            if (!sample) continue;
            const auto key = keyOf(sample->color);
            const gfx::Rect at = sample->box.outset(1, 1);
            for (Found& f : series_) {
                if (keyOf(f.color) != key) continue;
                // The sample itself was taken for a mark or a bar.
                std::erase_if(f.places, [&](const gfx::Point& p) { return at.contains(p.x, p.y) && f.kind != Chart::Series::Kind::Line; });
                if (f.name.empty()) f.name = l.text;
            }
        }
        for (Found& f : series_) f.sample = f.places.empty();
    }

    void titles() {
        // The line of words beyond the labels, about the middle of the axis.
        const float middle = plot_.center().x;
        const Label* below = nullptr;
        const bool under = x_.box.center().y > plot_.center().y;
        std::string joined;
        for (const Label& l : level_) {
            const float away = under ? l.box.top - x_.box.bottom : x_.box.top - l.box.bottom;
            if (away < -2 || away > 24) continue;
            if (!below || std::fabs(l.box.center().x - middle) < std::fabs(below->box.center().x - middle)) below = &l;
        }
        if (below) {
            for (const Label& l : level_) if (std::fabs(l.box.center().y - below->box.center().y) < 2) joined += (joined.empty() ? "" : " ") + l.text;
            chart_.x.title = joined;
        }
        // Beside the other one it runs upwards.
        const bool left = y_.box.center().x < plot_.center().x;
        std::vector<Label> beside;
        for (const Label& l : upright_) if (left ? l.box.center().x < y_.box.left + 1 : l.box.center().x > y_.box.right - 1) beside.push_back(l);
        std::sort(beside.begin(), beside.end(), [](const Label& a, const Label& b) { return a.box.top > b.box.top; });
        for (const Label& l : beside) chart_.y.title += (chart_.y.title.empty() ? "" : " ") + l.text;
    }

    const Vectors& page_;
    const PageText& text_;
    gfx::Rect box_, plot_;
    std::vector<Label> level_, upright_;
    Ruler x_, y_;
    std::vector<Shape> shapes_;
    std::vector<Found> series_;
    Chart chart_;
};

} // namespace

std::optional<Chart> chartOf(const Vectors& page, const PageText& text, const gfx::Rect& box) {
    return Reader(page, text, box).read();
}

} // namespace bro::pdf::read
