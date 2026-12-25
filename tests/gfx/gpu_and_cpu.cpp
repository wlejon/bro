// bro_gfx_test [cases] [group] [case]: random drawings, each by the GPU and by
// the CPU. Prints how far apart a group's are, and leaves the furthest as
// gfx_<group>.png (the CPU's, the GPU's, the difference four times over).
// Fails when a drawing differs by more than a group may, or validation speaks
// (BRO_VK_VALIDATION=1).

#include "gfx/canvas.h"
#include "gfx/cpu.h"
#include "gfx/font.h"
#include "gfx/gpu.h"
#include "render/kernel_shader.h"
#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"

#include <broimage/encode.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <random>
#include <string>
#include <vector>

using namespace bro;
using namespace bro::gfx;

namespace {

constexpr int kSide = 200;

class Scene {
public:
    Scene(Canvas& canvas, unsigned seed) : c(canvas), random_(seed) {}

    float f(float a, float b) { return std::uniform_real_distribution<float>(a, b)(random_); }
    int i(int a, int b) { return std::uniform_int_distribution<int>(a, b)(random_); }
    bool one(int in) { return i(1, in) == 1; }

    Color color() {
        const int r = i(0, 255), g = i(0, 255), b = i(0, 255);
        return Color::rgba8(r, g, b, i(30, 255));
    }
    Rect rect() {
        float x = f(-20, 170), y = f(-20, 170), w = f(4, 140), h = f(4, 140);
        if (one(3)) x = std::round(x), y = std::round(y), w = std::round(w), h = std::round(h);
        return Rect::xywh(x, y, w, h);
    }
    RRect rrect() {
        const Rect r = rect();
        if (one(2)) {
            const float q = f(1, 50);
            return RRect::make(r, q, q);
        }
        Point q[4];
        for (Point& p : q) p = {f(0, 50), f(0, 50)};
        return RRect::make(r, q);
    }
    Point point() { return {f(0, 200), f(0, 200)}; }
    Path curve() {
        Path p;
        p.moveTo(point().x, point().y);
        for (int k = i(1, 5); k-- > 0;) {
            const Point a = point(), b = point(), d = point();
            if (one(2)) p.cubicTo(a, b, d);
            else p.quadTo(a, b);
        }
        p.close();
        if (one(3)) p.rule = FillRule::EvenOdd;
        return p;
    }
    void fill(int n) {
        for (int k = 0; k < n; ++k) {
            Paint p;
            p.color = color();
            c.drawRRect(rrect(), p);
        }
    }
    void turn() {
        c.concat(Matrix::translate(100, 100) * Matrix::rotate(f(-3, 3)) * Matrix::scale(f(.4f, 1.6f), f(.4f, 1.6f)) *
                 Matrix::translate(-100, -100));
    }

