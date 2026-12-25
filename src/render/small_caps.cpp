#include "render/small_caps.h"

#include "gfx/font_adjusted.h"

#include "layout/text_case.h"

#include <hb-ot.h>
#include <hb.h>

#include <algorithm>
#include <iterator>
#include <utility>

namespace bro::render {

namespace {

constexpr float kSmaller = 0.7f;

char32_t capitalOf(char32_t c) { return static_cast<char32_t>(htmlayout::layout::upperCase(static_cast<uint32_t>(c))); }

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
