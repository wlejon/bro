#include "pdf/read/font.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>

namespace bro::pdf::read {

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool contains(const std::string& s, std::string_view part) { return s.find(part) != std::string::npos; }

float ems(double thousandths) { return static_cast<float>(std::clamp(thousandths, -1e5, 1e5) / 1000); }

} // namespace

std::shared_ptr<Font> Font::load(Document& doc, const Object& object) {
    auto f = std::make_shared<Font>();
    const Object dict = doc.resolve(object);
    std::string asked = doc.at(dict, "BaseFont").text();
    if (asked.empty()) asked = doc.at(dict, "Name").text();
    if (asked.size() > 7 && asked[6] == '+') asked.erase(0, 7);
    f->name_ = asked;
    const std::string plain = lower(asked);
    f->bold_ = contains(plain, "bold") || contains(plain, "black") || contains(plain, "heavy");
    f->italic_ = contains(plain, "italic") || contains(plain, "oblique");
    if (const Object m = doc.at(dict, "ToUnicode"); m.isStream()) f->toUnicode_ = CMap::load(doc, m);
    const Object kind = doc.at(dict, "Subtype");
    if (kind.isName("Type0")) f->readComposite(doc, dict);
    else f->readSimple(doc, dict);
    if (!f->embedded()) f->substitute(asked);
    if (!f->composite_ && !f->type3_ && !dict.dict().has("Widths") && f->face_) {   // one of the standard fourteen
        for (int c = 0; c < 256; ++c) {
            const size_t i = static_cast<size_t>(c);
            if (f->chars_[i]) f->widths_[i] = f->face_->advance(f->face_->glyph(f->chars_[i]), 1000, gfx::Hint::None) / 1000;
        }
    }
    return f;
}

void Font::readDescriptor(Document& doc, const Object& d) {
    if (d.dict().empty()) return;
    const int flags = doc.at(d, "Flags").integer();
    fixed_ = flags & 1;
    serif_ = flags & 2;
    symbolic_ = (flags & 4) && !(flags & 32);
    italic_ = italic_ || (flags & 64) || std::fabs(doc.at(d, "ItalicAngle").number()) > 1;
    bold_ = bold_ || (flags & 0x40000) || doc.at(d, "FontWeight").number() >= 600;
    const float up = ems(doc.at(d, "Ascent").number()), down = ems(doc.at(d, "Descent").number());
    if (up > 0.3f && up < 2) ascent_ = up;
    if (down < 0 && down > -1) descent_ = down;
    const float missing = ems(doc.at(d, "MissingWidth").number());
    widths_.fill(missing);
    for (const char* key : {"FontFile3", "FontFile2", "FontFile"}) {
        const Object file = doc.at(d, key);
        if (!file.isStream()) continue;
        Bytes b = doc.bytes(file);
        // What it is shows in its first bytes, whatever the key says.
        if (b.size() > 2 && ((b[0] == '%' && b[1] == '!') || b[0] == 0x80)) type1_ = Type1::load(b);
        else if (!(program_ = Program::load(b))) type1_ = Type1::load(b);
        if (program_ || type1_) return;
        doc.problem("the font " + name_ + " cannot be read: another stands in for it");
    }
}