    void shapes(const std::string& kind) {
        if (kind == "turned") turn();
        for (int k = 0; k < 6; ++k) {
            Paint p;
            p.color = color();
            p.smooth = kind != "hard";
            if (kind == "stroke") {
                p.stroke.emplace();
                p.stroke->width = f(.5f, 16);
            }
            const bool plain = kind == "rects" || kind == "hard" || (kind != "rrects" && one(2));
            if (plain) c.drawRect(rect(), p);
            else c.drawRRect(rrect(), p);
        }
    }
    void paths() {
        for (int k = 0; k < 3; ++k) {
            Paint p;
            p.color = color();
            if (one(2)) {
                p.stroke.emplace();
                p.stroke->width = f(.5f, 12);
                p.stroke->join = Stroke::Join(i(0, 2));
                p.stroke->cap = Stroke::Cap(i(0, 2));
                if (one(3)) p.stroke->dash = {f(2, 20), f(2, 20)};
            }
            c.drawPath(curve(), p);
        }
    }
    void gradient() {
        for (int k = 0; k < 4; ++k) {
            std::vector<GradientStop> stops;
            float at = one(2) ? 0 : f(0, .3f);
            for (int n = i(2, 5); n-- > 0;) {
                stops.push_back({at, color()});
                if (!one(5)) at = std::min(1.f, at + f(.05f, .5f));
            }
            const Tile tile = Tile(i(0, 3));
            const Point a = point(), b = point();
            Paint p;
            switch (i(0, 3)) {
            case 0: p.shader = Shader::linear(a, b, stops, tile); break;
            case 1: p.shader = Shader::radial(a, 0, a, f(5, 90), stops, tile); break;
            case 2: p.shader = Shader::radial(a, f(0, 40), b, f(41, 90), stops, tile); break;
            default: p.shader = Shader::sweep(a, 0, 1, stops, tile);
            }
            c.drawRect(rect(), p);
        }
    }
    void image() {
        const int w = i(8, 96), h = i(8, 96);
        std::vector<uint8_t> px;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                px.insert(px.end(), {uint8_t(x * 255 / w), uint8_t(y * 255 / h), uint8_t(((x / 4 + y / 4) & 1) * 200),
                                     uint8_t((x / 8 + y / 8) % 5 ? 255 : 90)});
            }
        }
        const ImageRef im = Image::copy(px.data(), w, h, size_t(w) * 4, false);
        for (int k = 0; k < 3; ++k) {
            const Rect part{f(0, w / 2.f), f(0, h / 2.f), f(w / 2.f + 1, float(w)), f(h / 2.f + 1, float(h))};
            const Sampling::Filter how = Sampling::Filter(i(0, 2));
            Paint p;
            p.color = color();
            c.drawImage(im, one(2) ? Rect{0, 0, float(w), float(h)} : part, rect(),
                        {how, how == Sampling::Filter::Linear && one(2)}, p, one(2));
        }
    }
    void clip() {
        for (int k = 0; k < 3; ++k) {
            const int n = c.save();
            for (int j = i(1, 3); j-- > 0;) {
                const bool out = one(5);
                switch (i(0, 2)) {
                case 0: c.clipRect(rect().outset(20, 20), true, out); break;
                case 1: c.clipPath(curve(), out); break;
                default: c.clipRRect(rrect(), out);
                }
            }
            fill(3);
            c.restoreToCount(n);
        }
    }
    void blend() {
        fill(3);
        for (int k = 0; k < 4; ++k) {
            Paint p;
            p.blend = Blend(i(0, 27));
            p.color = color();
            c.drawRect(rect(), p);
        }
    }
    void layer() {
        fill(2);
        for (int k = 0; k < 2; ++k) {
            Layer l;
            l.alpha = f(.2f, 1);
            if (one(3)) l.blend = Blend(i(0, 27));
            l.luminance = one(5);
            const int n = c.save();
            if (one(2)) c.clipRRect(rrect());
            c.saveLayer(l);
            if (one(2)) turn();
            fill(3);
            c.restoreToCount(n);
        }
    }
    void shadow() {
        for (int k = 0; k < 3; ++k) {
            Paint p;
            p.color = color();
            p.blur = f(.5f, 20);
            if (one(4)) turn();
            const RRect r = one(2) ? rrect() : RRect::of(rect());
            if (one(3)) {
                const int n = c.save();
                c.clipRRect(r);
                c.drawAround(r, p);
                c.restoreToCount(n);
            } else {
                c.drawRRect(r, p);
            }
        }
    }
    void text() {
        static const char* const kFamilies[] = {"Arial", "Times New Roman", "Courier New", "Verdana", "DejaVu Sans"};
        for (int k = 0; k < 4; ++k) {
            Font font;
            font.face = matchFamily(kFamilies[i(0, 4)], {one(3) ? 700 : 400, one(4)});
            if (!font.face) font.face = matchDefault({});
            if (!font.face) return;
            font.size = one(8) ? f(100, 300) : f(8, 48);
            std::vector<uint16_t> glyphs;
            std::vector<Point> at;
            float x = 0;
            for (const char ch : std::string("Hamburg (12)")) {
                glyphs.push_back(font.glyph(char32_t(ch)));
                at.push_back({x, 0});
                x += font.advance(glyphs.back());
            }
            Paint p;
            p.color = color();
            const int n = c.save();
            c.translate(f(-10, 100), f(20, 190));
            if (one(3)) c.concat(Matrix::rotate(f(-1, 1)));
            drawGlyphs(c, font, glyphs, at, p);
            c.restoreToCount(n);
        }
    }

    void filter(const std::string& kind) {
        using K = Filter::Kind;
        const auto node = [](K k, std::array<float, 6> p, std::function<void(Filter&)> more = {}) {
            auto n = std::make_shared<Filter>();
            n->kind = k, n->p = p;
            if (more) more(*n);
            return n;
        };
        fill(2);
        const float a = f(.5f, 9), b = f(.5f, 9);
        const Rect all{0, 0, 200, 200};
        FilterRef made;
        if (kind == "blur") made = node(K::Blur, {a, b});
        else if (kind == "matrix") made = node(K::ColorMatrix, {}, [&](Filter& n) {
            for (int k = 0; k < 20; ++k) n.values.push_back(k == 18 ? 1 : k >= 15 ? 0 : k % 5 == 4 ? f(-.2f, .2f) : f(-.6f, 1.2f));
        });
        else if (kind == "linear") made = node(K::ToLinear, {});
        else if (kind == "dropshadow") made = node(K::Shadow, {a * 3, b * 3, a, a}, [&](Filter& n) { n.color = color(); });
        else if (kind == "erode") made = node(K::Erode, {float(i(1, 5)), float(i(1, 5))});
        else if (kind == "dilate") made = node(K::Dilate, {float(i(1, 5)), float(i(1, 5))});
        else if (kind == "noise") made = node(K::Turbulence, {f(.01f, .2f), f(.01f, .2f), float(i(1, 4)), float(i(0, 50))}, [&](Filter& n) {
            n.only = one(2);
            n.crop = Rect{20, 20, 120, 100};
        });
        else if (kind == "tile") made = node(K::Repeat, {}, [&](Filter& n) {
            n.from = Rect{40, 40, float(i(60, 100)), float(i(60, 100))};
            n.crop = Rect{10, 10, 180, 190};
        });
        else if (kind == "displace") made = node(K::Displace, {f(5, 40), 0, 1}, [&](Filter& n) { n.in = {nullptr, node(K::Blur, {6, 6})}; });
        else if (kind == "arithmetic") made = node(K::Arithmetic, {f(-1, 1), f(0, 1), f(0, 1), f(-.2f, .3f)}, [&](Filter& n) {
            n.in = {nullptr, node(K::Offset, {20, 10})};
            n.crop = all;
        });
        else if (kind == "diffuse" || kind == "specular") {
            made = node(kind == "diffuse" ? K::Diffuse : K::Specular, {f(1, 8), f(.5f, 1.5f), f(1, 20)}, [&](Filter& n) {
                n.light.kind = Filter::Light::Kind(i(0, 2));
                const float round = f(0, 6), up = f(.2f, 1.4f);
                if (n.light.kind == Filter::Light::Kind(0)) {
                    n.light.at = {std::cos(round) * std::cos(up), std::sin(round) * std::cos(up), std::sin(up)};
                } else {
                    n.light.at = {f(0, 200), f(0, 200), f(20, 100)};
                }
                n.light.target = {100, 100, 0};
                n.light.exponent = f(.5f, 5), n.light.cone = f(20, 60);
                n.color = color().withAlpha(1);
                n.crop = all;
                n.in = {node(K::Blur, {4, 4})};
            });
        } else {   // backdrop
            Layer l;
            l.backdrop = node(K::Blur, {a, a}, [](Filter& n) { n.tile = Tile::Clamp; });
            c.save();
            c.clipRect(rect());
            c.saveLayer(l);
            return;
        }
        Layer l;
        l.filter = made;
        if (one(3)) c.scale(1.5f, 1.5f);
        c.saveLayer(l);
        fill(2);
    }

    Canvas& c;

