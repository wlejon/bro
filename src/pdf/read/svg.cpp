// A part of a page as an SVG file.

#include "pdf/read/vectors.h"

#include "broimage/encode.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <map>
#include <span>
#include <utility>

namespace bro::pdf::read {

namespace {

void put(std::string& out, float v) {
    char buf[64];
    // Thousandths of a point are finer than any print; small factors keep their digits.
    const float a = std::fabs(v), r = a >= 1 ? std::round(std::clamp(v, -1e9f, 1e9f) * 1000) / 1000 : v;
    out.append(buf, std::to_chars(buf, buf + sizeof buf, a > 1e-7f ? r : 0.0f, std::chars_format::fixed).ptr);
}

void attribute(std::string& out, const char* name, float v) {
    out += ' ';
    out += name;
    out += "=\"";
    put(out, v);
    out += '"';
}

std::string safe(std::string_view s) {
    std::string out;
    for (const char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else if (static_cast<unsigned char>(c) >= 0x20) out += c;
        else out += ' ';
    }
    return out;
}

std::string hex(const gfx::Color& c) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out = "#";
    for (const float v : {c.r, c.g, c.b}) {
        const int b = static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255 + 0.5f);
        out += kDigits[b >> 4];
        out += kDigits[b & 15];
    }
    return out;
}

std::string transform(const char* name, const gfx::Matrix& m) {
    if (m.isIdentity()) return {};
    std::string out = std::string(" ") + name + "=\"matrix(";
    bool first = true;
    for (const float v : {m.a, m.b, m.c, m.d, m.e, m.f}) {
        if (!first) out += ' ';
        first = false;
        put(out, v);
    }
    return out + ")\"";
}

std::string data(const gfx::Path& p) {
    std::string out;
    size_t at = 0;
    for (const gfx::Path::Verb v : p.verbs()) {
        static constexpr std::array<std::pair<char, size_t>, 5> kVerbs{{{'M', 1}, {'L', 1}, {'Q', 2}, {'C', 3}, {'Z', 0}}};
        const auto [letter, n] = kVerbs[static_cast<size_t>(v)];
        out += letter;
        for (size_t i = 0; i < n; ++i, ++at) {
            if (i) out += ' ';
            put(out, p.points()[at].x);
            out += ' ';
            put(out, p.points()[at].y);
        }
    }
    return out;
}

const char* nameOf(gfx::Blend b) {
    using B = gfx::Blend;
    switch (b) {
    case B::Multiply: return "multiply";
    case B::Screen: return "screen";
    case B::Overlay: return "overlay";
    case B::Darken: return "darken";
    case B::Lighten: return "lighten";
    case B::ColorDodge: return "color-dodge";
    case B::ColorBurn: return "color-burn";
    case B::HardLight: return "hard-light";
    case B::SoftLight: return "soft-light";
    case B::Difference: return "difference";
    case B::Exclusion: return "exclusion";
    case B::Hue: return "hue";
    case B::Saturation: return "saturation";
    case B::Color: return "color";
    case B::Luminosity: return "luminosity";
    default: return nullptr;
    }
}

/// "ABCDEF+TimesNewRomanPS-BoldMT" as families to try.
std::string families(const std::string& font) {
    std::string name = font.size() > 7 && font[6] == '+' ? font.substr(7) : font;
    const std::string lower = [&] {
        std::string s = name;
        for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        return s;
    }();
    const auto has = [&](const char* s) { return lower.find(s) != std::string::npos; };
    if (const size_t cut = name.find_first_of("-,"); cut != std::string::npos && cut) name.resize(cut);
    std::string out = "'";
    for (const char c : name) if (c != '\'' && c != '\\') out += c;
    out += "', ";
    if (has("cour") || has("mono") || has("consol") || has("cmtt")) return out + "'Courier New', monospace";
    if (has("times") || has("roman") || has("serif") || has("georgia") || has("garamond") || has("cmr") || has("cmmi") || has("cmbx") || has("nimbusrom"))
        if (!has("sans")) return out + "'Times New Roman', serif";
    return out + "Arial, sans-serif";
}

class Writer {
public:
    Writer(const Vectors& page, const gfx::Rect& box) : page_(page), box_(box) {}

