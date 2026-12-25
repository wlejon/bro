#include "pdf/read/image.h"

#include "pdf/read/jpx.h"

#include "broimage/decode.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <functional>
#include <optional>
#include <utility>

namespace bro::pdf::read {

namespace {

constexpr int64_t kMostPixels = int64_t{1} << 26;      // of what is kept
constexpr int kLongestSide = 1 << 17;

struct Plane {   // RGBA, not multiplied by alpha; or one byte of coverage
    int w = 0, h = 0;
    Bytes px;
};

/// The samples of a stream, whatever filter they came through.
struct Samples {
    int w = 0, h = 0, components = 1, bits = 8;
    size_t stride = 0;
    Bytes data;
    Bytes alpha;   // a byte to a pixel, when the file brings its own
    int get(const uint8_t* row, size_t i) const {
        switch (bits) {
        case 8: return row[i];
        case 16: return row[2 * i] << 8 | row[2 * i + 1];
        case 1: return row[i >> 3] >> (7 - (i & 7)) & 1;
        case 2: return row[i >> 2] >> (6 - 2 * (i & 3)) & 3;
        default: return row[i >> 1] >> (4 - 4 * (i & 1)) & 15;
        }
    }
};

bool readJpeg(Document& doc, const Bytes& file, Samples& s) {
    int w = 0, h = 0, n = 0;
    if (!broimage::probe_dimensions_memory(file.data(), file.size(), &w, &h, &n) || w < 1 || h < 1 || int64_t{w} * h > int64_t{1} << 28) return false;
    doc.budget.take(static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4);
    if (doc.budget.spent()) return false;
    broimage::Image image;
    std::string why;
    const bool good = n == 4 ? broimage::decode_jpeg_inks(file.data(), file.size(), image, &why) : broimage::decode_memory(file.data(), file.size(), image, &why);
    if (!good || image.width < 1 || image.height < 1) {
        doc.problem("a JPEG in it cannot be read: " + why);
        return false;
    }
    s.w = image.width;
    s.h = image.height;
    s.components = n == 1 || n == 4 ? n : 3;
    s.bits = 8;
    s.stride = static_cast<size_t>(s.w) * static_cast<size_t>(s.components);
    if (n == 4) {
        s.data = std::move(image.pixels);
        return true;
    }
    const size_t all = static_cast<size_t>(s.w) * static_cast<size_t>(s.h), k = static_cast<size_t>(s.components);
    s.data = std::move(image.pixels);
    for (size_t i = 0; i < all; ++i) for (size_t c = 0; c < k; ++c) s.data[i * k + c] = s.data[i * 4 + c];   // closed up in place
    s.data.resize(all * k);
    return true;
}

bool readJpeg2000(Document& doc, const Bytes& file, bool indices, Samples& s) {
    Jpx image;
    std::string why;
    const bool good = jpxDecode(file.data(), file.size(), indices, doc.budget, image, why);
    if (!why.empty()) doc.problem("a JPEG 2000 image in it cannot be read whole: " + why);
    if (!good || image.w < 1 || image.h < 1) return false;
    s.w = image.w;
    s.h = image.h;
    s.components = image.components;
    s.bits = 8;
    s.stride = static_cast<size_t>(s.w) * static_cast<size_t>(s.components);
    s.data = std::move(image.data);
    s.alpha = std::move(image.alpha);
    return true;
}

/// `indices`: the samples are numbers of colours.
bool readSamples(Document& doc, const Object& o, int components, int bits, bool indices, Samples& s) {
    const auto either = [&](const char* a, const char* b) { return o.dict().has(a) ? doc.at(o, a) : doc.at(o, b); };
    Decoded d = doc.decode(o);
    if (d.image == "DCTDecode") return readJpeg(doc, d.bytes, s);
    if (d.image == "JPXDecode") return readJpeg2000(doc, d.bytes, indices, s);
    s.w = either("Width", "W").integer();
    s.h = either("Height", "H").integer();
    s.components = components;
    s.bits = bits;
    if (s.w < 1 || s.h < 1 || s.w > kLongestSide || s.h > kLongestSide || d.bytes.empty()) return false;
    s.stride = (static_cast<size_t>(s.w) * static_cast<size_t>(components) * static_cast<size_t>(bits) + 7) / 8;
    s.data = std::move(d.bytes);
    // Rows that are missing are not there; one cut short ends in zeros.
    const size_t rows = (s.data.size() + s.stride - 1) / s.stride;
    if (rows < static_cast<size_t>(s.h)) {
        doc.problem("an image has fewer rows than it says");
        s.h = static_cast<int>(rows);
    }
    if (s.data.size() < static_cast<size_t>(s.h) * s.stride) s.data.resize(static_cast<size_t>(s.h) * s.stride, 0);
    return true;
}

int stepFor(int w, int h, float width, float height) {
    int step = 1;
    const float across = std::max(width, 1.0f), down = std::max(height, 1.0f);
    step = std::max(step, static_cast<int>(std::min(static_cast<float>(w) / across, static_cast<float>(h) / down)));
    while (int64_t{w / step + 1} * (h / step + 1) > kMostPixels) ++step;
    return std::min(step, 256);
}

std::vector<float> decodeOf(Document& doc, const Object& o) {
    std::vector<float> out;
    for (const double v : doc.numbers(o.dict().has("Decode") ? o.dict()["Decode"] : o.dict()["D"])) out.push_back(static_cast<float>(v));
    return out;
}

/// One byte for each pixel of a stencil (where it paints) or a soft mask.
std::optional<Plane> coverage(Document& doc, const Object& o, bool stencil, float width, float height) {
    Samples s;
    int bits = stencil ? 1 : doc.at(o, o.dict().has("BitsPerComponent") ? "BitsPerComponent" : "BPC").integer(8);
    if (bits != 1 && bits != 2 && bits != 4 && bits != 16) bits = 8;
    int components = 1;
    if (!stencil)
        if (const ColorSpaceRef space = ColorSpace::load(doc, o.dict()["ColorSpace"], Object()); space && space->components > 0) components = space->components;
    if (!readSamples(doc, o, components, bits, false, s)) return std::nullopt;
    const std::vector<float> d = decodeOf(doc, o);
    const float low = d.size() >= 2 ? d[0] : 0, high = d.size() >= 2 ? d[1] : 1;
    const int step = stepFor(s.w, s.h, width, height), most = (1 << s.bits) - 1;
    const auto value = [&](int v) {
        const float f = std::clamp(low + (high - low) * static_cast<float>(v) / static_cast<float>(most), 0.0f, 1.0f);
        return static_cast<uint32_t>((stencil ? 1 - f : f) * 255 + 0.5f);
    };
    std::array<uint32_t, 256> table{};
    for (int i = 0; i < 256; ++i) table[static_cast<size_t>(i)] = value(s.bits == 16 ? i * 257 : std::min(i, most));
    Plane out;
    out.w = (s.w + step - 1) / step;
    out.h = (s.h + step - 1) / step;
    doc.budget.take(static_cast<uint64_t>(out.w) * static_cast<uint64_t>(out.h) * 4);   // as the picture it ends up in
    if (doc.budget.spent()) return std::nullopt;
    out.px.resize(static_cast<size_t>(out.w) * static_cast<size_t>(out.h));
    std::vector<uint32_t> sum(static_cast<size_t>(out.w));
    for (int y = 0; y < out.h; ++y) {
        if (!(y & 63) && doc.budget.spent()) return std::nullopt;
        std::fill(sum.begin(), sum.end(), 0u);
        const int from = y * step, to = std::min(s.h, from + step);
        for (int j = from; j < to; ++j) {
            const uint8_t* row = s.data.data() + static_cast<size_t>(j) * s.stride;
            for (int x = 0; x < s.w; ++x) {
                const int v = s.get(row, static_cast<size_t>(x) * static_cast<size_t>(s.components));
                sum[static_cast<size_t>(x / step)] += table[static_cast<size_t>(s.bits == 16 ? v >> 8 : v)];
            }
        }
        uint8_t* p = out.px.data() + static_cast<size_t>(y) * static_cast<size_t>(out.w);
        for (int x = 0; x < out.w; ++x) {
            const uint32_t n = static_cast<uint32_t>((to - from) * (std::min(s.w, (x + 1) * step) - x * step));
            p[x] = static_cast<uint8_t>((sum[static_cast<size_t>(x)] + n / 2) / n);
        }
    }
    return out;
}

uint32_t packed(const gfx::Color& c) {
    const auto byte = [](float v) { return static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255 + 0.5f); };
    return byte(c.r) | byte(c.g) << 8 | byte(c.b) << 16 | byte(c.a) << 24;
}

/// The colours of three or four components at even steps, and between them.
class Grid {
public:
    Grid(size_t n, const std::function<gfx::Color(const float*)>& colour) : n_(n), side_(n == 3 ? 33 : 17) {
        size_t count = 1;
        for (size_t k = 0; k < n_; ++k) count *= side_;
        at_.resize(count);
        for (size_t i = 0; i < count; ++i) {
            float v[4] = {};
            size_t rest = i;
            for (size_t k = n_; k-- > 0; rest /= side_) v[k] = static_cast<float>(rest % side_) / static_cast<float>(side_ - 1);
            const gfx::Color c = colour(v);
            at_[i] = {c.r, c.g, c.b};
        }
    }
    uint32_t at(const int* v, float most) const {
        size_t base = 0;
        std::array<std::pair<float, size_t>, 4> along{};   // how far, and the step to the next
        size_t stride = 1;
        for (size_t k = n_; k-- > 0; stride *= side_) {
            const float p = static_cast<float>(v[k]) / most * static_cast<float>(side_ - 1);
            const size_t whole = std::min(static_cast<size_t>(p), side_ - 2);
            along[k] = {p - static_cast<float>(whole), stride};
            base += whole * stride;
        }
        std::sort(along.begin(), along.begin() + static_cast<std::ptrdiff_t>(n_), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::array<float, 3> sum{};
        float before = 1;
        for (size_t k = 0; k <= n_; ++k) {
            const float here = k < n_ ? along[k].first : 0;
            for (size_t i = 0; i < 3; ++i) sum[i] += at_[base][i] * (before - here);
            before = here;
            if (k < n_) base += along[k].second;
        }
        return packed({sum[0], sum[1], sum[2], 1});
    }

private:
    size_t n_, side_;
    std::vector<std::array<float, 3>> at_;
};

/// How many bits are set of the `n` from `at` on.
uint32_t onesIn(const uint8_t* row, size_t stride, size_t at, size_t n) {
    uint32_t count = 0;
    while (n) {
        const size_t byte = at >> 3, in = at & 7, some = std::min<size_t>(n, 24);
        uint32_t v = 0;
        for (size_t i = 0; i < 4; ++i) v = v << 8 | (byte + i < stride ? row[byte + i] : 0u);
        count += static_cast<uint32_t>(std::popcount((v << in) >> (32 - some)));
        at += some;
        n -= some;
    }
    return count;
}

/// A scan in black and white, `step` samples either way in one pixel, by counting.
void twoColours(const Samples& s, uint32_t zero, uint32_t one, int step, Plane& out) {
    const auto mixed = [&](uint32_t ones, uint32_t all) {
        uint32_t rgba = 0xFF000000u;
        for (int k = 0; k < 24; k += 8) rgba |= (((zero >> k & 255) * (all - ones) + (one >> k & 255) * ones + all / 2) / all) << k;
        return rgba;
    };
    const uint32_t full = static_cast<uint32_t>(step) * static_cast<uint32_t>(step);
    std::vector<uint32_t> shades(full + 1), ones(static_cast<size_t>(out.w));
    for (uint32_t i = 0; i <= full; ++i) shades[i] = mixed(i, full);
    for (int y = 0; y < out.h; ++y) {
        std::fill(ones.begin(), ones.end(), 0u);
        const int from = y * step, to = std::min(s.h, from + step);
        for (int j = from; j < to; ++j) {
            const uint8_t* row = s.data.data() + static_cast<size_t>(j) * s.stride;
            for (int x = 0; x < out.w; ++x) ones[static_cast<size_t>(x)] += onesIn(row, s.stride, static_cast<size_t>(x) * static_cast<size_t>(step), static_cast<size_t>(std::min(s.w, (x + 1) * step) - x * step));
        }
        uint8_t* p = out.px.data() + static_cast<size_t>(y) * static_cast<size_t>(out.w) * 4;
        for (int x = 0; x < out.w; ++x, p += 4) {
            const uint32_t all = static_cast<uint32_t>((to - from) * (std::min(s.w, (x + 1) * step) - x * step)), v = ones[static_cast<size_t>(x)];
            const uint32_t rgba = all == full ? shades[v] : mixed(v, all);
            for (int k = 0; k < 4; ++k) p[k] = static_cast<uint8_t>(rgba >> (8 * k));
        }
    }
}

/// The picture's colours; those within `key` (a low and a high for each component) are clear.
std::optional<Plane> colours(Document& doc, const Object& o, const Object& resources, float width, float height, const std::vector<double>& key, const Rendering& how) {
    int bits = doc.at(o, o.dict().has("BitsPerComponent") ? "BitsPerComponent" : "BPC").integer(8);
    if (bits != 1 && bits != 2 && bits != 4 && bits != 16) bits = 8;
    ColorSpaceRef space = ColorSpace::load(doc, o.dict().has("ColorSpace") ? o.dict()["ColorSpace"] : o.dict()["CS"], resources);
    if (space && space->kind == ColorSpace::Kind::Pattern) space = nullptr;
    Samples s;
    if (!readSamples(doc, o, space ? space->components : 1, bits, space && space->kind == ColorSpace::Kind::Indexed, s)) return std::nullopt;
    if (!space || space->components != s.components)
        space = ColorSpace::device(s.components == 4 ? ColorSpace::Kind::Cmyk : s.components == 3 ? ColorSpace::Kind::Rgb : ColorSpace::Kind::Gray);
    const size_t n = static_cast<size_t>(s.components);
    const float most = static_cast<float>((1 << s.bits) - 1);
    std::vector<float> low(n), scale(n);
    const std::vector<float> d = decodeOf(doc, o);
    bool plain = true;
    for (size_t k = 0; k < n; ++k) {
        float a = 0, b = 1;
        space->decode(s.bits, static_cast<int>(k), a, b);
        if (d.size() >= 2 * n) {
            plain = plain && d[2 * k] == a && d[2 * k + 1] == b;
            a = d[2 * k];
            b = d[2 * k + 1];
        }
        low[k] = a;
        scale[k] = (b - a) / most;
    }
    const bool keyed = key.size() >= 2 * n;
    float c[kMostComponents] = {};
    const auto convert = [&](const int* v) {
        for (size_t k = 0; k < n; ++k) c[k] = low[k] + scale[k] * static_cast<float>(v[k]);
        return packed(space->rgb(c, how));
    };
    // Of a large picture in a space that takes long, not every pixel is worked out.
    const bool simple = !space->profiled() && (space->kind == ColorSpace::Kind::Rgb || space->kind == ColorSpace::Kind::Cmyk);
    std::optional<Grid> grid;
    if ((n == 3 || n == 4) && !simple && int64_t{s.w} * s.h > 150'000)
        grid.emplace(n, [&](const float* v) {
            for (size_t k = 0; k < n; ++k) c[k] = low[k] + scale[k] * most * v[k];
            return space->rgb(c, how);
        });
    std::vector<uint32_t> table;
    if (n == 1) {
        table.resize(size_t{1} << std::min(s.bits, 8));
        for (size_t i = 0; i < table.size(); ++i) {
            const int v = s.bits == 16 ? static_cast<int>(i) * 257 : static_cast<int>(i);
            table[i] = convert(&v);
        }
    }
    const bool direct = plain && s.bits == 8 && space->kind == ColorSpace::Kind::Rgb;
    const int step = stepFor(s.w, s.h, width, height);
    Plane out;
    out.w = (s.w + step - 1) / step;
    out.h = (s.h + step - 1) / step;
    doc.budget.take(static_cast<uint64_t>(out.w) * static_cast<uint64_t>(out.h) * 4);
    if (doc.budget.spent()) return std::nullopt;
    out.px.resize(static_cast<size_t>(out.w) * static_cast<size_t>(out.h) * 4);
    if (n == 1 && s.bits == 1 && !keyed) {
        twoColours(s, table[0], table[1], step, out);
        return out;
    }
    std::vector<std::array<uint32_t, 4>> sum(static_cast<size_t>(out.w));
    std::vector<int> v(n), last(n, -1);
    uint32_t lastColour = 0;
    for (int y = 0; y < out.h; ++y) {
        if (!(y & 15) && doc.budget.spent()) return std::nullopt;
        std::fill(sum.begin(), sum.end(), std::array<uint32_t, 4>{});
        const int from = y * step, to = std::min(s.h, from + step);
        for (int j = from; j < to; ++j) {
            const uint8_t* row = s.data.data() + static_cast<size_t>(j) * s.stride;
            for (int x = 0; x < s.w; ++x) {
                const size_t at = static_cast<size_t>(x) * n;
                uint32_t rgba = 0;
                bool clear = keyed;
                if (keyed)
                    for (size_t k = 0; k < n && clear; ++k) {
                        const int q = s.get(row, at + k);
                        clear = q >= key[2 * k] && q <= key[2 * k + 1];
                    }
                if (clear) continue;
                if (direct) {
                    rgba = row[at] | static_cast<uint32_t>(row[at + 1]) << 8 | static_cast<uint32_t>(row[at + 2]) << 16 | 0xFF000000u;
                } else if (n == 1) {
                    const int q = s.get(row, at);
                    rgba = table[static_cast<size_t>(s.bits == 16 ? q >> 8 : q)];
                } else {
                    for (size_t k = 0; k < n; ++k) v[k] = s.get(row, at + k);
                    if (v != last) {
                        lastColour = grid ? grid->at(v.data(), most) : convert(v.data());
                        last = v;
                    }
                    rgba = lastColour;
                }
                std::array<uint32_t, 4>& t = sum[static_cast<size_t>(x / step)];
                const uint32_t a = rgba >> 24;   // 0 or 255: colours of clear pixels do not count
                if (!a) continue;
                t[0] += rgba & 255;
                t[1] += rgba >> 8 & 255;
                t[2] += rgba >> 16 & 255;
                ++t[3];
            }
        }
        uint8_t* p = out.px.data() + static_cast<size_t>(y) * static_cast<size_t>(out.w) * 4;
        for (int x = 0; x < out.w; ++x, p += 4) {
            const auto& t = sum[static_cast<size_t>(x)];
            if (!t[3]) continue;
            const uint32_t all = static_cast<uint32_t>((to - from) * (std::min(s.w, (x + 1) * step) - x * step));
            for (size_t k = 0; k < 3; ++k) p[k] = static_cast<uint8_t>((t[k] + t[3] / 2) / t[3]);
            p[3] = static_cast<uint8_t>(t[3] * 255 / all);
        }
    }
    // Its own opacity counts where the picture says so.
    if (!s.alpha.empty() && doc.at(o, "SMaskInData").integer(0) > 0)
        for (int y = 0; y < out.h; ++y)
            for (int x = 0; x < out.w; ++x) {
                const int right = std::min(s.w, (x + 1) * step), bottom = std::min(s.h, (y + 1) * step);
                uint64_t all = 0;
                for (int j = y * step; j < bottom; ++j)
                    for (int i = x * step; i < right; ++i) all += s.alpha[static_cast<size_t>(j) * static_cast<size_t>(s.w) + static_cast<size_t>(i)];
                uint8_t& a = out.px[(static_cast<size_t>(y) * static_cast<size_t>(out.w) + static_cast<size_t>(x)) * 4 + 3];
                a = static_cast<uint8_t>(a * all / (static_cast<uint64_t>((right - x * step) * (bottom - y * step)) * 255));
            }
    return out;
}

/// The colours under a mask of another size: both at the larger of the two.
void veil(Plane& picture, const Plane& mask) {
    if (mask.w > picture.w || mask.h > picture.h) {
        Plane wide;
        wide.w = std::max(mask.w, picture.w);
        wide.h = std::max(mask.h, picture.h);
        if (int64_t{wide.w} * wide.h <= kMostPixels) {
            wide.px.resize(static_cast<size_t>(wide.w) * static_cast<size_t>(wide.h) * 4);
            for (int y = 0; y < wide.h; ++y) {
                const uint8_t* from = picture.px.data() + static_cast<size_t>(int64_t{y} * picture.h / wide.h) * static_cast<size_t>(picture.w) * 4;
                uint8_t* to = wide.px.data() + static_cast<size_t>(y) * static_cast<size_t>(wide.w) * 4;
                for (int x = 0; x < wide.w; ++x, to += 4) std::copy_n(from + static_cast<size_t>(int64_t{x} * picture.w / wide.w) * 4, 4, to);
            }
            picture = std::move(wide);
        }
    }
    for (int y = 0; y < picture.h; ++y) {
        const uint8_t* m = mask.px.data() + static_cast<size_t>(int64_t{y} * mask.h / picture.h) * static_cast<size_t>(mask.w);
        uint8_t* p = picture.px.data() + static_cast<size_t>(y) * static_cast<size_t>(picture.w) * 4;
        for (int x = 0; x < picture.w; ++x, p += 4) p[3] = static_cast<uint8_t>(p[3] * m[int64_t{x} * mask.w / picture.w] / 255);
    }
}

gfx::ImageRef shared(Plane&& p) {
    auto keep = std::make_shared<Bytes>(std::move(p.px));
    return gfx::Image::wrap(keep->data(), p.w, p.h, false, keep);
}

} // namespace

Object inlineImage(Document& doc, Parser& in, const Bytes& code, const Object& resources) {
    Dict d;
    for (;;) {
        const Object key = in.next();
        if (key.kind() == Object::Kind::End) return key;
        if (key.isKeyword("ID")) break;
        if (key.isName()) d.add(key.text(), in.next());
    }
    d.settle();
    const size_t from = in.at < code.size() && isSpace(code[in.at]) ? in.at + 1 : in.at;
    const Object filter = d.has("F") ? d["F"] : d["Filter"];
    size_t end = from;
    if (filter.isNull() || (filter.isArray() && filter.items().empty())) {   // as long as its size says
        const auto number = [&](const char* a, const char* b, int other) { return static_cast<double>((d.has(a) ? d[a] : d[b]).integer(other)); };
        double components = 1, bits = number("BPC", "BitsPerComponent", 8);
        if ((d.has("IM") ? d["IM"] : d["ImageMask"]).boolean()) bits = 1;
        else if (const ColorSpaceRef space = ColorSpace::load(doc, d.has("CS") ? d["CS"] : d["ColorSpace"], resources)) components = space->components;
        const double size = std::ceil(number("W", "Width", 0) * components * bits / 8) * number("H", "Height", 0);
        if (size > 0 && size < static_cast<double>(code.size() - from)) end = from + static_cast<size_t>(size);
    }
    // Then EI, between spaces, with something that could be contents behind it.
    for (;; ++end) {
        if (end + 2 > code.size()) {
            end = code.size();
            in.at = end;
            break;
        }
        if (code[end] != 'E' || code[end + 1] != 'I' || (end != from && !isSpace(code[end - 1]))) continue;
        if (end + 2 < code.size() && !isSpace(code[end + 2])) continue;
        bool text = true;
        for (size_t i = end + 2; i < code.size() && i < end + 12; ++i) text = text && (code[i] < 0x80 && (code[i] >= 0x20 || isSpace(code[i])));
        if (!text) continue;
        in.at = end + 2;
        break;
    }
    StreamBody body;
    body.dict = std::move(d);
    body.own = std::make_shared<const Bytes>(code.begin() + static_cast<std::ptrdiff_t>(std::min(from, end)), code.begin() + static_cast<std::ptrdiff_t>(end));
    body.data = body.own->data();
    body.size = body.own->size();
    return Object::ofStream(std::move(body));
}

Picture loadImage(Document& doc, const Object& stream, const Object& resources, const gfx::Color& ink, float width, float height, Rendering how) {
    Picture out;
    const Dict& d = stream.dict();
    if (const Object intent = doc.at(d, "Intent"); intent.isName()) how.intent = intentOf(intent.text());
    out.smooth = doc.at(d, d.has("Interpolate") ? "Interpolate" : "I").boolean();
    if (doc.at(d, d.has("ImageMask") ? "ImageMask" : "IM").boolean()) {
        const std::optional<Plane> mask = coverage(doc, stream, true, width, height);
        if (!mask) return out;
        const uint32_t colour = packed(ink);
        Plane p;
        p.w = mask->w;
        p.h = mask->h;
        p.px.resize(mask->px.size() * 4);
        for (size_t i = 0; i < mask->px.size(); ++i) {
            p.px[4 * i] = static_cast<uint8_t>(colour);
            p.px[4 * i + 1] = static_cast<uint8_t>(colour >> 8);
            p.px[4 * i + 2] = static_cast<uint8_t>(colour >> 16);
            p.px[4 * i + 3] = mask->px[i];
        }
        out.image = shared(std::move(p));
        return out;
    }
    const Object soft = doc.at(d, "SMask"), mask = doc.at(d, "Mask");
    std::vector<double> key;
    if (mask.isArray() && !soft.isStream()) key = doc.numbers(mask);
    std::optional<Plane> p = colours(doc, stream, resources, width, height, key, how);
    if (!p) return out;
    if (soft.isStream() || mask.isStream())
        if (const std::optional<Plane> m = coverage(doc, soft.isStream() ? soft : mask, !soft.isStream(), width, height)) veil(*p, *m);
    out.image = shared(std::move(*p));
    return out;
}

} // namespace bro::pdf::read
