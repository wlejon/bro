// bro.lottie's natives, on `__bro_lottie` for js/lottie.js:
//
//   readFile(path, id), readBytes(bytes or JSON, id)   a handle
//   info(handle), named(handle)
//   copy(handle)                                       one to edit
//   setColour(handle, where, colour, which), swapColour(handle, from, to),
//   setText(handle, where, text), setHidden(handle, where, hidden)
//   draw(ctx, handle, frame)
//
// A handle's animation is never changed once a canvas may have it: an edit
// replaces it with a changed copy.

#include "bronze_host/native_lottie.h"

#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_canvas2d.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/native_office.h"
#include "canvas/canvas_scene.h"
#include "engine/engine.h"
#include "lottie/model.h"
#include "office/archive.h"
#include "render/image_store.h"
#include "render/renderer.h"
#include "util/json_in.h"
#include "util/string_utils.h"

#include <css/color.h>

#include <algorithm>
#include <cstdio>

extern "C" void bro_lottie_main();
extern "C" void bro_lottie_write_main();
extern "C" void bro_lottie_record_main();

namespace bro::bronze_host {

namespace {

HostClass g_class;

constexpr uint64_t kMostBytes = 256ull << 20;

struct Handle {
    std::shared_ptr<const lottie::Animation> animation;
    std::vector<std::string> ids;   // of the animations its file has
};

Handle& handleAt(std::span<const Value> a, size_t i) {
    auto* h = static_cast<Handle*>(g_class.unwrap(argAt(a, i)));
    if (!h || !h->animation) ev::throwTypeError("bro.lottie: not a Lottie animation");
    return *h;
}
std::string textAt(std::span<const Value> a, size_t i) {
    return hasArg(a, i) && !ev::isNull(a[i]) ? hostDomString(a[i]) : std::string();
}
lottie::Color colourAt(std::span<const Value> a, size_t i) {
    const std::string s = textAt(a, i);
    htmlayout::css::Color c;
    if (!htmlayout::css::tryParseColor(s, c)) ev::throwTypeError("bro.lottie: '" + s + "' is not a colour");
    return lottie::Color::rgba8(c.r, c.g, c.b, c.a);
}

gfx::ImageRef decoded(const uint8_t* data, size_t n) {
    auto img = std::make_shared<render::DecodedImage>();
    std::string err;
    if (!render::decodeImageData(data, n, true, *img, err)) return nullptr;
    return render::pictureOf(img);
}
gfx::ImageRef embedded(const std::string& url) {
    const size_t comma = url.find(',');
    if (comma == std::string::npos || url.substr(0, comma).find(";base64") == std::string::npos) return nullptr;
    const std::vector<uint8_t> bytes = util::base64Decode(url.substr(comma + 1));
    return decoded(bytes.data(), bytes.size());
}

/// Text in the page's fonts, as outlines.
std::vector<lottie::Glyph> shaped(std::string_view text, const lottie::Font& font, float size) {
    std::vector<lottie::Glyph> out;
    engine::Engine* eng = hostEngine();
    render::Renderer* r = eng ? eng->renderer() : nullptr;
    if (!r) return out;
    const std::string family = font.family.empty() ? "sans-serif" : "\"" + font.family + "\", sans-serif";
    render::FontRef ref;
    ref.family = family;
    ref.size = size;
    ref.weight = font.weight;
    ref.italic = font.italic;
    ref.geometric = true;
    const render::ShapedRun* run = r->shapeText(text, ref, false);
    if (!run) return out;
    const auto clusters = run->clusterList();
    auto outlines = run->clusterOutlines();
    for (size_t i = 0; i < outlines.size() && i < clusters.size(); ++i) {
        lottie::Glyph g;
        g.text = std::string(run->text().substr(clusters[i].byteStart, clusters[i].byteEnd - clusters[i].byteStart));
        g.path = std::move(outlines[i].path);
        g.advance = outlines[i].advance;
        g.space = g.text == " " || g.text == "\t";
        out.push_back(std::move(g));
    }
    return out;
}

/// A path a file names beside itself, or nothing for one that leaves its folder.
bool below(const std::string& path) {
    if (path.empty() || path[0] == '/' || path[0] == '\\' || path.find(':') != std::string::npos) return false;
    return path.find("..") == std::string::npos;
}

bool readWhole(const std::string& path, std::vector<uint8_t>& out, std::string& err) {
    const auto source = office::fileSource(path, err);
    if (!source) return false;
    if (source->size() > kMostBytes) {
        err = "it is too large";
        return false;
    }
    out.resize(static_cast<size_t>(source->size()));
    if (!out.empty() && !source->read(0, out.data(), out.size())) {
        err = "it cannot be read";
        return false;
    }
    return true;
}

/// `folder` (with its slash) is where a file's pictures are; empty for bytes.
Value open(std::vector<uint8_t> bytes, const std::string& folder, const std::string& id) {
    std::string err;
    auto h = std::make_unique<Handle>();
    lottie::Outside outside;
    outside.shape = shaped;

    std::unique_ptr<office::Archive> zip;
    if (bytes.size() > 4 && bytes[0] == 'P' && bytes[1] == 'K') {
        office::ArchiveLimits limits;
        limits.maxEntryBytes = kMostBytes;
        limits.maxTotalBytes = kMostBytes * 4;
        zip = office::openZip(office::memorySource(std::move(bytes)), limits, err);
        if (!zip) return ev::throwError("bro.lottie: " + err);
        std::vector<uint8_t> text;
        util::JsonValue manifest;
        const int64_t at = zip->find("manifest.json");
        if (at < 0 || !zip->readAll(static_cast<size_t>(at), text, err) ||
            !util::parseJson({reinterpret_cast<const char*>(text.data()), text.size()}, manifest, &err))
            return ev::throwError("bro.lottie: this archive is no .lottie file: it has no manifest.json that can be read");
        for (const util::JsonValue& a : manifest.get("animations").array) h->ids.push_back(a.get("id").string);
        if (h->ids.empty()) return ev::throwError("bro.lottie: the .lottie file has no animation");
        std::string which = id;
        if (which.empty()) which = manifest.get("initial").get("animation").string;
        if (which.empty()) which = manifest.get("activeAnimationId").string;
        if (which.empty()) which = h->ids[0];
        int64_t found = -1;
        for (const std::string& name : {"a/" + which + ".json", "animations/" + which + ".json"})
            if (found < 0) found = zip->find(name);
        bytes.clear();
        if (found < 0) return ev::throwRangeError("bro.lottie: the .lottie file has no animation '" + which + "'");
        if (!zip->readAll(static_cast<size_t>(found), bytes, err)) return ev::throwError("bro.lottie: " + err);
    }
    outside.picture = [&](const std::string& src) -> gfx::ImageRef {
        if (src.starts_with("data:")) return embedded(src);
        std::vector<uint8_t> data;
        std::string why;
        if (zip) {
            const std::string file = src.substr(src.find_last_of('/') == std::string::npos ? 0 : src.find_last_of('/') + 1);
            for (const std::string& name : {"i/" + file, "images/" + file, src}) {
                const int64_t at = zip->find(name);
                if (at >= 0 && zip->readAll(static_cast<size_t>(at), data, why)) return decoded(data.data(), data.size());
            }
            return nullptr;
        }
        if (folder.empty() || !below(src)) return nullptr;
        const std::string path = readableAssetPath(folder + src);
        return readWhole(path, data, why) ? decoded(data.data(), data.size()) : nullptr;
    };
    h->animation = lottie::parse({reinterpret_cast<const char*>(bytes.data()), bytes.size()}, outside, err);
    if (!h->animation) return ev::throwError("bro.lottie: " + err);
    return g_class.createInstance(std::move(h));
}

Value readFile(Value, std::span<const Value> a) {
    const std::string given = textAt(a, 0), path = readableAssetPath(given);
    std::vector<uint8_t> bytes;
    std::string err;
    if (!readWhole(path, bytes, err)) return ev::throwError("bro.lottie: '" + given + "': " + err);
    const size_t slash = given.find_last_of("/\\");
    return open(std::move(bytes), slash == std::string::npos ? "./" : given.substr(0, slash + 1), textAt(a, 1));
}
Value readBytes(Value, std::span<const Value> a) {
    std::vector<uint8_t> bytes;
    if (!officeBytes(argAt(a, 0), bytes)) return ev::throwTypeError("bro.lottie: JSON, or the bytes of a .json or .lottie file, are needed");
    return open(std::move(bytes), "", textAt(a, 1));
}

Value strings(const std::vector<std::string>& v) {
    return hostArrayOf(v.size(), [&](size_t i) -> Value { return ev::fromUtf8(v[i]); });
}

Value info(Value, std::span<const Value> a) {
    const Handle& h = handleAt(a, 0);
    const lottie::Animation& m = *h.animation;
    ObjectBuilder o;
    o.set("name", ev::fromUtf8(m.name));
    o.set("version", ev::fromUtf8(m.version));
    o.set("width", ev::fromDouble(m.width));
    o.set("height", ev::fromDouble(m.height));
    o.set("frameRate", ev::fromDouble(m.rate));
    o.set("firstFrame", ev::fromDouble(m.in));
    o.set("lastFrame", ev::fromDouble(m.out));
    o.set("markers", hostArrayOf(m.markers.size(), [&](size_t i) -> Value {
        ObjectBuilder k;
        k.set("name", ev::fromUtf8(m.markers[i].name));
        k.set("start", ev::fromDouble(m.markers[i].start));
        k.set("duration", ev::fromDouble(m.markers[i].duration));
        return k.get();
    }));
    const std::vector<lottie::Layer>& layers = m.comps[0].layers;
    o.set("layers", hostArrayOf(layers.size(), [&](size_t i) -> Value { return ev::fromUtf8(layers[i].name); }));
    o.set("unsupported", strings(m.unsupported));
    o.set("animations", strings(h.ids));
    return o.get();
}

Value named(Value, std::span<const Value> a) {
    const std::vector<lottie::Named> all = lottie::named(*handleAt(a, 0).animation);
    return hostArrayOf(all.size(), [&](size_t i) -> Value {
        const lottie::Named& n = all[i];
        ObjectBuilder o;
        o.set("path", strings(n.path));
        o.set("kind", ev::fromUtf8(n.kind));
        o.set("colors", hostArrayOf(n.colours.size(), [&](size_t k) -> Value {
            const auto byte = [](float v) { return static_cast<unsigned>(std::clamp(v, 0.0f, 1.0f) * 255 + 0.5f); };
            char s[8];
            std::snprintf(s, sizeof s, "#%02x%02x%02x", byte(n.colours[k].r), byte(n.colours[k].g), byte(n.colours[k].b));
            return ev::fromUtf8(s);
        }));
        if (n.kind == "text") o.set("text", ev::fromUtf8(n.text));
        return o.get();
    });
}

Value copy(Value, std::span<const Value> a) { return g_class.createInstance(std::make_unique<Handle>(handleAt(a, 0))); }

/// `fn` on a copy that becomes the handle's; the number it changed.
template <class Fn>
Value edit(Handle& h, Fn&& fn) {
    auto next = std::make_shared<lottie::Animation>(*h.animation);
    const int changed = fn(*next);
    if (changed) h.animation = std::move(next);
    return ev::fromDouble(changed);
}

Value setColour(Value, std::span<const Value> a) {
    const std::string where = textAt(a, 1), which = textAt(a, 3);
    const lottie::Color c = colourAt(a, 2);
    return edit(handleAt(a, 0), [&](lottie::Animation& m) { return lottie::setColour(m, where, c, which); });
}
Value swapColour(Value, std::span<const Value> a) {
    const lottie::Color from = colourAt(a, 1), to = colourAt(a, 2);
    return edit(handleAt(a, 0), [&](lottie::Animation& m) { return lottie::swapColour(m, from, to); });
}
Value setText(Value, std::span<const Value> a) {
    const std::string where = textAt(a, 1), text = textAt(a, 2);
    lottie::Outside outside;
    outside.shape = shaped;
    return edit(handleAt(a, 0), [&](lottie::Animation& m) { return lottie::setText(m, where, text, outside); });
}
Value setHidden(Value, std::span<const Value> a) {
    const std::string where = textAt(a, 1);
    const bool hidden = boolAt(a, 2);
    return edit(handleAt(a, 0), [&](lottie::Animation& m) { return lottie::setHidden(m, where, hidden); });
}

// Drawn when the canvas replays its commands, on whichever thread that is: the
// animation it holds does not change.
Value draw(Value, std::span<const Value> a) {
    HostCanvas2DCell* cell = unwrapCanvas2D(argAt(a, 0));
    canvas::CanvasScene* scene = cell ? cell->scene() : nullptr;
    if (!scene) return ev::throwTypeError("bro.lottie: draw needs a 2D canvas context");
    const auto frame = static_cast<float>(numAt(a, 2));
    scene->drawVector([animation = handleAt(a, 1).animation, frame](gfx::Canvas& c) { lottie::draw(c, *animation, frame); });
    return ev::undefined();
}

}  // namespace

void installLottieModule() {
    g_class.install("LottieData", 0, [](Value, std::span<const Value>) -> Value {
        return ev::throwTypeError("LottieData: use bro.lottie.load or bro.lottie.open");
    }, [](ObjectBuilder&) {}, /*global=*/false);
    ObjectBuilder b;
    b.def("readFile", 2, readFile);
    b.def("readBytes", 2, readBytes);
    b.def("info", 1, info);
    b.def("named", 1, named);
    b.def("copy", 1, copy);
    b.def("setColour", 4, setColour);
    b.def("swapColour", 3, swapColour);
    b.def("setText", 3, setText);
    b.def("setHidden", 3, setHidden);
    b.def("draw", 3, draw);
    ev::setProperty(ev::globalValue("globalThis").value, "__bro_lottie", b.get());
    ev::runEntry(bro_lottie_main);
    ev::runEntry(bro_lottie_write_main);
    ev::runEntry(bro_lottie_record_main);
}

}  // namespace bro::bronze_host