    std::string write(std::string_view title) {
        std::vector<size_t> open;   // where each group began, in case nothing comes of it
        for (const Vectors::Item& i : page_.items) {
            if (i.kind == Vectors::Item::Kind::Open) {
                open.push_back(body_.size());
                body_ += "<g" + mixed(i) + opacity("opacity", i.color.a) + ">\n";
                began_.push_back(body_.size());
            } else if (i.kind == Vectors::Item::Kind::Close) {
                if (open.empty()) continue;
                if (body_.size() == began_.back()) body_.resize(open.back());
                else body_ += "</g>\n";
                open.pop_back();
                began_.pop_back();
            } else if (seen(i)) {
                item(i);
            }
        }
        for (; !open.empty(); open.pop_back()) body_ += "</g>\n";

        std::string out = "<svg xmlns=\"http://www.w3.org/2000/svg\"";
        attribute(out, "width", box_.width());
        attribute(out, "height", box_.height());
        out += " viewBox=\"";
        put(out, box_.left);
        out += ' ';
        put(out, box_.top);
        out += ' ';
        put(out, box_.width());
        out += ' ';
        put(out, box_.height());
        out += "\">\n";
        if (!title.empty()) out += "<title>" + safe(title) + "</title>\n";
        if (!defs_.empty()) out += "<defs>\n" + defs_ + "</defs>\n";
        return out + body_ + "</svg>\n";
    }

private:
    static std::string opacity(const char* name, float a) {
        std::string out;
        if (a < 0.999f) attribute(out, name, std::max(a, 0.0f));
        return out;
    }

    bool seen(const Vectors::Item& i) const {
        gfx::Rect r;
        if (i.kind == Vectors::Item::Kind::Path) r = i.path.bounds();
        else if (i.kind == Vectors::Item::Kind::Text) r = {0, -i.size, i.width, i.size * 0.3f};
        else r = {0, 0, static_cast<float>(i.image->width()), static_cast<float>(i.image->height())};
        r = i.place.map(r);
        const float wide = i.stroke ? i.stroke->width * i.place.maxScale() / 2 : 0;
        r = r.outset(wide + 0.01f, wide + 0.01f);   // so that a level line is not nothing
        if (!r.finite()) return false;
        for (int c = i.clip; c >= 0; c = page_.clips[static_cast<size_t>(c)].outer) r = r.intersect(page_.clips[static_cast<size_t>(c)].path.bounds().outset(0.01f, 0.01f));
        return !r.intersect(box_).empty();
    }

    /// How something is put on what is below it, but for its opacity.
    std::string mixed(const Vectors::Item& i) {
        std::string out;
        if (const int c = clip(i.clip); c >= 0) out += " clip-path=\"url(#c" + std::to_string(c) + ")\"";
        if (i.mask >= 0) out += " mask=\"url(#m" + std::to_string(mask(i.mask)) + ")\"";
        if (const char* const blend = nameOf(i.blend)) out += std::string(" style=\"mix-blend-mode:") + blend + "\"";
        return out;
    }

    /// The clip as it is written, or -1 where it leaves all of the picture.
    int clip(int of) {
        if (of < 0) return -1;
        if (const auto it = clips_.find(of); it != clips_.end()) return it->second;
        std::vector<int> chain;   // from the inside out; as deep as contents can nest
        for (int c = of; c >= 0 && !clips_.contains(c); c = page_.clips[static_cast<size_t>(c)].outer) chain.push_back(c);
        for (size_t k = chain.size(); k-- > 0;) {
            const Vectors::Clip& c = page_.clips[static_cast<size_t>(chain[k])];
            const int outer = c.outer < 0 ? -1 : clips_[c.outer];
            int number = outer;
            if (!leavesAll(c.path)) {
                number = static_cast<int>(written_++);
                defs_ += "<clipPath id=\"c" + std::to_string(number) + "\"" + (outer >= 0 ? " clip-path=\"url(#c" + std::to_string(outer) + ")\"" : "") + "><path d=\"" + data(c.path) + "\"" +
                         (c.path.rule == gfx::FillRule::EvenOdd ? " clip-rule=\"evenodd\"" : "") + "/></clipPath>\n";
            }
            clips_[chain[k]] = number;
        }
        return clips_[of];
    }
    bool leavesAll(const gfx::Path& p) const {
        const std::span<const gfx::Point> q = p.points();
        if (q.size() < 4 || q.size() > 5 || !p.bounds().contains(box_)) return false;
        for (size_t i = 1; i < q.size(); ++i) if (std::fabs(q[i].x - q[i - 1].x) > 0.01f && std::fabs(q[i].y - q[i - 1].y) > 0.01f) return false;
        return std::none_of(p.verbs().begin(), p.verbs().end(), [](gfx::Path::Verb v) { return v == gfx::Path::Verb::Quad || v == gfx::Path::Verb::Cubic; });
    }

    int mask(int of) {
        if (const auto it = masks_.find(of); it != masks_.end()) return it->second;
        const Vectors::Mask& m = page_.masks[static_cast<size_t>(of)];
        const int number = static_cast<int>(masks_.size());
        defs_ += "<mask id=\"m" + std::to_string(number) + "\" maskUnits=\"userSpaceOnUse\"";
        attribute(defs_, "x", box_.left);
        attribute(defs_, "y", box_.top);
        attribute(defs_, "width", box_.width());
        attribute(defs_, "height", box_.height());
        defs_ += " style=\"mask-type:alpha\">" + picture(*m.image, m.place, "") + "</mask>\n";
        masks_[of] = number;
        return number;
    }

