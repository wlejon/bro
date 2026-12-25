// bro_gfx_test's drawings in other formats than 8 bits of sRGB: each by the GPU
// and by the CPU, compared as floats; and what color_space.h and png_deep.h
// make, against numbers known beforehand.

#include "gfx/canvas.h"
#include "gfx/color_space.h"
#include "gfx/cpu.h"
#include "gfx/gpu.h"
#include "gfx/png_deep.h"

#include <broimage/decode.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <vector>

using namespace bro::gfx;

namespace {

constexpr int kSide = 96;

int failures = 0;
void check(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::printf("wide: %s\n", what.c_str());
}

// ---- Numbers ------------------------------------------------------------------

void conversions() {
    struct Case { PixelFormat from, to; std::array<int, 3> in, out; };
    constexpr PixelFormat kSrgb{}, kP3{Space::DisplayP3, false}, kWideSrgb{Space::Srgb, true};
    for (const Case& c : {Case{kSrgb, kP3, {255, 0, 0}, {234, 51, 35}}, Case{kSrgb, kP3, {187, 0, 0}, {171, 35, 23}},
                          Case{kP3, kSrgb, {187, 0, 0}, {205, 0, 0}}, Case{kP3, kSrgb, {255, 0, 0}, {255, 0, 0}},
                          Case{kWideSrgb, kSrgb, {12, 34, 56}, {12, 34, 56}}}) {
        float v[3];
        for (int k = 0; k < 3; ++k) v[k] = float(c.in[size_t(k)]) / 255;
        Conversion{c.from, c.to}.straight(v);
        for (int k = 0; k < 3; ++k)
            check(std::fabs(v[k] * 255 - float(c.out[size_t(k)])) <= 1, "a conversion's channel " + std::to_string(k) + " is " + std::to_string(v[k] * 255));
    }
    // There and back, with what lies outside 0..1.
    for (Space s : {Space::DisplayP3, Space::SrgbLinear, Space::DisplayP3Linear}) {
        const float in[3] = {-0.3f, 0.02f, 2.5f};
        float v[3] = {in[0], in[1], in[2]};
        Conversion{{Space::Srgb, true}, {s, true}}.straight(v);
        Conversion{{s, true}, {Space::Srgb, true}}.straight(v);
        for (int k = 0; k < 3; ++k) check(std::fabs(v[k] - in[k]) < 2e-3f, "there and back: " + std::to_string(v[k]));
    }
    int wrong = 0;
    for (uint32_t h = 0; h < 0x10000; ++h)
        if ((h & 0x7c00) != 0x7c00 && toHalf(fromHalf(uint16_t(h))) != h) ++wrong;
    check(wrong == 0, std::to_string(wrong) + " half floats do not come back");
    check(toHalf(1e9f) == 0x7bff && toHalf(1.0f) == 0x3c00, "the largest half, and 1");
}

void files() {
    const float in[8] = {1, 0, 0, 1, 0.25f, 0.5f, 0.75f, 1};
    for (Space s : {Space::Srgb, Space::DisplayP3, Space::SrgbLinear, Space::DisplayP3Linear}) {
        for (bool deep : {false, true}) {
            const std::vector<uint8_t> file = encodePng(in, 2, 1, {s, deep, false});
            broimage::ImageF32 out;
            const auto into = isP3(s) ? broimage::ColorSpace::DisplayP3 : broimage::ColorSpace::Srgb;
            if (!broimage::decode_memory_f32(file.data(), file.size(), into, out, nullptr) || out.pixels.size() != 8) {
                check(false, "a PNG is not read back");
                continue;
            }
            for (size_t k = 0; k < 8; ++k) {
                const float want = k % 4 == 3 || isLinear(s) ? in[k] : decoded(in[k]);   // it answers light
                check(std::fabs(out.pixels[k] - want) < 0.01f, "a PNG's number: " + std::to_string(out.pixels[k]) + ", not " + std::to_string(want));
            }
        }
    }
    const float bright[4] = {16, 1, 0, 1};
    const std::vector<uint8_t> file = encodePng(bright, 1, 1, {Space::SrgbLinear, true, true});
    broimage::ImageF32 out;
    const bool read = broimage::decode_memory_f32(file.data(), file.size(), broimage::ColorSpace::Srgb, out, nullptr);
    check(read && out.pixels.size() == 4 && std::fabs(out.pixels[0] - 16) < 0.5f && std::fabs(out.pixels[1] - 1) < 0.05f,
          "16 times white is not read back");
}

// ---- Drawings -----------------------------------------------------------------

class Scene {
public:
    Scene(Canvas& canvas, unsigned seed) : c(canvas), random_(seed) {}

