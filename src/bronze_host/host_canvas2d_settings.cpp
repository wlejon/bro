#include "bronze_host/host_canvas2d_settings.h"

#include "bronze_host/host_class.h"
#include "bronze_host/host_list_iteration.h"
#include "bronze_host/host_values.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <string>

namespace bro::bronze_host {

namespace {

constexpr std::initializer_list<const char*> kColorSpaces = {"srgb", "display-p3", "srgb-linear", "display-p3-linear"};

void readFlag(const ev::Persistent& from, const char* key, bool& out) {
    const Value v = getOrThrow(from.get(), key);
    if (!ev::isUndefined(v)) out = ev::toBool(v);
}

// Which of `words` the member is; `usual` where it is missing.
int readWord(const ev::Persistent& from, const char* key, std::initializer_list<const char*> words, int usual) {
    const Value v = getOrThrow(from.get(), key);
    if (ev::isUndefined(v)) return usual;
    const std::string said = hostDomString(v);
    int i = 0;
    for (const char* word : words) {
        if (said == word) return i;
        ++i;
    }
    ev::throwTypeError("'" + said + "' is not a value of " + key);
}

bool isP3(CanvasColorSpace s) { return s == CanvasColorSpace::DisplayP3 || s == CanvasColorSpace::DisplayP3Linear; }
bool isLinear(CanvasColorSpace s) { return s == CanvasColorSpace::SrgbLinear || s == CanvasColorSpace::DisplayP3Linear; }

// Display P3 has sRGB's transfer curve and white, so between the two there is
// the curve and one matrix.
const std::array<float, 256>& linearOfByte() {
    static const std::array<float, 256> table = [] {
        std::array<float, 256> t{};
        for (size_t i = 0; i < t.size(); ++i) {
            const float v = static_cast<float>(i) / 255.0f;
            t[i] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
        }
        return t;
    }();
    return table;
}

constexpr int kSteps = 1 << 14;
const std::array<uint8_t, kSteps + 1>& byteOfLinear() {
    static const std::array<uint8_t, kSteps + 1> table = [] {
        std::array<uint8_t, kSteps + 1> t{};
        for (size_t i = 0; i < t.size(); ++i) {
            const float v = static_cast<float>(i) / kSteps;
            const float e = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
            t[i] = static_cast<uint8_t>(std::lround(std::clamp(e, 0.0f, 1.0f) * 255.0f));
        }
        return t;
    }();
    return table;
}

using Matrix = float[3][3];
constexpr Matrix kSrgbToP3 = {{0.8224620f, 0.1775380f, 0.0f}, {0.0331942f, 0.9668058f, 0.0f}, {0.0170826f, 0.0723974f, 0.9105199f}};
constexpr Matrix kP3ToSrgb = {{1.2249402f, -0.2249402f, 0.0f}, {-0.0420570f, 1.0420570f, 0.0f}, {-0.0196376f, -0.0786360f, 1.0982736f}};

void convert(uint8_t* rgba, size_t pixels, const Matrix* matrix, bool fromLinear, bool intoLinear) {
    const auto& decode = linearOfByte();
    const auto& encode = byteOfLinear();
    for (size_t i = 0; i < pixels; ++i, rgba += 4) {
        float in[3];
        for (int c = 0; c < 3; ++c) in[c] = fromLinear ? static_cast<float>(rgba[c]) / 255.0f : decode[rgba[c]];
        for (int c = 0; c < 3; ++c) {
            float v = in[c];
            if (matrix) v = (*matrix)[c][0] * in[0] + (*matrix)[c][1] * in[1] + (*matrix)[c][2] * in[2];
            v = std::clamp(v, 0.0f, 1.0f);
            rgba[c] = intoLinear ? static_cast<uint8_t>(v * 255.0f + 0.5f)
                                 : encode[static_cast<size_t>(v * static_cast<float>(kSteps) + 0.5f)];
        }
    }
}

}  // namespace

const char* colorSpaceName(CanvasColorSpace space) { return *(kColorSpaces.begin() + static_cast<int>(space)); }

Canvas2DSettings readCanvas2DSettings(Value options) {
    Canvas2DSettings s;
    if (!ev::isObject(options)) return s;
    // (In the order WebIDL reads a dictionary: by name.)
    const ev::Persistent from(options);
    readFlag(from, "alpha", s.alpha);
    s.colorSpace = static_cast<CanvasColorSpace>(readWord(from, "colorSpace", kColorSpaces, 0));
    s.float16 = readWord(from, "colorType", {"unorm8", "float16"}, 0) == 1;
    readFlag(from, "desynchronized", s.desynchronized);
    const Value tone = getOrThrow(from.get(), "toneMapping");
    if (ev::isObject(tone)) {
        const ev::Persistent mapping(tone);
        s.extendedRange = readWord(mapping, "mode", {"standard", "extended"}, 0) == 1;
    }
    readFlag(from, "willReadFrequently", s.willReadFrequently);
    return s;
}

Value canvas2DSettingsValue(const Canvas2DSettings& s) {
    ObjectBuilder tone;
    tone.set("mode", ev::fromUtf8(s.extendedRange ? "extended" : "standard"));
    ObjectBuilder b;
    b.set("alpha", ev::fromBool(s.alpha));
    b.set("colorSpace", ev::fromUtf8(colorSpaceName(s.colorSpace)));
    b.set("colorType", ev::fromUtf8(s.float16 ? "float16" : "unorm8"));
    b.set("desynchronized", ev::fromBool(s.desynchronized));
    b.set("toneMapping", tone.get());
    b.set("willReadFrequently", ev::fromBool(s.willReadFrequently));
    return b.get();
}

CanvasColorSpace readColorSpace(Value from, CanvasColorSpace usual) {
    if (!ev::isObject(from)) return usual;
    const ev::Persistent settings(from);
    return static_cast<CanvasColorSpace>(readWord(settings, "colorSpace", kColorSpaces, static_cast<int>(usual)));
}

bool readFloat16(Value from) {
    if (!ev::isObject(from)) return false;
    const ev::Persistent settings(from);
    return readWord(settings, "pixelFormat", {"rgba-unorm8", "rgba-float16"}, 0) == 1;
}

void convertFromSrgb(uint8_t* rgba, size_t pixels, CanvasColorSpace to) {
    if (to != CanvasColorSpace::Srgb) convert(rgba, pixels, isP3(to) ? &kSrgbToP3 : nullptr, false, isLinear(to));
}

void convertToSrgb(uint8_t* rgba, size_t pixels, CanvasColorSpace from) {
    if (from != CanvasColorSpace::Srgb) convert(rgba, pixels, isP3(from) ? &kP3ToSrgb : nullptr, isLinear(from), false);
}

}  // namespace bro::bronze_host
