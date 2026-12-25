#include "pdf/write/fonts.h"

#include "pdf/write/content.h"
#include "pdf/write/subset.h"

#include <hb-ot.h>
#include <hb.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>

namespace bro::pdf::write {

namespace {

constexpr uint32_t tagOf(const char (&t)[5]) {
    return uint32_t(static_cast<unsigned char>(t[0])) << 24 | uint32_t(static_cast<unsigned char>(t[1])) << 16 |
           uint32_t(static_cast<unsigned char>(t[2])) << 8 | uint32_t(static_cast<unsigned char>(t[3]));
}

std::string postScriptName(const gfx::Face& face) {
    char buf[128];
    unsigned size = sizeof buf;
    hb_ot_name_get_utf8(face.harfbuzz(), HB_OT_NAME_ID_POSTSCRIPT_NAME, HB_LANGUAGE_INVALID, &size, buf);
    std::string raw = size > 0 && size < sizeof buf ? std::string(buf, size) : face.family();
    std::string out;
    for (char ch : raw)
        if (static_cast<unsigned char>(ch) > 0x20 && static_cast<unsigned char>(ch) < 0x7f) out += ch;
    return out.empty() ? "Font" : out;
}

// The six letters that say a font is part of one, the same for the same part.
std::string subsetTag(const std::string& name, std::span<const uint16_t> glyphs) {
    uint64_t h = hash64(name);
    for (uint16_t g : glyphs) {
        const char two[2] = {char(g >> 8), char(g & 0xFF)};
        h = hash64({two, 2}, h);
    }
    std::string out;
    for (int k = 0; k < 6; ++k) {
        out += char('A' + h % 26);
        h /= 26;
    }
    return out + "+";
}

std::string hexCode(unsigned code, bool wide) {
    char buf[8];
    std::snprintf(buf, sizeof buf, wide ? "<%04X>" : "<%02X>", code);
    return buf;
}

int widthOf(const gfx::Face& face, uint16_t glyph) {
    return int(std::lround(face.advance(glyph, 1000, gfx::Hint::None)));
}

} // namespace

Fonts::Known& Fonts::known(const gfx::FaceRef& face, uint16_t glyph) {
    auto [it, fresh] = faces_.try_emplace(face->id());
    Known& k = it->second;
    if (fresh) {
        k.face = face;
        // Tried on what is wanted first: a font that will not be taken apart
        // is drawn from its outlines, and that decides how its codes are written.
        std::vector<uint16_t> first{0};
        if (glyph != 0) first.push_back(glyph);
        if (!face->table(tagOf("glyf")).empty()) {
            if (!subsetFont(*face, first, false).empty()) k.kind = Kind::TrueType;
        } else if (!face->table(tagOf("CFF ")).empty()) {
            if (!subsetFont(*face, first, true).empty()) k.kind = Kind::Cff;
        }
    }
    return k;
}

Fonts::Code Fonts::code(const gfx::FaceRef& face, uint16_t glyph, std::string_view text, bool unseen) {
    Known& k = known(face, glyph);
    // An embedded font has glyphs to hide; one drawn from its outlines shows
    // whatever it is told, so what is not to be seen goes in a blank one.
    const Kind kind = archive_ && glyph == 0 ? Kind::Outlines : k.kind;
    const bool blank = unseen && kind == Kind::Outlines;
    const uint32_t key = uint32_t(glyph) | (blank ? 1u << 16 : 0u);
    auto it = k.codes.find(key);
    if (it == k.codes.end()) {
        int& open = k.open[blank ? 1 : kind != k.kind ? 2 : 0];
        const size_t most = kind == Kind::Outlines ? 256 : 65535;
        if (open < 0 || fonts_[size_t(open)].glyphs.size() >= most) {
            open = int(fonts_.size());
            Font& f = fonts_.emplace_back();
            f.face = face;
            f.kind = kind;
            f.unseen = blank;
            f.object = doc_.reserve();
            if (kind != Kind::Outlines) {   // CID 0 is .notdef
                f.glyphs.push_back(0);
                f.widths.push_back(widthOf(*face, 0));
                f.texts.emplace_back();
            }
        }
        Font& f = fonts_[size_t(open)];
        uint16_t code = 0;
        if (glyph != 0 || kind == Kind::Outlines) {
            code = uint16_t(f.glyphs.size());
            f.glyphs.push_back(glyph);
            f.widths.push_back(widthOf(*face, glyph));
            f.texts.emplace_back();
        }
        it = k.codes.emplace(key, std::pair{open, code}).first;
    }
    const auto [font, code] = it->second;
    Font& f = fonts_[size_t(font)];
    if (f.texts[code].empty()) f.texts[code] = std::string(text);
    return {font, code, f.kind != Kind::Outlines, f.widths[code], f.texts[code]};
}

std::string Fonts::textOf(const gfx::FaceRef& face, uint16_t glyph) {
    Known& k = known(face, glyph);
    if (!k.reversed) {
        k.reversed = true;
        hb_map_t* mapping = hb_map_create();
        hb_set_t* unicodes = hb_set_create();
        hb_face_collect_nominal_glyph_mapping(face->harfbuzz(), mapping, unicodes);
        hb_codepoint_t c = HB_SET_VALUE_INVALID;
        // Some fonts give the blank of a space to control characters too.
        while (hb_set_next(unicodes, &c))
            if (c >= 0x20 && !(c >= 0x7F && c < 0xA0)) k.characters.try_emplace(uint16_t(hb_map_get(mapping, c)), char32_t(c));
        hb_set_destroy(unicodes);
        hb_map_destroy(mapping);
    }
    const auto it = k.characters.find(glyph);
    if (it != k.characters.end() && it->second != 0) return utf8Of(it->second);
    return archive_ ? utf8Of(0xFFFD) : std::string();
}

int Fonts::writeToUnicode(const Font& f) {
    const bool wide = f.kind != Kind::Outlines;
    std::string out = "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
                      "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
                      "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n1 begincodespacerange\n";
    out += wide ? "<0000> <FFFF>\n" : "<00> <FF>\n";
    out += "endcodespacerange\n";
    std::vector<size_t> with;
    for (size_t k = 0; k < f.texts.size(); ++k)
        if (!f.texts[k].empty() || archive_) with.push_back(k);
    // A glyph that goes with the one before it has no text of its own.
    const std::string none = utf8Of(0x200B);
    for (size_t from = 0; from < with.size(); from += 100) {
        const size_t to = std::min(with.size(), from + 100);
        out += std::to_string(to - from) + " beginbfchar\n";
        for (size_t k = from; k < to; ++k)
            out += hexCode(unsigned(with[k]), wide) + " " + hexString(utf16be(f.texts[with[k]].empty() ? none : f.texts[with[k]])) + "\n";
        out += "endbfchar\n";
    }
    out += "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n";
    return doc_.addStream("", out);
}

bool Fonts::writeEmbedded(Font& f, std::string& error) {
    const gfx::Face& face = *f.face;
    const bool cff = f.kind == Kind::Cff;
    const std::string program = subsetFont(face, f.glyphs, cff);
    if (program.empty()) {
        error = "the font \"" + face.family() + "\" could not be embedded";
        return false;
    }
    const std::string plain = postScriptName(face);
    const std::string font = name(subsetTag(plain, f.glyphs) + plain);
    const int file = cff ? doc_.addStream("/Subtype /CIDFontType0C", program)
                         : doc_.addStream("/Length1 " + std::to_string(program.size()), program);

    const gfx::FontMetrics m = face.metrics(1000, gfx::Hint::None);
    double box[4] = {0, -m.descent, 1000, -m.ascent};
    if (const std::vector<uint8_t> head = face.table(tagOf("head")); head.size() >= 54) {
        const auto s16 = [&](size_t at) { return double(int16_t(head[at] << 8 | head[at + 1])); };
        const double upem = std::max(1, int(head[18]) << 8 | int(head[19]));
        for (int k = 0; k < 4; ++k) box[k] = s16(36 + size_t(k) * 2) * 1000 / upem;
    }
    std::string descriptor = "<< /Type /FontDescriptor /FontName " + font + " /Flags " +
                             std::to_string(4 | (face.style().italic ? 64 : 0)) + " /FontBBox [";
    putNums(descriptor, {box[0], box[1], box[2], box[3]}, 0);
    descriptor += "] /ItalicAngle " + std::string(face.style().italic ? "-12" : "0") + " /Ascent " + num(-m.ascent, 0) +
                  " /Descent " + num(-m.descent, 0) + " /CapHeight " +
                  num(m.capHeight > 0 ? m.capHeight : -m.ascent * 0.8, 0) + " /StemV " +
                  std::to_string(face.style().weight >= 600 ? 140 : 80) + (cff ? " /FontFile3 " : " /FontFile2 ") +
                  Doc::ref(file) + " >>";
    const int described = doc_.add(std::move(descriptor));

    std::string cid = "<< /Type /Font /Subtype " + std::string(cff ? "/CIDFontType0" : "/CIDFontType2") + " /BaseFont " + font +
                      " /CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> /FontDescriptor " +
                      Doc::ref(described) + (cff ? "" : " /CIDToGIDMap /Identity") + " /DW 1000 /W [0 [";
    for (size_t k = 0; k < f.widths.size(); ++k) cid += (k ? " " : "") + std::to_string(f.widths[k]);
    cid += "]] >>";
    const int descendant = doc_.add(std::move(cid));
    const int unicode = writeToUnicode(f);
    doc_.set(f.object, "<< /Type /Font /Subtype /Type0 /BaseFont " + font + " /Encoding /Identity-H /DescendantFonts [" +
                           Doc::ref(descendant) + "] /ToUnicode " + Doc::ref(unicode) + " >>");
    return true;
}

void Fonts::writeOutlines(Font& f) {
    std::string procs, codes, widths;
    for (size_t k = 0; k < f.glyphs.size(); ++k) {
        std::string proc = std::to_string(f.widths[k]) + " 0 ";
        gfx::Path outline;
        if (!f.unseen) outline = f.face->outline(f.glyphs[k], 1000, gfx::Hint::None);
        if (outline.empty()) {
            proc += "0 0 0 0 d1\n";
        } else {
            const gfx::Matrix up = gfx::Matrix::scale(1, -1);
            const gfx::IRect b = up.map(outline.controlBounds()).roundOut();
            putNums(proc, {double(b.left), double(b.top), double(b.right), double(b.bottom)});
            proc += "d1\n";
            if (putPath(proc, outline, up, 1)) proc += outline.rule == gfx::FillRule::EvenOdd ? "f*\n" : "f\n";
        }
        const std::string glyph = "/g" + std::to_string(k);
        procs += glyph + " " + Doc::ref(doc_.addStream("", proc)) + " ";
        codes += glyph + " ";
        widths += std::to_string(f.widths[k]) + " ";
    }
    const int unicode = writeToUnicode(f);
    doc_.set(f.object, "<< /Type /Font /Subtype /Type3 /FontBBox [0 0 0 0] /FontMatrix [0.001 0 0 0.001 0 0] /Resources << >> "
                       "/FirstChar 0 /LastChar " + std::to_string(f.glyphs.size() - 1) + " /Widths [" + widths +
                           "] /Encoding << /Type /Encoding /Differences [0 " + codes + "] >> /CharProcs << " + procs +
                           ">> /ToUnicode " + Doc::ref(unicode) + " >>");
}

bool Fonts::finish(std::string& error) {
    for (Font& f : fonts_) {
        if (f.kind == Kind::Outlines) writeOutlines(f);
        else if (!writeEmbedded(f, error)) return false;
    }
    return true;
}

} // namespace bro::pdf::write