private:
    std::mt19937 random_;
};

struct Group {
    const char* name;
    // The most a pixel may differ by, and how many may by more than 8: more
    // where a blend, a matrix or a light magnifies the rounding under it.
    int most, over8;
    std::function<void(Scene&, const std::string&)> draw;
};

const std::vector<Group>& groups() {
    static const auto shapes = [](Scene& s, const std::string& n) { s.shapes(n); };
    static const auto filter = [](Scene& s, const std::string& n) { s.filter(n); };
    static const std::vector<Group> all = {
        {"rects", 4, 0, shapes},
        {"hard", 4, 0, shapes},
        {"turned", 40, 40, shapes},
        {"rrects", 40, 80, shapes},
        {"stroke", 40, 40, shapes},
        {"paths", 24, 40, [](Scene& s, const std::string&) { s.paths(); }},
        {"gradient", 24, 200, [](Scene& s, const std::string&) { s.gradient(); }},
        {"image", 24, 200, [](Scene& s, const std::string&) { s.image(); }},
        {"clip", 40, 40, [](Scene& s, const std::string&) { s.clip(); }},
        {"blend", 64, 400, [](Scene& s, const std::string&) { s.blend(); }},
        {"layer", 48, 80, [](Scene& s, const std::string&) { s.layer(); }},
        {"shadow", 24, 200, [](Scene& s, const std::string&) { s.shadow(); }},
        {"text", 8, 20, [](Scene& s, const std::string&) { s.text(); }},
        {"blur", 40, 100, filter},
        {"matrix", 64, 100, filter},
        {"linear", 40, 100, filter},
        {"dropshadow", 40, 100, filter},
        {"erode", 48, 100, filter},
        {"dilate", 48, 100, filter},
        {"noise", 40, 100, filter},
        {"tile", 40, 100, filter},
        {"displace", 255, 400, filter},   // a rounded edge moves whole pixels
        {"arithmetic", 48, 100, filter},
        {"diffuse", 40, 100, filter},
        {"specular", 40, 400, filter},
        {"backdrop", 40, 100, filter},
    };
    return all;
}

