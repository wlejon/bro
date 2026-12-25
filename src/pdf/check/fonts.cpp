// Fonts, by the characters of them that are shown.

#include "pdf/check/checker.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>

namespace bro::pdf::check {

namespace {

bool oneOf(const std::string& s, std::initializer_list<std::string_view> all) {
    return std::find(all.begin(), all.end(), std::string_view(s)) != all.end();
}

// The advance of a glyph in thousandths of an em, by a TrueType or OpenType
// file's own table; -1 where it has none, as a bare CFF.
double advanceOf(const read::Bytes& f, uint32_t glyph) {
    const auto u16 = [&](size_t i) { return i + 2 <= f.size() ? uint32_t(f[i]) << 8 | f[i + 1] : 0u; };
    const auto u32 = [&](size_t i) { return u16(i) << 16 | u16(i + 2); };
    size_t at = 0;
    if (u32(0) == 0x74746366) at = u32(12);   // ttcf
    const uint32_t magic = u32(at);
    if (magic != 0x00010000 && magic != 0x74727565 && magic != 0x4F54544F) return -1;   // 1.0, true, OTTO
    size_t head = 0, hhea = 0, hmtx = 0, end = 0;
    const uint32_t tables = std::min(u16(at + 4), 256u);
    for (uint32_t i = 0; i < tables; ++i) {
        const size_t e = at + 12 + size_t{16} * i, where = u32(e + 8);
        switch (u32(e)) {
        case 0x68656164: head = where; break;
        case 0x68686561: hhea = where; break;
        case 0x686D7478: hmtx = where, end = where + u32(e + 12); break;
        default: break;
        }
    }
    if (!head || !hhea || !hmtx) return -1;
    const uint32_t upem = u16(head + 18), count = u16(hhea + 34);
    if (!upem || !count) return -1;
    const size_t place = hmtx + size_t{4} * std::min(glyph, count - 1);
    return place + 2 <= std::min(end, f.size()) ? u16(place) * 1000.0 / upem : -1;
}

std::string codeName(uint32_t code) { return "code " + std::to_string(code); }

} // namespace

void Checker::fonts() {
    // One of Type 3 can show another while it is gone through.
    for (size_t i = 0; i < fonts_.size() && !doc_.budget.spent(); ++i) font(*std::shared_ptr<FontUse>(fonts_[i]));
}

void Checker::font(FontUse& use) {
    if (use.codes.empty()) return;
    const std::string kind = at(use.dict, "Subtype").text();
    if (!at(use.dict, "Type").isName("Font") || !oneOf(kind, {"Type0", "Type1", "MMType1", "TrueType", "Type3"})) fail(R::FontKeys, "Type or Subtype", use.num, use.page);
    if (kind != "Type3" && !at(use.dict, "BaseFont").isName()) fail(R::FontKeys, "BaseFont", use.num, use.page);
    if (kind == "Type0") composite(use);
    else if (kind == "Type3") type3(use);
    else simple(use);
    unicode(use);
}

std::shared_ptr<read::Program> Checker::program(FontUse& use, const Object& descriptor, read::Bytes& file) {
    const std::string& name = use.font->name();
    for (const char* key : {"FontFile2", "FontFile3", "FontFile"}) {
        const Object s = at(descriptor, key);
        if (!s.isStream()) continue;
        if (key[8] == '3' && !oneOf(at(s, "Subtype").text(), {"Type1C", "CIDFontType0C", "OpenType"})) fail(R::FontKeys, "the Subtype of FontFile3", use.num, use.page);
        file = doc_.bytes(s);
        auto p = read::Program::load(file);
        if (!p && !use.font->embedded()) fail(R::FontFile, name + " cannot be read", use.num, use.page);
        return p;
    }
    if (use.drawn) fail(R::FontFile, name, use.num, use.page);
    return nullptr;
}

void Checker::glyph(FontUse& use, const read::Program& p, const read::Bytes& file, uint32_t code, int length, int glyph) {
    const std::string which = use.font->name() + ", " + codeName(code);
    if (glyph < 0 || static_cast<uint32_t>(glyph) >= p.glyphs()) {
        fail(R::GlyphThere, which, use.num, use.page);
        return;
    }
    if (use.font->vertical()) return;
    const double own = advanceOf(file, static_cast<uint32_t>(glyph));
    if (own < 0) return;
    std::string s;
    for (int k = length; k-- > 0;) s.push_back(static_cast<char>(code >> (8 * k) & 255));
    size_t from = 0;
    const double said = use.font->next(s, from).width * 1000.0;
    if (std::fabs(said - own) > 1.01)
        fail(R::Widths, which + ": " + std::to_string(std::lround(said)) + " for " + std::to_string(std::lround(own)), use.num, use.page);
}

void Checker::composite(FontUse& use) {
    const std::vector<Object> below = doc_.list(use.dict.dict()["DescendantFonts"]);
    const Object cid = below.empty() ? Object() : below[0];
    const Object encoding = at(use.dict, "Encoding"), system = at(cid, "CIDSystemInfo");
    const bool outlines = at(cid, "Subtype").isName("CIDFontType2");
    if (!outlines && !at(cid, "Subtype").isName("CIDFontType0")) fail(R::FontKeys, "DescendantFonts", use.num, use.page);

    const auto map = read::CMap::load(doc_, encoding);
    if (encoding.isStream()) {
        const Object own = at(encoding, "CIDSystemInfo");
        for (const char* key : {"Registry", "Ordering"})
            if (at(own, key).text() != at(system, key).text()) fail(R::CidSystem, key, use.num, use.page);
        if (at(own, "Supplement").integer() > at(system, "Supplement").integer()) fail(R::CidSystem, "Supplement", use.num, use.page);
        if (const Object base = at(encoding, "UseCMap"); base.isStream()) fail(R::CharacterMap, "one is made of another that is embedded", use.num, use.page);
        if (map && map->vertical != (at(encoding, "WMode").integer() == 1)) fail(R::CharacterMap, "WMode is not that of the map itself", use.num, use.page);
    } else {
        // Those ISO 32000-1 lists, by how their names are made.
        const std::string& n = encoding.text();
        const bool ends = n.size() > 2 && (n.compare(n.size() - 2, 2, "-H") == 0 || n.compare(n.size() - 2, 2, "-V") == 0);
        if (!(ends || n == "H" || n == "V")) fail(R::CharacterMap, n.empty() ? std::string("there is none") : n, use.num, use.page);
    }

    read::Bytes file;
    const auto p = program(use, at(cid, "FontDescriptor"), file);
    if (!p) return;
    const Object to = at(cid, "CIDToGIDMap");
    if (outlines && !to.isStream() && !to.isName("Identity")) fail(R::CidToGid, use.font->name(), use.num, use.page);
    if (!map || (map->unicode != read::CMap::Unicode::No)) return;   // its CIDs are in a table that is not at hand
    const read::Bytes gids = to.isStream() ? doc_.bytes(to) : read::Bytes();
    for (const auto& [code, length] : use.codes) {
        const uint32_t c = map->cid(code, length);
        if (c > 65535) fail(R::Limits, "a CID above 65535", use.num, use.page);
        if (c == 0) {
            fail(R::NoGlyph, use.font->name() + ", " + codeName(code), use.num, use.page);
            continue;
        }
        int g = static_cast<int>(std::min<uint32_t>(c, 0x7FFFFFFF));
        if (outlines && to.isStream()) g = size_t{c} * 2 + 1 < gids.size() ? gids[size_t{c} * 2] << 8 | gids[size_t{c} * 2 + 1] : 0;
        else if (!outlines && p->cidKeyed()) g = p->ofCid(c);
        glyph(use, *p, file, code, length, g ? g : -1);
    }
}

void Checker::simple(FontUse& use) {
    const Object encoding = at(use.dict, "Encoding"), descriptor = at(use.dict, "FontDescriptor");
    const bool truetype = at(use.dict, "Subtype").isName("TrueType");
    for (const char* key : {"FirstChar", "LastChar", "Widths", "FontDescriptor"})
        if (!use.dict.dict().has(key)) fail(R::FontKeys, key, use.num, use.page);

    const Object base = encoding.isName() ? encoding : at(encoding, "BaseEncoding");
    const bool letters = oneOf(base.text(), {"WinAnsiEncoding", "MacRomanEncoding"});
    const bool symbolic = at(descriptor, "Flags").integer() & 4;
    if (truetype && (symbolic ? !encoding.isNull() : !letters)) fail(R::TrueTypeEncoding, use.font->name(), use.num, use.page);

    // The names the encoding itself gives.
    std::array<std::string, 256> names;
    if (!base.isNull()) {
        const read::Encoding e = base.isName("WinAnsiEncoding")      ? read::Encoding::WinAnsi
                                 : base.isName("MacRomanEncoding")   ? read::Encoding::MacRoman
                                 : base.isName("MacExpertEncoding") ? read::Encoding::MacExpert
                                                                     : read::Encoding::Standard;
        for (int c = 0; c < 256; ++c) names[static_cast<size_t>(c)] = std::string(read::nameOfChar(read::encodedChar(e, c)));
    }
    int next = 0;
    const Object differences = at(encoding, "Differences");
    for (const Object& raw : differences.items()) {
        const Object o = doc_.resolve(raw);
        if (o.isNumber()) next = o.integer();
        else if (next >= 0 && next < 256) names[static_cast<size_t>(next++)] = o.text();
    }

    read::Bytes file;
    const auto p = program(use, descriptor, file);
    for (const auto& [code, length] : use.codes) {
        const std::string& name = names[code & 255];
        if (name == ".notdef") {
            fail(R::NoGlyph, use.font->name() + ", " + codeName(code), use.num, use.page);
            continue;
        }
        if (!p) continue;
        int g = 0;
        if (p->cff()) {
            // By name; a program's own encoding is not gone into where nothing is said.
            if (name.empty() || p->cidKeyed()) continue;
            g = p->named(name);
            if (g < 0) g = std::max(0, p->ofCode(static_cast<int>(code)));
        } else if (symbolic) {
            for (const uint32_t block : {0xF000u, 0u, 0xF100u, 0xF200u})
                if (g <= 0) g = p->mapped(3, 0, block + code);
            if (g <= 0) g = p->mapped(1, 0, code);
            if (g <= 0) g = p->mapped(3, 1, code);
        } else {
            const std::u32string said = read::charsOfName(name);
            const char32_t ch = said.empty() ? 0 : said[0];
            if (ch) g = p->mapped(3, 1, ch);
            if (const int m = ch ? read::macRomanCode(ch) : -1; g <= 0 && m >= 0) g = p->mapped(1, 0, static_cast<uint32_t>(m));
            if (g <= 0) g = p->named(name);
        }
        if (g <= 0) fail(R::NoGlyph, use.font->name() + ", " + codeName(code), use.num, use.page);
        else glyph(use, *p, file, code, length, g);
    }
}

void Checker::type3(FontUse& use) {
    for (const char* key : {"FontBBox", "FontMatrix", "CharProcs", "Encoding", "FirstChar", "LastChar", "Widths"})
        if (!use.dict.dict().has(key)) fail(R::FontKeys, key, use.num, use.page);
    const std::vector<double> widths = doc_.numbers(use.dict.dict()["Widths"]);
    const int first = at(use.dict, "FirstChar").integer();
    Frame f;
    f.resources = at(use.dict, "Resources");
    f.page = use.page;
    f.stream = use.num;
    const std::map<uint32_t, int> codes = use.codes;   // it could show itself
    for (const auto& [code, length] : codes) {
        const Object proc = use.font->glyphStream(code);
        const std::string which = "Type 3, " + codeName(code);
        if (!proc.isStream()) {
            fail(R::GlyphThere, which, use.num, use.page);
            continue;
        }
        const read::Bytes b = doc_.bytes(proc);
        read::Parser in(b.data(), b.size(), 0, false);
        const double own = in.next().number();
        const int64_t place = int64_t{code} - first;
        const double said = place >= 0 && static_cast<size_t>(place) < widths.size() ? widths[static_cast<size_t>(place)] : 0;
        // In thousandths of an em, whatever the glyphs are measured in.
        const double scale = std::fabs(use.font->glyphMatrix().mapVector({1, 0}).x) * 1000.0;
        if (std::fabs(own - said) * scale > 1.01) fail(R::Widths, which, use.num, use.page);
        form(proc, f, Paint{}, Cover::Real);
    }
}

void Checker::unicode(FontUse& use) {
    const Object to = at(use.dict, "ToUnicode");
    const auto map = to.isStream() ? read::CMap::load(doc_, to) : nullptr;
    const std::string kind = at(use.dict, "Subtype").text();
    const Object encoding = at(use.dict, "Encoding");

    // What can be told without a ToUnicode: the character collections and the
    // encodings that have a table of their own.
    bool collection = false;
    std::array<bool, 256> named{};
    if (kind == "Type0") {
        const std::vector<Object> below = doc_.list(use.dict.dict()["DescendantFonts"]);
        const Object system = below.empty() ? Object() : at(below[0], "CIDSystemInfo");
        collection = at(system, "Registry").text() == "Adobe" && oneOf(at(system, "Ordering").text(), {"GB1", "CNS1", "Japan1", "Korea1"});
    } else {
        const Object base = encoding.isName() ? encoding : at(encoding, "BaseEncoding");
        const bool symbolic = at(at(use.dict, "FontDescriptor"), "Flags").integer() & 4;
        const bool known = kind != "Type3" && (oneOf(base.text(), {"WinAnsiEncoding", "MacRomanEncoding", "MacExpertEncoding"}) || (kind != "TrueType" && !symbolic));
        named.fill(known);
        int next = 0;
        const Object differences = at(encoding, "Differences");
        for (const Object& raw : differences.items()) {
            const Object o = doc_.resolve(raw);
            if (o.isNumber()) next = o.integer();
            else if (next >= 0 && next < 256) named[static_cast<size_t>(next++)] = !read::charsOfName(o.text()).empty();
        }
    }
    for (const auto& [code, length] : use.codes) {
        const std::u32string* text = map ? map->text(code) : nullptr;
        bool good = text ? !text->empty() : collection || (kind != "Type0" && named[code & 255]);
        if (text)
            for (const char32_t c : *text) good = good && c != 0 && c != 0xFEFF && c != 0xFFFE;
        if (!good) fail(R::ToUnicode, (use.font->name().empty() ? kind : use.font->name()) + ", " + codeName(code), use.num, use.page);
    }
}

} // namespace bro::pdf::check
