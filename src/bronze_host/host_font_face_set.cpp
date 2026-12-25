// `__bro_fonts` — the host half of CSS Font Loading (FontFace, document.fonts).
// The objects are JavaScript (js/font_face.js); what they are about is the
// engine's (engine/page_fonts.cpp), and this is the door:
//   add(family, says, bytes)    registers a font file's bytes, `says` its descriptors, "font-weight:700" on a
//                               line each: its number, 0 when they are none
//   remove(number)              takes it back
//   readable(bytes)             whether they are a font the renderers read
//   descriptor(name, value)     the value as CSS writes it; undefined when it is not one
//   makeSet(faces)              set by the module: a FontFaceSet over faces(), a document's @font-face
//                               rules as [{family, loaded, and the descriptors as FontFace names them}]

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "dom/document.h"
#include "engine/engine.h"

#include "css/font_face.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace bro::bronze_host {

namespace {

struct FaceInfo {
    std::string family;
    htmlayout::css::FontFaceDescriptors says;
    bool loaded;
};

// A part of the size as CSS writes it; `normal` below 0.
std::string partText(float part) {
    if (part < 0) return "normal";
    char text[32];
    std::snprintf(text, sizeof text, "%g%%", std::round(static_cast<double>(part) * 1e4) / 100);
    return text;
}

std::vector<FaceInfo> facesOf(dom::Document* doc) {
    std::vector<FaceInfo> out;
    if (!doc) return out;
    engine::Engine* eng = hostEngine();
    for (const auto& ff : doc->cascade().fontFaces()) {
        bool loaded = false;
        if (eng) {
            for (const auto& lf : eng->loadedFonts()) {
                if (lf.family == ff.family && lf.says == ff) loaded = true;
            }
        }
        out.push_back({ff.family, ff, loaded});
    }
    return out;
}

}  // namespace

void installFontHooks() {
    ObjectBuilder b;
    b.def("add", 3, [](Value, std::span<const Value> a) {
        const std::string family = ev::toUtf8(argAt(a, 0));
        htmlayout::css::FontFaceDescriptors says;
        std::istringstream lines(ev::toUtf8(argAt(a, 1)));
        for (std::string line; std::getline(lines, line);) {
            const size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            htmlayout::css::readFontFaceDescriptor(std::string_view(line).substr(0, colon),
                                                   std::string_view(line).substr(colon + 1), says);
        }
        const uint8_t* data = nullptr;
        size_t size = 0, element = 0;
        engine::Engine* eng = hostEngine();
        if (!eng || !bufferBytes(argAt(a, 2), &data, &size, &element)) return ev::fromDouble(0);
        return ev::fromDouble(static_cast<double>(eng->addFontFace(family, says, data, size)));
    });
    b.def("descriptor", 2, [](Value, std::span<const Value> a) {
        const std::string name = ev::toUtf8(argAt(a, 0)), value = ev::toUtf8(argAt(a, 1));
        htmlayout::css::FontFaceDescriptors says;
        if (!htmlayout::css::readFontFaceDescriptor(name, value, says)) return ev::undefined();
        return ev::fromUtf8(name == "unicode-range" ? htmlayout::css::unicodeRangeText(says.unicodeRange) : value);
    });
    b.def("remove", 1, [](Value, std::span<const Value> a) {
        if (engine::Engine* eng = hostEngine()) eng->removeFontFace(satCast<uint64_t>(ev::toDouble(argAt(a, 0))));
        return ev::undefined();
    });
    b.def("readable", 1, [](Value, std::span<const Value> a) {
        const uint8_t* data = nullptr;
        size_t size = 0, element = 0;
        return ev::fromBool(bufferBytes(argAt(a, 0), &data, &size, &element) && engine::Engine::readableFont(data, size));
    });
    ev::registerGlobal("__bro_fonts", b.get());
}

Value makeFontFaceSet(std::function<dom::Document*()> docOf) {
    ObjectBuilder b;
    b.def("faces", 0, [docOf](Value, std::span<const Value>) {
        // A sheet added a moment ago has its faces once its styles are resolved.
        dom::Document* doc = docOf();
        if (engine::Engine* eng = hostEngine(); eng && doc) eng->flushLayoutForRead(doc);
        const std::vector<FaceInfo> list = facesOf(doc);
        return hostArrayOf(list.size(), [&list](size_t i) {
            ObjectBuilder f;
            f.set("family", ev::fromUtf8(list[i].family));
            const htmlayout::css::FontFaceDescriptors& says = list[i].says;
            const auto text = [&f](const char* name, const std::string& value) { f.set(name, ev::fromUtf8(value)); };
            const auto orNormal = [](const std::string& value) { return value.empty() ? std::string("normal") : value; };
            text("style", says.italic ? "italic" : "normal");
            text("weight", says.weightMax > says.weight ? std::to_string(says.weight) + " " + std::to_string(says.weightMax)
                                                        : std::to_string(says.weight));
            text("stretch", says.stretch == 100 && says.stretchMax == 100 ? "normal"
                            : says.stretchMax > says.stretch ? partText(says.stretch / 100) + " " + partText(says.stretchMax / 100)
                                                             : partText(says.stretch / 100));
            text("unicodeRange", htmlayout::css::unicodeRangeText(says.unicodeRange));
            text("featureSettings", orNormal(says.featureSettings));
            text("variationSettings", orNormal(says.variationSettings));
            text("display", says.display);
            text("ascentOverride", partText(says.ascentOverride));
            text("descentOverride", partText(says.descentOverride));
            text("lineGapOverride", partText(says.lineGapOverride));
            text("sizeAdjust", partText(says.sizeAdjust));
            f.set("loaded", ev::fromBool(list[i].loaded));
            return f.get();
        });
    });
    ev::Persistent native(b.get());
    ev::Persistent hooks(ev::globalValue("__bro_fonts").value);
    if (!ev::isObject(hooks.get())) return ev::undefined();
    ev::Persistent make(ev::getProperty(hooks.get(), "makeSet"));
    if (!ev::isFunction(make.get())) return ev::undefined();
    const Value arg = native.get();
    ev::CallResult r = ev::call(make.get(), hooks.get(), std::span<const Value>(&arg, 1));
    return r.thrown ? ev::undefined() : r.value;
}

}  // namespace bro::bronze_host