void save(const std::string& name, const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    const int w = kSide * 3;
    std::vector<uint8_t> out(size_t(w) * kSide * 4, 255);
    for (int y = 0; y < kSide; ++y) {
        for (int x = 0; x < kSide; ++x) {
            const size_t from = size_t(y * kSide + x) * 4;
            const int under = (x / 8 + y / 8) & 1 ? 200 : 255;
            for (size_t k = 0; k < 3; ++k) {
                const auto over = [&](const std::vector<uint8_t>& p) { return uint8_t(p[from + k] + under * (255 - p[from + 3]) / 255); };
                uint8_t* row = &out[size_t(y * w + x) * 4 + k];
                row[0] = over(a), row[kSide * 4] = over(b);
                row[kSide * 8] = uint8_t(std::min(255, 4 * std::max(std::abs(a[from + k] - b[from + k]), std::abs(a[from + 3] - b[from + 3]))));
            }
        }
    }
    broimage::encode_png_file("gfx_" + name + ".png", out.data(), w, kSide, 4);
}

}  // namespace

int wideCases(Gpu& gpu, int cases, const std::string& only);   // wide.cpp

int main(int argc, char** argv) {
    const int cases = argc > 1 ? std::atoi(argv[1]) : 40;
    const std::string only = argc > 2 ? argv[2] : "";
    const int one = argc > 3 ? std::atoi(argv[3]) : -1;

    render::VulkanContextConfig config;
    config.headless = true;
    render::configureKernelCache();
    render::VulkanContext vulkan(config);
    const std::unique_ptr<Gpu> gpu = vulkan.init() ? Gpu::make(vulkan) : nullptr;
    if (!gpu) return std::puts("no GPU"), 77;

    int wrong = 0;
    std::vector<uint8_t> cpu(size_t(kSide) * kSide * 4), its(cpu.size()), worstCpu, worstIts;
    for (const Group& g : groups()) {
        if (!only.empty() && only != g.name) continue;
        int most = 0, failed = 0, worst = -1;
        long worstScore = -1;
        double mean = 0;
        for (int k = 0; k < cases; ++k) {
            if (one >= 0 && k != one) continue;
            DisplayList list;
            Canvas canvas(list, kSide, kSide);
            Scene scene(canvas, unsigned(k));
            if (k % 4) {
                Paint under;
                under.color = scene.color().withAlpha(1);
                canvas.drawAll(under);
            }
            g.draw(scene, g.name);
            canvas.restoreToCount(1);

            std::fill(cpu.begin(), cpu.end(), uint8_t{0});
            draw(list, {cpu.data(), size_t(kSide) * 4, {0, 0, kSide, kSide}});
            const TextureRef on = gpu->target(kSide, kSide);
            gpu->draw(list, on);
            gpu->read(*on, {0, 0, kSide, kSide}, its.data(), size_t(kSide) * 4);

            int far = 0, over8 = 0;
            long sum = 0;
            for (size_t p = 0; p < cpu.size(); p += 4) {
                int d = 0;
                for (size_t j = 0; j < 4; ++j) d = std::max(d, std::abs(int(cpu[p + j]) - int(its[p + j])));
                far = std::max(far, d), over8 += d > 8, sum += d;
            }
            most = std::max(most, far), mean += double(sum) / (kSide * kSide);
            if (far > g.most || over8 > g.over8) ++failed;
            if (const long score = over8 * 256L + far; score > worstScore) worstScore = score, worst = k, worstCpu = cpu, worstIts = its;
        }
        wrong += failed;
        save(g.name, worstCpu, worstIts);
        std::printf("%-10s most %3d  mean %.3f  %d too far apart (furthest: case %d, %ld pixels over 8)\n", g.name, most,
                    mean / (one >= 0 ? 1 : cases), failed, worst, worstScore / 256);
    }
    wrong += wideCases(*gpu, cases, only);
    const uint32_t errors = render::vulkanValidationErrorCount();
    if (errors) std::printf("%u validation errors\n", errors);
    return wrong || errors ? 1 : 0;
}
