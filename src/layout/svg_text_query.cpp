// Where each character of an SVG text element is: what getNumberOfChars,
// getStartPositionOfChar, getExtentOfChar and the rest of the interface answer
// from. The same runs that are painted, cut at the characters.

#include "layout/svg_text.h"
#include "layout/svg_common.h"
#include "dom/element.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace bro::layout {

std::vector<SvgCharBox> svgTextChars(const dom::Element* el, SvgTextMeasurer& m) {
    std::vector<SvgCharBox> out;
    const dom::Element* root = el;
    while (root && svgcommon::lower(root->tagName()) != "text") root = root->parentElement();
    if (!root) return out;

    std::vector<SvgTextRun> runs = layoutSvgText(root, m);
    size_t total = 0;
    for (const SvgTextRun& run : runs) total = std::max(total, run.firstChar + run.chars);
    std::vector<SvgCharBox> all(total);
    std::vector<uint8_t> inside(total, 0);

    for (const SvgTextRun& run : runs) {
        bool mine = false;
        for (const dom::Element* p = run.styleEl; p; p = p->parentElement()) {
            if (p == el) mine = true;
            if (p == el || p == root) break;
        }
        const bool rtl = run.direction == render::TextDirection::RTL;
        const float natural = m.advance(run.text, run.font, run.direction);
        const float stretch = natural > 0 && run.chars > 1 ? run.width / natural : 1.0f;
        const SvgPathMeasure measure(run.pathD);

        size_t at = run.firstChar, byte = 0;
        float before = 0;
        while (byte < run.text.size() && at < total) {
            size_t next = byte + 1;
            while (next < run.text.size() && (static_cast<unsigned char>(run.text[next]) & 0xC0) == 0x80) ++next;
            const size_t units = static_cast<unsigned char>(run.text[byte]) >= 0xF0 ? 2 : 1;
            const float after = next >= run.text.size()
                                    ? run.width
                                    : m.advance(run.text.substr(0, next), run.font, run.direction) * stretch;
            const float left = rtl ? run.width - after : before;
            const float right = rtl ? run.width - before : after;

            SvgCharBox box;
            box.advance = after - before;
            const gfx::Rect cell{0, -run.ascent, right - left, run.descent};
            gfx::Matrix place;
            if (run.pathD.empty()) {
                place = gfx::Matrix::translate(run.x, run.baseline) *
                        gfx::Matrix::rotate(run.rotate * 0.017453292519943295f) * gfx::Matrix::translate(left, 0);
                box.rotation = run.rotate;
            } else {
                gfx::Point pos, tan;
                if (measure.place(run.x + (left + right) * 0.5f, pos, tan)) {
                    const float angle = std::atan2(tan.y, tan.x);
                    place = gfx::Matrix::translate(pos.x, pos.y) * gfx::Matrix::rotate(angle) *
                            gfx::Matrix::translate((left - right) * 0.5f, run.baseline);
                    box.rotation = angle * 57.29577951f + run.rotate;
                }
            }
            box.start = place.map(gfx::Point{rtl ? right - left : 0, 0});
            box.end = place.map(gfx::Point{rtl ? 0 : right - left, 0});
            box.extent = place.map(cell);
            for (size_t u = 0; u < units && at < total; ++u, ++at) {
                all[at] = box;
                if (u) all[at].advance = 0;
                inside[at] = mine;
            }
            before = after;
            byte = next;
        }
    }
    for (size_t i = 0; i < total; ++i)
        if (inside[i]) out.push_back(all[i]);
    return out;
}

}  // namespace bro::layout
