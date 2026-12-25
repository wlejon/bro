#include "layout/svg_image.h"
#include "layout/svg_common.h"
#include "layout/svg_paint.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/svg_animation.h"
#include "render/animated_image.h"
#include "render/command_buffer.h"
#include "render/font_generation.h"
#include "render/image_store.h"
#include "render/recording_renderer.h"
#include "render/renderer.h"
#include "render/svg_image.h"
#include "util/string_utils.h"

#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

namespace bro::layout {

namespace {

// One parsed SVG image: its document, the box mapping, and the data: images
// its <image>s decoded.
struct SvgImageDoc {
    std::unique_ptr<dom::Document> doc;
    const dom::Element* root = nullptr;
    float intrinsicW = 0, intrinsicH = 0;
    bool hasViewBox = false;
    std::unordered_map<std::string, std::shared_ptr<const render::DecodedImage>> images;
};

std::shared_ptr<SvgImageDoc> parseSvgImage(const char* data, size_t len) {
    auto out = std::make_shared<SvgImageDoc>();
    out->doc = std::make_unique<dom::Document>(dom::Document::Unlisted{});
    // (engine/default_styles.h says the same to a page's SVG.)
    out->doc->addUserAgentSheet("svg, marker, symbol, pattern { overflow: hidden }"
                                "svg *, svg { transform-origin: 0 0 }");
    if (!out->doc->parseXml(std::string(data, len))) return nullptr;
    dom::Element* root = out->doc->documentElement();
    if (!root || svgcommon::lower(root->tagName()) != "svg") return nullptr;
    // Its <style> sheets join the cascade, then every element is styled.
    out->doc->markElementStructureDirty();
    out->doc->resolveStyles();
    out->root = root;
    render::svgIntrinsicSize(data, len, out->intrinsicW, out->intrinsicH);
    float vb[4];
    out->hasViewBox = render::svgViewBox(data, len, vb);
    return out;
}

// A data: URI's bytes (base64 or percent-encoded); empty for anything else.
std::vector<uint8_t> dataUriBytes(const std::string& uri) {
    if (uri.compare(0, 5, "data:") != 0) return {};
    const size_t comma = uri.find(',');
    if (comma == std::string::npos) return {};
    const std::string meta = uri.substr(5, comma - 5);
    const std::string body = uri.substr(comma + 1);
    if (meta.find(";base64") != std::string::npos) return util::base64Decode(body);
    std::vector<uint8_t> out;
    for (size_t i = 0; i < body.size(); ++i) {
        if (body[i] == '%' && i + 2 < body.size() &&
            std::isxdigit(static_cast<unsigned char>(body[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(body[i + 2]))) {
            out.push_back(static_cast<uint8_t>(std::strtol(body.substr(i + 1, 2).c_str(), nullptr, 16)));
            i += 2;
        } else {
            out.push_back(static_cast<uint8_t>(body[i]));
        }
    }
    return out;
}

void paintDoc(render::Renderer* r, SvgImageDoc& d, float x, float y, float w, float h, bool stretch = false) {
    if (!d.root || w <= 0 || h <= 0) return;
    SvgImageDoc* dp = &d;
    SvgImageResolver images = [dp](const std::string& href) -> std::shared_ptr<const render::DecodedImage> {
        auto it = dp->images.find(href);
        if (it != dp->images.end()) return it->second;
        std::shared_ptr<const render::DecodedImage> img;
        std::vector<uint8_t> bytes = dataUriBytes(href);
        if (!bytes.empty()) {
            auto decoded = std::make_shared<render::DecodedImage>();
            std::string err;
            // An SVG inside an SVG image would recurse without bound; SVG
            // images do not nest here.
            if (!render::looksLikeSvg(reinterpret_cast<const char*>(bytes.data()), bytes.size()) &&
                render::decodeImageData(bytes.data(), bytes.size(), true, *decoded, err))
                img = decoded;
        }
        dp->images[href] = img;
        return img;
    };
    r->save();
    r->setClip(x, y, w, h);
    if (d.hasViewBox) {
        paintSvgSubtree(r, d.root, x, y, w, h, images, stretch);
    } else {
        // No viewBox: the content is in px of the intrinsic size (or of the
        // box when it has none), scaled into the box.
        const float iw = d.intrinsicW > 0 ? d.intrinsicW : w;
        const float ih = d.intrinsicH > 0 ? d.intrinsicH : h;
        r->translate(x, y);
        r->scale(w / iw, h / ih);
        paintSvgSubtree(r, d.root, 0, 0, iw, ih, images);
    }
    r->restore();
}

bool painter(render::Renderer* r, const char* data, size_t len, float w, float h) {
    auto doc = parseSvgImage(data, len);
    if (!doc) return false;
    paintDoc(r, *doc, 0, 0, w, h);
    return true;
}

} // namespace

bool paintSvgImage(render::Renderer* r, const render::DecodedImage& img, float x, float y, float w, float h, bool stretch) {
    if (!r || img.svgMarkup.empty()) return false;
    // Parsed once per image (the page thread's), bounded: an evicted image
    // reparses if it paints again. Recorded once per image and size too: a
    // recording renderer gets the commands it recorded the first time, at
    // the box's corner, rather than a walk of the document every repaint.
    // A new decode is a new image (its pixels id), so a changed image
    // records again.
    struct Entry {
        std::shared_ptr<SvgImageDoc> doc;
        float recW = 0, recH = 0;
        bool stretched = false;
        uint64_t fontGen = 0;
        double start = -1, time = 0;   // its animations' clock
        std::shared_ptr<const render::CommandBuffer> recorded;
    };
    thread_local std::unordered_map<uint64_t, Entry> cache;
    auto it = cache.find(img.id);
    if (it == cache.end()) {
        if (cache.size() >= 256) cache.clear();
        it = cache.emplace(img.id, Entry{parseSvgImage(img.svgMarkup.data(), img.svgMarkup.size())}).first;
    }
    Entry& e = it->second;
    if (!e.doc) return false;
    // Its own animations run on the clock animated images do, from when it is
    // first painted, and only while it is painted.
    dom::SvgAnimations* svg = e.doc->doc->svgAnimations();
    const bool animated = svg && svg->any();
    if (animated) {
        const double now = render::imageAnimationClock();
        if (e.start < 0) e.start = now;
        if (now - e.start != e.time) {
            e.time = now - e.start;
            e.doc->doc->setAnimationClock([t = e.time] { return t; });
            e.doc->doc->resolveStyles();
            svg->takeEvents();
            if (svg->takeChanged()) e.recorded.reset();
        }
        if (svg->animating()) render::scheduleImageRepaint(e.doc.get(), now + 1.0);
    }
    auto* rec = dynamic_cast<render::RecordingRenderer*>(r);
    if (!rec) {
        paintDoc(r, *e.doc, x, y, w, h, stretch);
        return animated;
    }
    const uint64_t curFontGen = render::fontGeneration();
    if (!e.recorded || e.recW != w || e.recH != h || e.stretched != stretch || e.fontGen != curFontGen) {
        auto span = std::make_shared<render::CommandBuffer>();
        render::CommandBuffer* outer = rec->buffer();
        rec->setBuffer(span.get());
        paintDoc(rec, *e.doc, 0, 0, w, h, stretch);
        rec->setBuffer(outer);
        e.recorded = std::move(span);
        e.recW = w;
        e.recH = h;
        e.stretched = stretch;
        e.fontGen = curFontGen;
    }
    rec->save();
    rec->translate(x, y);
    rec->recordSpan(e.recorded);
    rec->restore();
    return animated;
}

bool paintSvgImageFitted(render::Renderer* r, const render::DecodedImage& img, float x, float y, float w, float h,
                         const std::string& preserveAspectRatio) {
    float iw = static_cast<float>(img.width), ih = static_cast<float>(img.height);
    if (float vb[4]; !(iw > 0 && ih > 0) && render::svgViewBox(img.svgMarkup.data(), img.svgMarkup.size(), vb)) {
        iw = vb[2];
        ih = vb[3];
    }
    if (!r || !(iw > 0) || !(ih > 0)) return paintSvgImage(r, img, x, y, w, h);
    const gfx::Matrix fit =
        svgcommon::viewportMatrix(w, h, "0 0 " + std::to_string(iw) + " " + std::to_string(ih), preserveAspectRatio);
    r->save();
    r->setClip(x, y, w, h);
    r->translate(x + fit.e, y + fit.f);
    bool moves;
    if (std::abs(fit.a - fit.d) <= 1e-4f * std::abs(fit.a)) {
        moves = paintSvgImage(r, img, 0, 0, iw * fit.a, ih * fit.d, true);
    } else {
        r->scale(fit.a, fit.d);
        moves = paintSvgImage(r, img, 0, 0, iw, ih, true);
    }
    r->restore();
    return moves;
}

void installSvgImagePainter() { render::setSvgPainter(&painter); }

} // namespace bro::layout