    float f(float a, float b) { return std::uniform_real_distribution<float>(a, b)(random_); }
    int i(int a, int b) { return std::uniform_int_distribution<int>(a, b)(random_); }

    // Some outside sRGB, some brighter than white.
    Color color() { return {f(-0.2f, 1.6f), f(-0.2f, 1.6f), f(-0.2f, 1.6f), f(0.2f, 1)}; }
    Color within() { return {f(0, 1), f(0, 1), f(0, 1), f(0.2f, 1)}; }
    // On whole pixels: how edges are covered is another test's.
    Rect rect() { return Rect::xywh(float(i(0, 60)), float(i(0, 60)), float(i(8, 60)), float(i(8, 60))); }

    void fill() {
        for (int k = 0; k < 4; ++k) {
            Paint p;
            p.color = color();
            c.drawRect(rect(), p);
        }
    }
    void gradient() {
        for (int k = 0; k < 3; ++k) {
            const std::vector<GradientStop> stops = {{0, color()}, {0.4f, color()}, {1, color()}};
            const Point a{f(0, 40), f(0, 40)}, b{f(50, 96), f(50, 96)};
            Paint p;
            p.shader = i(0, 1) ? Shader::linear(a, b, stops) : Shader::radial(a, 0, a, f(20, 90), stops);
            c.drawRect(rect(), p);
        }
    }
    void image() {
        for (int k = 0; k < 3; ++k) {
            const int w = i(4, 40), h = i(4, 40);
            const Space space = Space(i(0, 3));
            const bool wide = i(0, 1) != 0;
            std::vector<float> px;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const Color v = wide ? color() : within();
                    px.insert(px.end(), {v.r, v.g, v.b, v.a});
                }
            const PixelFormat format{space, wide};
            const size_t pixels = size_t(w) * size_t(h);
            auto own = std::make_shared<std::vector<uint16_t>>(pixels * format.bytes() / 2);
            writeMultiplied(px.data(), space, own->data(), format, pixels);
            const uint16_t* data = own->data();
            const ImageRef im = wide ? Image::wide(data, w, h, space, own)
                                     : Image::wrap(reinterpret_cast<const uint8_t*>(data), w, h, true, own, 0, space);
            const Sampling::Filter how = Sampling::Filter(i(0, 2));
            c.drawImage(im, Rect{0, 0, float(w), float(h)}, rect(), {how, how == Sampling::Filter::Linear && i(0, 1)}, {});
        }
    }
    void blend() {
        fill();
        for (int k = 0; k < 4; ++k) {
            Paint p;
            p.blend = Blend(i(0, 27));
            p.color = within();   // the modes with a division have no answer outside it
            c.drawRect(rect(), p);
        }
    }
    void layer() {
        fill();
        Layer l;
        l.alpha = f(0.3f, 1);
        l.blend = i(0, 1) ? Blend::Plus : Blend::SrcOver;
        c.saveLayer(l);
        fill();
        c.restore();
    }
    void filter() {
        using K = Filter::Kind;
        fill();
        auto n = std::make_shared<Filter>();
        n->kind = std::array{K::Blur, K::ColorMatrix, K::ToLinear, K::ToSrgb, K::Shadow, K::Flood}[size_t(i(0, 5))];
        n->p = {f(1, 6), f(1, 6), f(1, 4), f(1, 4)};
        n->color = color();
        if (n->kind == K::ColorMatrix)
            for (int k = 0; k < 20; ++k) n->values.push_back(k == 18 ? 1 : k >= 15 ? 0 : k % 5 == 4 ? f(-0.1f, 0.1f) : f(-0.5f, 1.2f));
        if (n->kind == K::Flood) n->crop = Rect{10, 10, 50, 50};
        Layer l;
        l.filter = n;
        c.saveLayer(l);
        fill();
        c.restore();
    }

