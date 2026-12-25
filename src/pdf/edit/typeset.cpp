#include "pdf/edit/typeset.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace bro::pdf::edit {

namespace {

constexpr float kEm = 100;          // the size text is measured at
constexpr float kLeading = 1.2f;
constexpr size_t kLongest = 200'000;

std::string hexOf(uint16_t code, bool wide) {
    char text[8];
    std::snprintf(text, sizeof text, wide ? "%04X" : "%02X", static_cast<unsigned>(code));
    return text;
}

} // namespace

bool Typesetter::encode(const read::Font& font, const std::string& text, std::string& out) {
    const auto [it, fresh] = codes_.try_emplace(&font);
    std::unordered_map<char32_t, char>& codes = it->second;
    if (fresh)
        for (int c = 255; c >= 32; --c) {
            read::Font::Char ch;
            ch.code = static_cast<uint32_t>(c);
            const std::u32string s = font.text(ch);
            if (s.size() == 1) codes[s[0]] = static_cast<char>(c);
        }
    out.clear();
    for (const char32_t c : read::fromUtf8(text)) {
        if (c == '\n') continue;
        const auto known = codes.find(c);
        if (known == codes.end()) return false;
        out.push_back(known->second);
    }
    return true;
}

Typesetter::Setting Typesetter::setting(const std::string& text, const Look& look) {
    Setting s{look};
    std::string codes;
    // An embedded one may have no more than the glyphs the file already shows.
    if (look.own && !look.own->embedded() && !look.own->vertical() && encode(*look.own, text, codes)) {
        s.own = true;
        s.ascent = look.own->ascent();
        s.descent = look.own->descent();
        return s;
    }
    gfx::FaceRef& face = faces_[{look.family, (look.bold ? 1 : 0) | (look.italic ? 2 : 0)}];
    const gfx::FontStyle style{look.bold ? 700 : 400, look.italic};
    if (!face) face = gfx::matchFamily(look.family, style);
    if (!face) face = gfx::matchDefault(style);
    if (!face) throw Refused{"there is no font to write with"};
    const gfx::FontMetrics m = face->metrics(kEm, gfx::Hint::None);
    s.ascent = -m.ascent / kEm;
    s.descent = -m.descent / kEm;
    return s;
}

const render::ShapedRun* Typesetter::shape(const std::string& text, const Look& look) {
    if (text.empty()) return nullptr;
    gfx::Font font;
    font.face = faces_[{look.family, (look.bold ? 1 : 0) | (look.italic ? 2 : 0)}];
    font.size = kEm;
    font.hint = gfx::Hint::None;
    return shaper_.shape(text, font, look.family, {look.bold ? 700 : 400, look.italic}, fallback_, render::TextDirection::LTR,
                         render::TextShapingEngine::Ligatures::None);
}

float Typesetter::width(const std::string& text, const Setting& s) {
    if (!s.own) {
        const render::ShapedRun* run = shape(text, s.look);
        return run ? run->width() / kEm : 0;
    }
    std::string codes;
    encode(*s.look.own, text, codes);
    float w = 0;
    for (size_t at = 0; at < codes.size();) w += s.look.own->next(codes, at).width;
    return w;
}

std::vector<Typesetter::Line> Typesetter::broken(const std::string& text, const Setting& s, float most) {
    std::vector<Line> out;
    const float space = width(" ", s);
    for (size_t at = 0; at <= text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        const std::string paragraph = text.substr(at, end - at);
        at = end + 1;
        Line line;
        if (!(most > 0)) {
            line.text = paragraph;
            line.width = width(paragraph, s);
            out.push_back(std::move(line));
            continue;
        }
        bool begun = false;
        for (size_t from = 0; from <= paragraph.size();) {
            const size_t to = std::min(paragraph.find(' ', from), paragraph.size());
            std::string word = paragraph.substr(from, to - from);
            from = to + 1;
            float w = width(word, s);
            if (begun && line.width + space + w > most) {
                out.push_back(std::exchange(line, {}));
                begun = false;
            }
            // A word longer than a line is cut where the line ends.
            while (w > most) {
                const std::u32string chars = read::fromUtf8(word);
                std::string part;
                float used = 0;
                size_t n = 0;
                for (; n < chars.size(); ++n) {
                    std::string one;
                    read::appendUtf8(one, chars[n]);
                    const float c = width(one, s);
                    if (n && used + c > most) break;
                    part += one;
                    used += c;
                }
                if (n >= chars.size()) break;
                out.push_back({part, used});
                word.erase(0, part.size());
                w = width(word, s);
            }
            if (begun) line.text += ' ';
            line.text += word;
            line.width += w + (begun ? space : 0);
            begun = true;
        }
        out.push_back(std::move(line));
    }
    return out;
}

