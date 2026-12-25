#include "render/small_caps.h"

#include "gfx/font_adjusted.h"

#include "layout/text_case.h"

#include <hb-aat.h>
#include <hb-ot.h>
#include <hb.h>

#include <algorithm>
#include <iterator>
#include <utility>

namespace bro::render {

namespace {

constexpr float kSmaller = 0.7f;

char32_t capitalOf(char32_t c) { return static_cast<char32_t>(htmlayout::layout::upperCase(static_cast<uint32_t>(c))); }

bool hasAppleSetting(hb_face_t* face, unsigned type, unsigned setting) {
    for (unsigned from = 0;;) {
        hb_aat_layout_feature_selector_info_t found[16];
        unsigned count = static_cast<unsigned>(std::size(found));
        hb_aat_layout_feature_type_get_selector_infos(face, static_cast<hb_aat_layout_feature_type_t>(type), from, &count,
                                                      found, nullptr);
        for (unsigned i = 0; i < count; ++i)
            if (static_cast<unsigned>(found[i].enable) == setting) return true;
        if (count < std::size(found)) return false;
        from += count;
    }
}

// The same features where a font has Apple's tables (Hoefler Text, Baskerville),
// which HarfBuzz goes by before OpenType's: a type and its setting, numbered as
// HarfBuzz's own table has them.
bool hasAppleFeature(hb_face_t* face, uint32_t feature) {
    constexpr unsigned kLetterCase = 3, kLowerCase = 37, kUpperCase = 38;
    switch (feature) {
        case HB_TAG('s', 'm', 'c', 'p'): return hasAppleSetting(face, kLowerCase, 1) || hasAppleSetting(face, kLetterCase, 3);
        case HB_TAG('p', 'c', 'a', 'p'): return hasAppleSetting(face, kLowerCase, 2);
        case HB_TAG('c', '2', 's', 'c'): return hasAppleSetting(face, kUpperCase, 1);
        case HB_TAG('c', '2', 'p', 'c'): return hasAppleSetting(face, kUpperCase, 2);
        case HB_TAG('u', 'n', 'i', 'c'): return hasAppleSetting(face, kLetterCase, 14);
        default: return false;
    }
}

} // namespace

SmallCapsWanted smallCapsWanted(std::string_view cssFeatures) {
    SmallCapsWanted out;
    std::size_t entry = cssFeatures.find("cap=");
    // ("pcap=1" has it too.)
    while (entry != std::string_view::npos && entry > 0 && cssFeatures[entry - 1] != ',') entry = cssFeatures.find("cap=", entry + 1);
    if (entry == std::string_view::npos || entry + 4 >= cssFeatures.size()) return out;
    const char which = cssFeatures[entry + 4];
    const bool petite = cssFeatures.find("pcap=1") != std::string_view::npos;
    out.small = which == '1' || which == '2';
    out.capitals = which == '2' || which == '3';
    out.smallFeature = petite ? HB_TAG('p', 'c', 'a', 'p') : HB_TAG('s', 'm', 'c', 'p');
    out.capitalsFeature = which == '3' ? HB_TAG('u', 'n', 'i', 'c')
                          : petite     ? HB_TAG('c', '2', 'p', 'c')
                                       : HB_TAG('c', '2', 's', 'c');
    return out;
}

bool SmallCaps::has(const gfx::Face& face, uint32_t feature) {
    const auto [it, fresh] = has_.try_emplace(static_cast<uint64_t>(face.id()) << 32 | feature, false);
    if (!fresh) return it->second;
    hb_face_t* const hb = face.harfbuzz();
    if (hb_aat_layout_has_substitution(hb)) return it->second = hasAppleFeature(hb, feature);
    for (unsigned from = 0;;) {
        hb_tag_t tags[32];
        unsigned count = static_cast<unsigned>(std::size(tags));
        hb_ot_layout_table_get_feature_tags(hb, HB_OT_TAG_GSUB, from, &count, tags);
        if (std::find(tags, tags + count, static_cast<hb_tag_t>(feature)) != tags + count) return it->second = true;
        if (count < std::size(tags)) return false;
        from += count;
    }
}

gfx::FaceRef SmallCaps::faceFor(const gfx::FaceRef& face, char32_t c, const SmallCapsWanted& wanted) {
    if (!face || !wanted) return face;
    const bool letterSmall = wanted.small && capitalOf(c) != c;
    const bool letterCapital =
        !letterSmall && wanted.capitals && htmlayout::layout::lowerCase(static_cast<uint32_t>(c)) != static_cast<uint32_t>(c);
    if (!letterSmall && !letterCapital) return face;
    if (has(*face, letterSmall ? wanted.smallFeature : wanted.capitalsFeature)) return face;
    // (A font may have the small letter and not its capital.)
    if (letterSmall && face->glyph(capitalOf(c)) == 0) return face;
    gfx::FaceRef& made = made_[face->id()];
    if (!made) {
        gfx::FaceChanges how;
        how.as = capitalOf;
        how.size = kSmaller;
        made = gfx::changed(face, std::move(how));
    }
    return made;
}

} // namespace bro::render