    Canvas& c;

private:
    std::mt19937 random_;
};

struct Group {
    const char* name;
    float most;   // how far apart two channels may be, of 1 or of the larger of them
    int over;     // and how many pixels may be further: where a texel ends on a pixel's middle
    void (Scene::*draw)();
};
constexpr Group kGroups[] = {
    {"fill", 0.01f, 0, &Scene::fill},   {"gradient", 0.02f, 0, &Scene::gradient}, {"image", 0.03f, 64, &Scene::image},
    {"blend", 0.05f, 0, &Scene::blend}, {"layer", 0.02f, 0, &Scene::layer},       {"filter", 0.05f, 0, &Scene::filter},
};

std::vector<float> floats(const void* px, PixelFormat format) {
    std::vector<float> out(size_t(kSide) * kSide * 4);
    if (format.wide) fromHalves(static_cast<const uint16_t*>(px), out.data(), out.size() / 4);
    else for (size_t k = 0; k < out.size(); ++k) out[k] = float(static_cast<const uint8_t*>(px)[k]) / 255;
    return out;
}

void drawings(Gpu& gpu, const Group& g, PixelFormat format, int cases) {
    float furthest = 0;
    int worst = -1, failed = 0, pixels = 0;
    const IRect all{0, 0, kSide, kSide};
    const size_t stride = size_t(kSide) * format.bytes();
    for (int k = 0; k < cases; ++k) {
        DisplayList list;
        Canvas canvas(list, kSide, kSide, format);
        Scene scene(canvas, unsigned(k));
        (scene.*g.draw)();
        canvas.restoreToCount(1);

        std::vector<uint16_t> cpu(stride * kSide / 2), its(cpu.size());
        const TextureRef on = gpu.target(kSide, kSide, format.wide);
        gpu.draw(list, on);
        bool read;
        if (format.wide) {
            draw(list, HalfPixels{cpu.data(), stride, all});
            read = gpu.readHalves(*on, all, its.data(), stride);
        } else {
            draw(list, Pixels{reinterpret_cast<uint8_t*>(cpu.data()), stride, all});
            read = gpu.read(*on, all, reinterpret_cast<uint8_t*>(its.data()), stride);
        }
        check(read, std::string(g.name) + ": the GPU's picture cannot be read");
        const std::vector<float> a = floats(cpu.data(), format), b = floats(its.data(), format);
        float far = 0;
        int over = 0;
        for (size_t p = 0; p < a.size(); p += 4) {
            float pixel = 0;
            for (size_t j = p; j < p + 4; ++j) {
                const float d = std::fabs(a[j] - b[j]) / std::max({1.0f, std::fabs(a[j]), std::fabs(b[j])});
                pixel = std::max(pixel, std::isfinite(d) ? d : 1e9f);
            }
            far = std::max(far, pixel), over += pixel > g.most;
        }
        if (far > furthest) furthest = far, worst = k, pixels = over;
        failed += over > g.over;
    }
    if (failed) ++failures;
    std::printf("wide %-9s space %d %s  most %.4f  %d too far apart (furthest: case %d, %d pixels)\n", g.name, int(format.space),
                format.wide ? "16f" : "8  ", double(furthest), failed, worst, pixels);
}

}  // namespace

/// How many groups, or checks, went wrong.
int wideCases(Gpu& gpu, int cases, const std::string& only) {
    failures = 0;
    if (only.empty() || only == "wide") {
        conversions();
        files();
        for (const Group& g : kGroups)
            for (PixelFormat format : {PixelFormat{Space::Srgb, true}, PixelFormat{Space::DisplayP3, true},
                                       PixelFormat{Space::SrgbLinear, true}, PixelFormat{Space::DisplayP3Linear, true},
                                       PixelFormat{Space::DisplayP3, false}})
                drawings(gpu, g, format, cases);
    }
    return failures;
}