void Font::readSimple(Document& doc, const Object& dict) {
    type3_ = doc.at(dict, "Subtype").isName("Type3");
    const bool truetype = doc.at(dict, "Subtype").isName("TrueType");
    readDescriptor(doc, doc.at(dict, "FontDescriptor"));
    const std::string plain = lower(name_);
    std::optional<Encoding> base;
    if (!embedded()) {
        if (contains(plain, "dingbats")) base = Encoding::Dingbats;
        else if (plain.compare(0, 6, "symbol") == 0) base = Encoding::Symbol;
    }

    const Object encoding = doc.at(dict, "Encoding");
    const Object named = encoding.isName() ? encoding : doc.at(encoding, "BaseEncoding");
    if (named.isName("WinAnsiEncoding")) base = Encoding::WinAnsi;
    else if (named.isName("MacRomanEncoding")) base = Encoding::MacRoman;
    else if (named.isName("MacExpertEncoding")) base = Encoding::MacExpert;
    else if (named.isName("StandardEncoding")) base = Encoding::Standard;
    encoded_ = base.has_value() || encoding.isDict();
    const bool own = !base && embedded();   // the program's own encoding, below what is said here
    const Encoding used = base ? *base : truetype ? Encoding::WinAnsi : Encoding::Standard;
    for (int c = 0; c < 256; ++c) {
        const size_t i = static_cast<size_t>(c);
        chars_[i] = encodedChar(used, c);
        if (type1_ && own && !type1_->standardEncoding()) {
            names_[i] = type1_->encoding()[i];
            const std::u32string s = charsOfName(names_[i]);
            chars_[i] = s.empty() ? 0 : s[0];
        } else if (!(own && program_)) {
            names_[i] = std::string(nameOfChar(chars_[i]));
        }
    }
    int code = 0;
    const Object differences = doc.at(encoding, "Differences");
    for (const Object& o : differences.items()) {
        const Object v = doc.resolve(o);
        if (v.isNumber()) {
            code = v.integer();
        } else if (v.isName()) {
            if (code >= 0 && code < 256) {
                const size_t i = static_cast<size_t>(code);
                names_[i] = v.text();
                const std::u32string s = charsOfName(v.text());
                chars_[i] = s.empty() ? 0 : s[0];
            }
            if (code < 256) ++code;
        }
    }

    if (type3_) {
        const std::vector<double> m = doc.numbers(dict.dict()["FontMatrix"]);
        if (m.size() >= 6) {
            const auto f = [&](size_t i) { return static_cast<float>(m[i]); };
            glyphMatrix_ = {f(0), f(1), f(2), f(3), f(4), f(5)};
        }
        resources_ = doc.at(dict, "Resources");
        const Object procs = doc.at(dict, "CharProcs");
        for (size_t i = 0; i < 256; ++i) if (!names_[i].empty()) streams_[i] = doc.at(procs, names_[i]);
        const std::vector<double> box = doc.numbers(dict.dict()["FontBBox"]);
        if (box.size() >= 4) {
            const float up = glyphMatrix_.map(gfx::Point{0, static_cast<float>(box[3])}).y, down = glyphMatrix_.map(gfx::Point{0, static_cast<float>(box[1])}).y;
            if (up > 0.1f && up < 3) ascent_ = up;
            if (down <= 0 && down > -2) descent_ = down;
        }
    }
    const int first = doc.at(dict, "FirstChar").integer();
    const std::vector<double> widths = doc.numbers(dict.dict()["Widths"]);
    const float scale = type3_ ? glyphMatrix_.mapVector({1, 0}).x : 0.001f;
    for (size_t i = 0; i < widths.size(); ++i) {
        const int64_t c = int64_t{first} + static_cast<int64_t>(i);
        if (c < 0) continue;
        if (c > 255) break;
        widths_[static_cast<size_t>(c)] = static_cast<float>(std::clamp(widths[i], -1e6, 1e6)) * scale;
    }
}

