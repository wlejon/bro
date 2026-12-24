// `__bro_fonts` — the host half of CSS Font Loading (FontFace, document.fonts).
// The objects are JavaScript (js/font_face.js); what they are about is the
// engine's (engine/page_fonts.cpp), and this is the door:
//   add(family, weight, italic, bytes)  registers a font file's bytes: its number, 0 when they are none
//   remove(number)                      takes it back
//   readable(bytes)                     whether they are a font the renderers read
//   makeSet(faces)                      set by the module: a FontFaceSet over faces(), a document's
//                                       @font-face rules as [{family, weight, italic, loaded}]

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "dom/document.h"
#include "engine/engine.h"

#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

struct FaceInfo {
    std::string family;
    int weight;
    bool italic;
    bool loaded;
};

std::vector<FaceInfo> facesOf(dom::Document* doc) {
    std::vector<FaceInfo> out;
    if (!doc) return out;
    engine::Engine* eng = hostEngine();
    for (const auto& ff : doc->cascade().fontFaces()) {
        bool loaded = false;
        if (eng) {
            for (const auto& lf : eng->loadedFonts()) {
                if (lf.family == ff.family && lf.weight == ff.weight && lf.italic == ff.italic) loaded = true;
            }
        }
        out.push_back({ff.family, ff.weight, ff.italic, loaded});
    }
    return out;
}

}  // namespace

void installFontHooks() {
    ObjectBuilder b;
    b.def("add", 4, [](Value, std::span<const Value> a) {
        const std::string family = ev::toUtf8(argAt(a, 0));
        const int weight = satCast<int>(ev::toDouble(argAt(a, 1)));
        const bool italic = ev::toBool(argAt(a, 2));
        const uint8_t* data = nullptr;
        size_t size = 0, element = 0;
        engine::Engine* eng = hostEngine();
        if (!eng || !bufferBytes(argAt(a, 3), &data, &size, &element)) return ev::fromDouble(0);
        return ev::fromDouble(static_cast<double>(eng->addFontFace(family, weight, italic, data, size)));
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
            f.set("weight", ev::fromDouble(list[i].weight));
            f.set("italic", ev::fromBool(list[i].italic));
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