    static std::string picture(const gfx::Image& image, const gfx::Matrix& place, const std::string& more) {
        const uint8_t* px = image.pixels();
        if (!px) return {};
        std::vector<uint8_t> plain, file;
        if (image.premultiplied()) {
            plain.resize(static_cast<size_t>(image.width()) * static_cast<size_t>(image.height()) * 4);
            gfx::unpremultiply(px, plain.data(), plain.size() / 4);
            px = plain.data();
        }
        if (!broimage::encode_png_memory(file, px, image.width(), image.height(), 4)) return {};
        std::string out = "<image";
        attribute(out, "width", static_cast<float>(image.width()));
        attribute(out, "height", static_cast<float>(image.height()));
        out += " preserveAspectRatio=\"none\"" + transform("transform", place) + more;
        return out + " href=\"data:image/png;base64," + util::base64Encode(file.data(), file.size()) + "\"/>";
    }

    /// A gradient or a pattern in the space that `space` leads from to points.
    std::string shader(const gfx::Shader& s, const gfx::Matrix& space) {
        const std::string id = "p" + std::to_string(paints_++);
        const gfx::Matrix local = space * s.local;
        if (s.kind == gfx::Shader::Kind::Image) {
            if (!s.image) return "none";
            // One that does not repeat is as large as what it fills: its next copy is out of sight.
            defs_ += "<pattern id=\"" + id + "\" patternUnits=\"userSpaceOnUse\"";
            attribute(defs_, "width", static_cast<float>(s.image->width()));
            attribute(defs_, "height", static_cast<float>(s.image->height()));
            defs_ += transform("patternTransform", local) + ">" + picture(*s.image, {}, "") + "</pattern>\n";
            return "url(#" + id + ")";
        }
        const bool round = s.kind != gfx::Shader::Kind::Linear;
        defs_ += round ? "<radialGradient" : "<linearGradient";
        defs_ += " id=\"" + id + "\" gradientUnits=\"userSpaceOnUse\"";
        if (round) {
            // From the circle p0, r0 to p1, r1: SVG's goes from the focus to the outer one.
            const bool inward = s.r0 > s.r1;
            attribute(defs_, "cx", inward ? s.p0.x : s.p1.x);
            attribute(defs_, "cy", inward ? s.p0.y : s.p1.y);
            attribute(defs_, "r", std::max(s.r0, s.r1));
            attribute(defs_, "fx", inward ? s.p1.x : s.p0.x);
            attribute(defs_, "fy", inward ? s.p1.y : s.p0.y);
            attribute(defs_, "fr", std::min(s.r0, s.r1));
        } else {
            attribute(defs_, "x1", s.p0.x);
            attribute(defs_, "y1", s.p0.y);
            attribute(defs_, "x2", s.p1.x);
            attribute(defs_, "y2", s.p1.y);
        }
        defs_ += transform("gradientTransform", local) + ">";
        const bool turned = round && s.r0 > s.r1;
        std::vector<gfx::GradientStop> stops = s.stops;
        if (turned) {
            std::reverse(stops.begin(), stops.end());
            for (gfx::GradientStop& g : stops) g.at = 1 - g.at;
        }
        for (size_t i = 0; i < stops.size(); ++i) {
            // Those that say the same as both their neighbours say nothing.
            if (i && i + 1 < stops.size() && stops[i].color == stops[i - 1].color && stops[i].color == stops[i + 1].color) continue;
            defs_ += "<stop";
            attribute(defs_, "offset", stops[i].at);
            defs_ += " stop-color=\"" + hex(stops[i].color) + "\"" + opacity("stop-opacity", stops[i].color.a) + "/>";
        }
        defs_ += round ? "</radialGradient>\n" : "</linearGradient>\n";
        return "url(#" + id + ")";
    }

