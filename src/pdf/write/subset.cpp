#include "pdf/write/subset.h"

#include <hb-ot.h>
#include <hb-subset.h>
#include <hb.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace bro::pdf::write {

namespace {

// ---- A CFF table's charset --------------------------------------------------------
//
// A CIDFont picks glyphs by CID. In a CFF font whose glyphs are named, that is
// their number; in one keyed by CID it is what the charset says, which is made
// here to say the same.

struct Index {
    size_t data = 0;     // of its first object
    size_t length = 0;   // of that object
    size_t end = 0;
    bool empty = true;
};

std::optional<Index> indexAt(const std::string& b, size_t at) {
    const auto u8 = [&](size_t k) { return size_t(static_cast<unsigned char>(b[k])); };
    if (at + 2 > b.size()) return std::nullopt;
    const size_t count = u8(at) << 8 | u8(at + 1);
    Index out;
    if (count == 0) {
        out.end = at + 2;
        return out;
    }
    if (at + 3 > b.size()) return std::nullopt;
    const size_t size = u8(at + 2), offsets = at + 3;
    if (size < 1 || size > 4 || offsets + (count + 1) * size > b.size()) return std::nullopt;
    const auto offset = [&](size_t k) {
        size_t v = 0;
        for (size_t j = 0; j < size; ++j) v = v << 8 | u8(offsets + k * size + j);
        return v;
    };
    const size_t base = offsets + (count + 1) * size - 1;
    out.empty = false;
    out.data = base + offset(0);
    out.length = offset(1) - offset(0);
    out.end = base + offset(count);
    if (offset(1) < offset(0) || out.data + out.length > b.size() || out.end > b.size()) return std::nullopt;
    return out;
}

struct TopDict {
    bool cid = false;
    size_t charset = 0, charstrings = 0;
};

TopDict readTopDict(const std::string& b, size_t from, size_t length) {
    TopDict out;
    int64_t last = 0;
    size_t i = from;
    const size_t end = from + length;
    const auto u8 = [&](size_t k) { return k < end ? int(static_cast<unsigned char>(b[k])) : 0; };
    while (i < end) {
        const int c = u8(i++);
        if (c == 28) {
            last = int16_t(u8(i) << 8 | u8(i + 1));
            i += 2;
        } else if (c == 29) {
            last = int32_t(uint32_t(u8(i)) << 24 | uint32_t(u8(i + 1)) << 16 | uint32_t(u8(i + 2)) << 8 | uint32_t(u8(i + 3)));
            i += 4;
        } else if (c == 30) {
            while (i < end) {
                const int two = u8(i++);
                if ((two & 15) == 15 || two >> 4 == 15) break;
            }
        } else if (c >= 32 && c <= 246) {
            last = c - 139;
        } else if (c >= 247 && c <= 250) {
            last = (c - 247) * 256 + u8(i++) + 108;
        } else if (c >= 251 && c <= 254) {
            last = -(c - 251) * 256 - u8(i++) - 108;
        } else if (c == 12) {
            if (u8(i++) == 30) out.cid = true;
        } else if (c == 15) {
            out.charset = size_t(std::max<int64_t>(0, last));
        } else if (c == 17) {
            out.charstrings = size_t(std::max<int64_t>(0, last));
        }
    }
    return out;
}

bool numberGlyphsInOrder(std::string& cff) {
    if (cff.size() < 4) return false;
    const auto names = indexAt(cff, static_cast<unsigned char>(cff[2]));
    if (!names) return false;
    const auto tops = indexAt(cff, names->end);
    if (!tops || tops->empty) return false;
    const TopDict top = readTopDict(cff, tops->data, tops->length);
    if (!top.cid) return true;
    if (top.charstrings == 0 || top.charstrings + 2 > cff.size()) return false;
    const size_t glyphs = size_t(static_cast<unsigned char>(cff[top.charstrings])) << 8 |
                          size_t(static_cast<unsigned char>(cff[top.charstrings + 1]));
    if (glyphs <= 1) return true;
    if (top.charset <= 2) return false;   // one of those every reader knows, which this cannot be
    // No longer than any charset for as many glyphs.
    std::string to;
    if (glyphs == 2) to = std::string("\0\0\1", 3);
    else if (glyphs - 2 <= 255) to = std::string("\1\0\1", 3) + char(glyphs - 2);
    else to = std::string("\2\0\1", 3) + char((glyphs - 2) >> 8) + char((glyphs - 2) & 0xFF);
    if (top.charset + to.size() > cff.size()) return false;
    cff.replace(top.charset, to.size(), to);
    return true;
}

std::string bytesOf(hb_blob_t* blob) {
    unsigned length = 0;
    const char* data = hb_blob_get_data(blob, &length);
    std::string out = data && length ? std::string(data, length) : std::string();
    hb_blob_destroy(blob);
    return out;
}

// A face over `from`'s tables, each held for as long as this is: HarfBuzz's
// subsetter keeps pointers into a table after it has let go of its blob, and
// a gfx::Face makes a new copy each time it is asked.
class HeldFace {
public:
    explicit HeldFace(hb_face_t* from) : from_(from) {
        face_ = hb_face_create_for_tables(
            [](hb_face_t*, hb_tag_t tag, void* self) -> hb_blob_t* {
                auto& held = *static_cast<HeldFace*>(self);
                auto [at, fresh] = held.tables_.try_emplace(tag, nullptr);
                if (fresh) at->second = hb_face_reference_table(held.from_, tag);
                return hb_blob_reference(at->second);
            },
            this, nullptr);
        hb_face_set_upem(face_, hb_face_get_upem(from));
    }
    ~HeldFace() {
        hb_face_destroy(face_);
        for (auto& [tag, blob] : tables_) hb_blob_destroy(blob);
    }
    HeldFace(const HeldFace&) = delete;
    HeldFace& operator=(const HeldFace&) = delete;
    hb_face_t* get() const { return face_; }

private:
    hb_face_t* from_;
    hb_face_t* face_ = nullptr;
    std::map<hb_tag_t, hb_blob_t*> tables_;
};

} // namespace