void Typesetter::show(std::string& out, const std::string& text, const Setting& s, float size, float x, float y, Dict& fonts) {
    using write::num;
    const auto begin = [&](const std::string& font, float dx, float dy) {
        out += "/" + font + " " + num(size) + " Tf 1 0 0 1 " + num(x + dx) + " " + num(y + dy) + " Tm ";
    };
    if (text.empty()) return;
    if (s.own) {
        std::string codes;
        encode(*s.look.own, text, codes);
        out += "BT ";
        begin(write::name(s.look.ownName).substr(1), 0, 0);
        out += write::literal(codes) + " Tj ET\n";
        fonts.add(s.look.ownName, s.look.ownFont);
        fonts.settle();
        return;
    }
    const render::ShapedRun* run = shape(text, s.look);
    const render::TextBlobRef blob = run ? run->makeBlob() : nullptr;
    if (!blob) return;
    const float k = size / kEm;
    out += "BT ";
    for (const render::TextBlob::Run& r : blob->runs) {
        int font = -1;
        float pen = 0, level = 0;   // in thousandths of an em, and of the blob
        bool open = false;
        for (size_t i = 0; i < r.glyphs.size(); ++i) {
            const gfx::Point at = r.at[i];
            const write::Fonts::Code code = fonts_.code(r.font.face, r.glyphs[i], fonts_.textOf(r.font.face, r.glyphs[i]), false);
            const float want = at.x / kEm * 1000;
            if (!open || code.font != font || std::fabs(at.y - level) > 0.01f) {
                if (open) out += "] TJ ";
                font = code.font;
                int& number = numbers_[font];
                if (!number) number = doc_.fresh();
                const std::string name = "BroF" + std::to_string(number);
                begin(name, at.x * k, -at.y * k);
                out += "[";
                fonts.add(name, refOf(number));
                fonts.settle();
                level = at.y;
                pen = want;
                open = true;
            }
            if (const int adjust = static_cast<int>(std::lround(pen - want))) {
                out += std::to_string(adjust);
                pen -= static_cast<float>(adjust);
            }
            out += "<" + hexOf(code.code, code.wide) + ">";
            pen += static_cast<float>(code.width);
        }
        if (open) out += "] TJ ";
    }
    out += "ET\n";
}

std::string Typesetter::draw(const std::string& given, const Look& look, const Area& area, Dict& fonts) {
    std::string text;
    for (size_t i = 0; i < std::min(given.size(), kLongest); ++i) {
        const char c = given[i];
        if (c == '\r') {
            if (i + 1 >= given.size() || given[i + 1] != '\n') text.push_back('\n');
        } else {
            text.push_back(c == '\t' ? ' ' : c);
        }
    }
    if (!area.wrap) std::replace(text.begin(), text.end(), '\n', ' ');
    const Setting s = setting(text, look);
    const float wide = std::max(area.width - 2 * area.pad, 1.0f), high = std::max(area.height - 2 * area.pad, 1.0f);
    float size = look.size;
    std::vector<Line> lines;
    if (size > 0) {
        lines = broken(text, s, area.wrap ? wide / size : 0);
    } else {
        size = area.wrap ? 12 : std::clamp(high / (s.ascent - s.descent), 4.0f, 12.0f);
        for (;; size -= 0.5f) {
            lines = broken(text, s, area.wrap ? wide / size : 0);
            float widest = 0;
            for (const Line& l : lines) widest = std::max(widest, l.width);
            const float tall = (static_cast<float>(lines.size()) - 1) * kLeading + s.ascent - s.descent;
            if (size <= 4 || (tall * size <= high + 0.5f && (area.wrap || area.comb || widest * size <= wide))) break;
        }
    }
    std::string out;
    write::putNums(out, {look.color.r, look.color.g, look.color.b});
    out += "rg\n";
    float y = area.wrap ? area.height - area.pad - s.ascent * size : (area.height - (s.ascent + s.descent) * size) / 2;
    if (area.comb > 0) {
        const float cell = area.width / static_cast<float>(area.comb);
        float x = 0;
        for (const char32_t c : read::fromUtf8(text)) {
            std::string one;
            read::appendUtf8(one, c);
            show(out, one, s, size, x + (cell - width(one, s) * size) / 2, y, fonts);
            x += cell;
        }
        return out;
    }
    for (const Line& l : lines) {
        if (y + s.ascent * size < 0) break;   // below the box: it is not seen
        const float room = area.width - l.width * size;
        show(out, l.text, s, size, area.align == 1 ? room / 2 : area.align == 2 ? room - area.pad : area.pad, y, fonts);
        y -= size * kLeading;
    }
    return out;
}

gfx::Point Typesetter::extent(const std::string& text, const Look& look, float most) {
    const Setting s = setting(text, look);
    const std::vector<Line> lines = broken(text, s, look.size > 0 ? most / look.size : 0);
    float wide = 0;
    for (const Line& l : lines) wide = std::max(wide, l.width);
    return {wide * look.size, ((static_cast<float>(lines.size()) - 1) * kLeading + s.ascent - s.descent) * look.size};
}

void Typesetter::finish() {
    if (numbers_.empty()) return;
    std::string error;
    if (!fonts_.finish(error)) throw Refused{error};
    const int catalog = file_.reserve(), info = file_.add("<< >>");
    file_.set(catalog, "<< /Type /Catalog /Pages " + write::Doc::ref(file_.add("<< /Type /Pages /Kids [] /Count 0 >>")) + " >>");
    const std::string bytes = file_.finish(catalog, info);
    std::string why;
    bool locked = false;
    const std::unique_ptr<Document> made = Document::open(std::make_shared<const read::Bytes>(bytes.begin(), bytes.end()), "", why, locked);
    if (!made) throw Refused{"a font could not be made: " + why};
    Importer importer(*made, doc_);
    for (const auto& [font, number] : numbers_) doc_.put(number, importer.copy(made->load({fonts_.object(font), 0})));
    numbers_.clear();
}

} // namespace bro::pdf::edit
