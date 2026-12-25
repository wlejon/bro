// bro.svg (js/svg_export.js), and `__bro_geometry.svgExport`, what it asks the
// engine for:
//
//   fontFaces(...texts)   @font-face rules for the text of these <text>
//                         elements, each a WOFF2 file with the characters
//                         it has here. A family that is a generic keyword
//                         (sans-serif) is named "embedded sans-serif"
//   dataUrl(url)          a blob: URL's bytes as a data: URL, or undefined

#include "bronze_host/host_svg_dom_hooks.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "dom/document.h"
#include "dom/element.h"
#include "embed/embed.h"
#include "engine/engine.h"
#include "gfx/font.h"
#include "gfx/woff.h"
#include "layout/svg_text.h"
#include "pdf/write/subset.h"
#include "render/font_family.h"
#include "render/renderer.h"
#include "util/object_url.h"
#include "util/string_utils.h"

#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

extern "C" void bro_svg_export_main();

namespace bro::bronze_host {

namespace {

// Text the shaper has taken already, so well formed; anything else is passed over.
std::vector<char32_t> charactersOf(std::string_view s) {
    std::vector<char32_t> out;
    for (size_t i = 0; i < s.size();) {
        const auto lead = static_cast<unsigned char>(s[i++]);
        const int more = lead < 0x80 ? 0 : lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : -1;
        if (more < 0) continue;
        char32_t c = more == 0 ? lead : lead & (0x3F >> more);
        for (int k = 0; k < more && i < s.size(); ++k) c = c << 6 | (static_cast<unsigned char>(s[i++]) & 0x3F);
        if (c >= 0x20) out.push_back(c);
    }
    return out;
}

// The first name in a font-family value, which is the one a rule can stand for.
std::string firstFamily(const std::string& list) {
    std::string name = util::trim(list.substr(0, list.find(',')));
    if (name.size() >= 2 && (name.front() == '"' || name.front() == '\'')) return name.substr(1, name.size() - 2);
    static const std::set<std::string> kGeneric{"serif", "sans-serif", "monospace", "cursive", "fantasy", "system-ui",
                                                "math", "ui-serif", "ui-sans-serif", "ui-monospace", "ui-rounded", "emoji"};
    const std::string low = util::toLower(name);
    return kGeneric.count(low) ? "embedded " + low : name;
}

struct Rule {
    std::string family;
    int weight = 400;
    bool italic = false;
    auto operator<=>(const Rule&) const = default;
};
struct Part {
    gfx::FaceRef face;
    std::set<char32_t> characters;
};
using Parts = std::map<uint32_t, Part>;   // by face id

void addRun(const layout::SvgTextRun& run, const render::FontFaceList* faces, std::map<Rule, Parts>& rules) {
    const gfx::FontStyle style{run.font.weight, run.font.italic};
    const gfx::Font font = render::resolveFont(run.font.family, run.font.size, style, faces, true);
    if (!font.face) return;
    // What is made bold or slanted here is said to be neither, so that it is
    // there too.
    const Rule rule{firstFamily(run.font.family), font.bold ? 400 : style.weight, style.italic && font.skewX == 0};
    for (const char32_t c : charactersOf(run.text)) {
        gfx::FaceRef face = font.face;
        if (gfx::FaceRef before = font.more ? font.more->faceBefore(c) : nullptr) {
            face = std::move(before);
        } else if (face->glyph(c) == 0) {
            gfx::FaceRef other = font.more ? font.more->faceWith(c) : nullptr;
            if (!other) other = gfx::matchCharacter(font.face->family(), style, c);
            if (other && other->glyph(c) != 0) face = std::move(other);
        }
        Part& part = rules[rule][face->id()];
        part.characters.insert(c);
        if (!part.face) part.face = std::move(face);
    }
}

std::string unicodeRange(const std::set<char32_t>& characters) {
    std::string out;
    for (auto it = characters.begin(); it != characters.end();) {
        const char32_t first = *it;
        char32_t last = first;
        while (++it != characters.end() && *it == last + 1) last = *it;
        char text[40];
        if (first == last) std::snprintf(text, sizeof(text), "U+%X", static_cast<unsigned>(first));
        else std::snprintf(text, sizeof(text), "U+%X-%X", static_cast<unsigned>(first), static_cast<unsigned>(last));
        if (!out.empty()) out += ", ";
        out += text;
    }
    return out;
}

std::string ruleText(const Rule& rule, const Part& part, bool alone) {
    const std::vector<char32_t> characters(part.characters.begin(), part.characters.end());
    const std::string font = pdf::write::subsetForText(*part.face, characters);
    if (font.empty()) return {};
    std::string error;
    const std::vector<uint8_t> packed =
        gfx::packWoff2({reinterpret_cast<const uint8_t*>(font.data()), font.size()}, 9, error);
    if (packed.empty()) return {};
    std::string name;
    for (const char c : rule.family) {
        if (c == '"' || c == '\\') name += '\\';
        name += c;
    }
    std::string out = "@font-face { font-family: \"" + name + "\"; font-weight: " + std::to_string(rule.weight) +
                      "; font-style: " + (rule.italic ? "italic" : "normal") + ";";
    if (part.face->sizeAdjust() != 1) {
        char text[48];
        std::snprintf(text, sizeof(text), " size-adjust: %g%%;", static_cast<double>(part.face->sizeAdjust()) * 100);
        out += text;
    }
    if (!alone) out += " unicode-range: " + unicodeRange(part.characters) + ";";
    out += " src: url(\"data:font/woff2;base64," + util::base64Encode(packed.data(), packed.size()) + "\") format(\"woff2\"); }\n";
    return out;
}

}  // namespace

void installSvgExportModule() {
    ObjectBuilder b;
    b.def("fontFaces", 1, [](Value, std::span<const Value> a) {
        engine::Engine* eng = hostEngine();
        if (!eng || !eng->renderer()) return ev::fromUtf8("");
        const render::FontFaces faces = eng->renderer()->fontFaces();
        layout::RendererTextMeasurer measurer(eng->renderer());
        std::map<Rule, Parts> rules;
        for (size_t i = 0; i < a.size(); ++i) {
            const dom::Element* text = hostElementOf(argAt(a, i));
            if (!text || !text->document()) continue;
            if (i == 0) eng->flushLayoutForRead(text->document());
            for (const layout::SvgTextRun& run : layout::layoutSvgText(text, measurer)) addRun(run, faces.get(), rules);
        }
        std::string css;
        for (const auto& [rule, parts] : rules)
            for (const auto& [id, part] : parts) css += ruleText(rule, part, parts.size() == 1);
        return ev::fromUtf8(css);
    });
    b.def("dataUrl", 1, [](Value, std::span<const Value> a) {
        const std::string url = hostDomString(argAt(a, 0));
        std::vector<uint8_t> bytes;
        std::string type;
        if (!util::isObjectURL(url) || !util::inlineURLBytes(url, bytes, &type)) return ev::undefined();
        if (type.empty()) type = "application/octet-stream";
        return ev::fromUtf8("data:" + type + ";base64," + util::base64Encode(bytes.data(), bytes.size()));
    });
    if (ev::GlobalValue geometry = ev::globalValue("__bro_geometry"); geometry.found && ev::isObject(geometry.value))
        ev::setProperty(geometry.value, "svgExport", b.get());
    bronze::embed::runEntry(bro_svg_export_main);
}

}  // namespace bro::bronze_host