    void item(const Vectors::Item& i) {
        if (i.kind == Vectors::Item::Kind::Picture) {
            body_ += picture(*i.image, i.place, "");
            // What it is mixed by is in points, its pixels are not.
            const std::string how = mixed(i) + opacity("opacity", i.color.a);
            if (!how.empty()) {
                const size_t at = body_.rfind("<image");
                if (at != std::string::npos) {
                    body_.insert(at, "<g" + how + ">");
                    body_ += "</g>";
                }
            }
            body_ += '\n';
            return;
        }
        if (i.kind == Vectors::Item::Kind::Text) {
            const std::string how = mixed(i);
            if (!how.empty()) body_ += "<g" + how + ">";
            body_ += "<text" + transform("transform", i.place);
            attribute(body_, "font-size", i.size);
            body_ += " font-family=\"" + safe(families(i.font)) + "\"";
            if (i.bold) body_ += " font-weight=\"bold\"";
            if (i.italic) body_ += " font-style=\"italic\"";
            if (i.width > 0) {
                attribute(body_, "textLength", i.width);
                body_ += " lengthAdjust=\"spacingAndGlyphs\"";
            }
            body_ += " fill=\"" + hex(i.color) + "\"" + opacity("fill-opacity", i.color.a) + " xml:space=\"preserve\">" + safe(i.text) + "</text>";
            body_ += how.empty() ? "\n" : "</g>\n";
            return;
        }
        // Where it is only enlarged and turned, the path can be written in points.
        const gfx::Matrix& m = i.place;
        const float scale = m.meanScale();
        const bool even = !i.stroke || (std::fabs(m.a * m.c + m.b * m.d) < 1e-3f * scale * scale && std::fabs(std::hypot(m.a, m.b) - std::hypot(m.c, m.d)) < 1e-3f * scale);
        const std::string how = mixed(i);
        // A clip is in the space of what it cuts.
        const bool apart = !even && !how.empty();
        if (apart) body_ += "<g" + how + ">";
        body_ += "<path d=\"" + data(even ? i.path.transformed(m) : i.path) + "\"";
        if (!even) body_ += transform("transform", m);
        const std::string ink = i.shader ? shader(*i.shader, even ? m : gfx::Matrix{}) : hex(i.color);
        if (i.stroke) {
            const float by = even ? scale : 1;
            const gfx::Stroke& s = *i.stroke;
            body_ += " fill=\"none\" stroke=\"" + ink + "\"" + opacity("stroke-opacity", i.color.a);
            attribute(body_, "stroke-width", s.width * by);
            if (s.cap != gfx::Stroke::Cap::Butt) body_ += s.cap == gfx::Stroke::Cap::Round ? " stroke-linecap=\"round\"" : " stroke-linecap=\"square\"";
            if (s.join != gfx::Stroke::Join::Miter) body_ += s.join == gfx::Stroke::Join::Round ? " stroke-linejoin=\"round\"" : " stroke-linejoin=\"bevel\"";
            else if (s.miterLimit != 4) attribute(body_, "stroke-miterlimit", s.miterLimit);
            if (!s.dash.empty()) {
                body_ += " stroke-dasharray=\"";
                for (size_t k = 0; k < s.dash.size(); ++k) {
                    if (k) body_ += ' ';
                    put(body_, s.dash[k] * by);
                }
                body_ += '"';
                if (s.dashOffset != 0) attribute(body_, "stroke-dashoffset", s.dashOffset * by);
            }
        } else {
            body_ += " fill=\"" + ink + "\"" + opacity("fill-opacity", i.color.a);
            if (i.path.rule == gfx::FillRule::EvenOdd) body_ += " fill-rule=\"evenodd\"";
        }
        body_ += (apart ? std::string() : how) + "/>";
        body_ += apart ? "</g>\n" : "\n";
    }

    const Vectors& page_;
    gfx::Rect box_;
    std::string defs_, body_;
    std::vector<size_t> began_;
    std::map<int, int> clips_, masks_;
    size_t written_ = 0, paints_ = 0;
};

} // namespace

void Vectors::letter(const Glyph& g, const std::string& text, const Collected::FontUse& font, const gfx::Color& color, gfx::Blend blend, int clip, int mask) {
    if (!items.empty()) {
        Item& last = items.back();
        const gfx::Matrix& m = last.place;
        const gfx::Point away = g.at - gfx::Point{m.e, m.f}, along{m.a, m.b};
        const float gap = gfx::dot(away, along) - last.width;
        if (last.kind == Item::Kind::Text && last.clip == clip && last.mask == mask && last.blend == blend && last.color == color && last.font == font.name &&
            std::fabs(last.size - g.size) < 0.01f * g.size && gfx::dot(along, g.along) > 0.9999f && std::fabs(gfx::cross(along, away)) < 0.02f * g.size && gap > -0.2f * g.size &&
            gap < 0.6f * g.size && last.text.size() < 4000) {
            if (gap > 0.15f * g.size && last.text.back() != ' ' && text != " ") last.text += ' ';
            last.text += text;
            last.width += gap + g.width;
            return;
        }
    }
    if (text == " ") return;
    Item item;
    item.kind = Item::Kind::Text;
    item.clip = clip;
    item.mask = mask;
    item.blend = blend;
    item.color = color;
    item.place = {g.along.x, g.along.y, -g.along.y, g.along.x, g.at.x, g.at.y};
    item.text = text;
    item.font = font.name;
    item.bold = font.bold;
    item.italic = font.italic;
    item.size = g.size;
    item.width = g.width;
    add(std::move(item));
}

std::string svgOf(const Vectors& page, const gfx::Rect& box, std::string_view title) {
    return Writer(page, box).write(title);
}

} // namespace bro::pdf::read