std::string subsetFont(const gfx::Face& face, std::span<const uint16_t> glyphs, bool cff) {
    const HeldFace held(face.harfbuzz());
    hb_face_t* source = held.get();
    hb_subset_input_t* input = hb_subset_input_create_or_fail();
    if (!input) return {};
    hb_set_t* keep = hb_subset_input_glyph_set(input);
    hb_map_t* places = hb_subset_input_old_to_new_glyph_mapping(input);
    for (size_t k = 0; k < glyphs.size(); ++k) {
        hb_set_add(keep, glyphs[k]);
        hb_map_set(places, glyphs[k], hb_codepoint_t(k));
    }
    hb_subset_input_set_flags(input, HB_SUBSET_FLAGS_NOTDEF_OUTLINE | HB_SUBSET_FLAGS_NO_LAYOUT_CLOSURE |
                                         HB_SUBSET_FLAGS_NO_BIDI_CLOSURE);
    // A reader of PDFs needs outlines, their measures and their hints.
    hb_set_t* drop = hb_subset_input_set(input, HB_SUBSET_SETS_DROP_TABLE_TAG);
    static constexpr const char* kDropped[] = {
        "GSUB", "GPOS", "GDEF", "BASE", "JSTF", "MATH", "kern", "morx", "mort", "kerx", "trak", "STAT", "COLR",
        "CPAL", "CBDT", "CBLC", "EBDT", "EBLC", "EBSC", "sbix", "SVG ", "DSIG", "cmap", "name", "post", "OS/2",
        "VDMX", "hdmx", "LTSH", "PCLT", "gasp", "meta", "vhea", "vmtx", "VORG", "MERG"};
    for (const char* tag : kDropped) hb_set_add(drop, hb_tag_from_string(tag, 4));
    if (hb_ot_var_has_data(source)) {
        hb_subset_input_pin_all_axes_to_default(input, source);
        for (const auto& [tag, value] : face.axes()) hb_subset_input_pin_axis_location(input, source, tag, value);
    }
    hb_face_t* made = hb_subset_or_fail(source, input);
    hb_subset_input_destroy(input);
    if (!made) return {};
    std::string out;
    if (cff) {
        out = bytesOf(hb_face_reference_table(made, HB_TAG('C', 'F', 'F', ' ')));
        if (!out.empty() && !numberGlyphsInOrder(out)) out.clear();
    } else {
        out = bytesOf(hb_face_reference_blob(made));
    }
    hb_face_destroy(made);
    return out;
}

std::string subsetForText(const gfx::Face& face, std::span<const char32_t> characters) {
    // fsType: 2 alone is a licence that must be asked for, 0x100 forbids
    // subsets and 0x200 anything but bitmaps.
    if (const std::vector<uint8_t> os2 = face.table(HB_TAG('O', 'S', '/', '2')); os2.size() >= 10) {
        const unsigned type = unsigned(os2[8]) << 8 | os2[9];
        if ((type & 0xF) == 2 || (type & 0x300)) return {};
    }
    const HeldFace held(face.harfbuzz());
    hb_face_t* source = held.get();
    hb_subset_input_t* input = hb_subset_input_create_or_fail();
    if (!input) return {};
    hb_set_t* keep = hb_subset_input_unicode_set(input);
    for (const char32_t c : characters) hb_set_add(keep, hb_codepoint_t(c));
    if (hb_ot_var_has_data(source)) {
        hb_subset_input_pin_all_axes_to_default(input, source);
        for (const auto& [tag, value] : face.axes()) hb_subset_input_pin_axis_location(input, source, tag, value);
    }
    hb_face_t* made = hb_subset_or_fail(source, input);
    hb_subset_input_destroy(input);
    if (!made) return {};
    std::string out = bytesOf(hb_face_reference_blob(made));
    hb_face_destroy(made);
    return out;
}

} // namespace bro::pdf::write