void Font::readComposite(Document& doc, const Object& dict) {
    composite_ = true;
    codes_ = CMap::load(doc, dict.dict()["Encoding"]);
    if (!codes_) {
        doc.problem("the font " + name_ + " uses the character map " + doc.at(dict, "Encoding").text() + ", which is not known");
        codes_ = CMap::load(doc, Object::ofText(Object::Kind::Name, "Identity-H"));
    }
    vertical_ = codes_->vertical;
    const std::vector<Object> below = doc.list(dict.dict()["DescendantFonts"]);
    const Object font = below.empty() ? Object() : below[0];
    readDescriptor(doc, doc.at(font, "FontDescriptor"));
    cidWidth_ = ems(doc.at(font, "DW").number(1000));
    if (const std::vector<double> d = doc.numbers(font.dict()["DW2"]); d.size() >= 2) {
        verticalOrigin_ = ems(d[0]);
        verticalAdvance_ = ems(d[1]);
    }
    // "first [w w w]" or "first last w", and for W2 three numbers for each.
    const auto read = [&](const char* key, size_t each, auto&& set) {
        const std::vector<Object> all = doc.list(font.dict()[key]);
        size_t made = 0;
        for (size_t i = 0; i + 1 < all.size();) {
            const uint32_t from = static_cast<uint32_t>(std::max(0, all[i].integer()));
            if (all[i + 1].isArray()) {
                const std::vector<double> v = doc.numbers(all[i + 1]);
                for (size_t k = 0; k + each <= v.size() && made < 200'000; k += each, ++made) set(from + static_cast<uint32_t>(k / each), v.data() + k);
                i += 2;
            } else {
                if (i + 1 + each >= all.size()) break;
                const uint32_t to = static_cast<uint32_t>(std::max(0, all[i + 1].integer()));
                double v[3] = {};
                for (size_t k = 0; k < each; ++k) v[k] = all[i + 2 + k].number();
                for (uint32_t c = from; c <= to && c <= 0xFFFF && made < 200'000; ++c, ++made) set(c, v);
                i += 2 + each;
            }
        }
    };
    read("W", 1, [&](uint32_t cid, const double* v) { cidWidths_[cid] = ems(v[0]); });
    read("W2", 3, [&](uint32_t cid, const double* v) { cidVertical_[cid] = {ems(v[0]), ems(v[1]), ems(v[2])}; });
    const Object map = doc.at(font, "CIDToGIDMap");
    if (map.isStream()) {
        cidToGid_ = doc.bytes(map);
        cidIdentity_ = false;
    }
}

void Font::substitute(const std::string& asked) {
    style_ = {bold_ ? 700 : 400, italic_};
    std::string plain = lower(asked);
    const bool courier = contains(plain, "courier") || contains(plain, "mono") || contains(plain, "consol") || fixed_;
    const bool serif = contains(plain, "times") || contains(plain, "georgia") || contains(plain, "garamond") || contains(plain, "roman") ||
                       (contains(plain, "serif") && !contains(plain, "sans")) || (serif_ && !contains(plain, "arial") && !contains(plain, "helvetica"));
    // The font itself may be installed: "Calibri,Bold" and "Calibri-BoldItalic" are of "Calibri".
    std::string family = asked.substr(0, asked.find_first_of(",-"));
    if (!family.empty() && !contains(plain, "arial") && !contains(plain, "times") && !contains(plain, "helvetica") && !contains(plain, "courier")) {
        std::string spaced;   // "SegoeUI" is written "Segoe UI"
        for (size_t i = 0; i < family.size(); ++i) {
            if (i && std::isupper(static_cast<unsigned char>(family[i])) && std::islower(static_cast<unsigned char>(family[i - 1]))) spaced.push_back(' ');
            spaced.push_back(family[i]);
        }
        for (const std::string& n : {family, spaced}) {
            const gfx::FaceRef f = gfx::matchFamily(n, style_);
            if (f && lower(f->family()) == lower(n)) {
                face_ = f;
                family_ = n;
                return;
            }
        }
    }
    family_ = courier ? "Courier New" : serif ? "Times New Roman" : "Arial";
    face_ = gfx::matchFamily(family_, style_);
    if (!face_) face_ = gfx::matchDefault(style_);
}

Font::Char Font::next(const std::string& s, size_t& at) const {
    Char c;
    if (!composite_) {
        c.code = static_cast<uint8_t>(s[at++]);
        c.width = widths_[c.code];
        c.space = c.code == 32;
        return c;
    }
    c.code = codes_->next(s, at, c.length);
    c.space = c.length == 1 && c.code == 32;
    uint32_t cid = codes_->cid(c.code, c.length);
    if (codes_->unicode != CMap::Unicode::No) {   // the Latin letters stand alike in every collection
        const char32_t ch = codes_->charOf(c.code, c.length);
        cid = ch >= 0x20 && ch < 0x7F ? ch - 0x1F : 0xFFFFFFFF;
    }
    const auto w = cidWidths_.find(cid);
    const float width = w == cidWidths_.end() ? cidWidth_ : w->second;
    if (!vertical_) {
        c.width = width;
        return c;
    }
    const auto v = cidVertical_.find(cid);
    c.width = v == cidVertical_.end() ? verticalAdvance_ : v->second[0];
    c.origin = v == cidVertical_.end() ? gfx::Point{width / 2, verticalOrigin_} : gfx::Point{v->second[1], v->second[2]};
    return c;
}

std::u32string Font::text(const Char& c) const {
    if (toUnicode_) {
        if (const std::u32string* s = toUnicode_->text(c.code)) {
            std::u32string out;
            for (const char32_t ch : *s) if (ch >= 0x20 || ch == '\t') out.push_back(ch);
            if (!out.empty()) return out;
        }
    }
    if (composite_) {
        if (codes_->unicode != CMap::Unicode::No) return std::u32string(1, codes_->charOf(c.code, c.length));
        if (program_) {
            const int g = glyphOf(c);
            if (const char32_t ch = g > 0 ? program_->charOf(static_cast<uint32_t>(g)) : 0) return std::u32string(1, ch);
        }
        return std::u32string(1, 0xFFFD);
    }
    const size_t i = c.code & 255;
    if (!names_[i].empty()) {
        if (std::u32string s = charsOfName(names_[i]); !s.empty()) return s;
    }
    if (program_ && !encoded_) {
        const int g = glyphOf(c);
        if (const char32_t ch = g > 0 ? program_->charOf(static_cast<uint32_t>(g)) : 0) return std::u32string(1, ch);
    }
    if (chars_[i]) return std::u32string(1, chars_[i]);
    if (type3_ && c.code >= 0x21 && c.code < 0x7F) return std::u32string(1, c.code);
    return {};
}

int Font::glyphOf(const Char& c) const {
    if (!program_) return 0;
    const Program& p = *program_;
    if (composite_) {
        if (codes_->unicode != CMap::Unicode::No)
            if (const int g = p.mapped(3, 1, codes_->charOf(c.code, c.length)); g > 0) return g;
        const uint32_t cid = codes_->cid(c.code, c.length);
        if (!cidIdentity_) {
            const size_t at = static_cast<size_t>(cid) * 2;
            return at + 1 < cidToGid_.size() ? cidToGid_[at] << 8 | cidToGid_[at + 1] : 0;
        }
        return p.cidKeyed() ? p.ofCid(cid) : static_cast<int>(std::min<uint32_t>(cid, 0xFFFF));
    }
    const size_t i = c.code & 255;
    const int code = static_cast<int>(i);
    if (p.cff()) {
        if (p.cidKeyed()) return p.ofCid(c.code);
        if (const int g = p.named(names_[i]); g > 0) return g;
        if (const int g = p.ofCode(code); g > 0) return g;
        const int g = p.named(std::string(nameOfChar(encodedChar(Encoding::Standard, code))));
        return std::max(g, 0);
    }
    const auto byCode = [&] {
        for (const uint32_t page : {0u, 0xF000u, 0xF100u, 0xF200u}) if (const int g = p.mapped(3, 0, page + c.code); g > 0) return g;
        return std::max(0, p.mapped(1, 0, c.code));
    };
    const auto byChar = [&] {
        if (chars_[i]) {
            if (const int g = p.mapped(3, 1, chars_[i]); g > 0) return g;
            if (const int m = macRomanCode(chars_[i]); m >= 0)
                if (const int g = p.mapped(1, 0, static_cast<uint32_t>(m)); g > 0) return g;
        }
        return std::max(0, p.named(names_[i]));
    };
    const bool codesFirst = symbolic_ || !encoded_;
    if (const int g = codesFirst ? byCode() : byChar(); g > 0) return g;
    if (const int g = codesFirst ? byChar() : byCode(); g > 0) return g;
    // No table at all: the codes are the glyphs.
    if (p.mapped(3, 1, 0) < 0 && p.mapped(1, 0, 0) < 0 && p.mapped(3, 0, 0) < 0) return code;
    return 0;
}

const gfx::Path& Font::outline(const Char& c) {
    const uint64_t key = static_cast<uint64_t>(c.length) << 32 | c.code;
    if (const auto it = outlines_.find(key); it != outlines_.end()) return it->second;
    if (outlines_.size() > 20'000) outlines_.clear();
    return outlines_[key] = make(c);
}

gfx::Path Font::make(const Char& c) const {
    if (type3_) return {};
    if (program_) {   // a character it lacks leaves no mark, rather than a box
        const int g = glyphOf(c);
        return g > 0 ? program_->outline(static_cast<uint32_t>(g)) : gfx::Path();
    }
    if (type1_) {
        const std::string& name = names_[c.code & 255];
        return type1_->has(name) ? type1_->outline(name) : type1_->outline(".notdef");
    }
    const std::u32string s = text(c);
    if (s.empty() || !face_ || s[0] == 0xFFFD || s[0] <= 0x20) return {};
    gfx::FaceRef face = face_;
    uint16_t glyph = face->glyph(s[0]);
    if (!glyph) {
        face = gfx::matchCharacter(family_, style_, s[0]);
        if (face) glyph = face->glyph(s[0]);
        if (!glyph) return {};
    }
    // Drawn as wide as the font it stands for, within reason.
    const float own = face->advance(glyph, 1000, gfx::Hint::None) / 1000, wanted = vertical_ ? own : c.width;
    const float x = own > 0.01f && wanted > 0.01f ? std::clamp(wanted / own, 0.6f, 1.15f) : 1;
    return face->outline(glyph, 1000, gfx::Hint::None).transformed(gfx::Matrix::scale(0.001f * x, -0.001f));
}

const Object& Font::glyphStream(uint32_t code) const { return streams_[code & 255]; }

} // namespace bro::pdf::read
