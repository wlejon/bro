#include "pdf/read/icc.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bro::pdf::read {

namespace {

constexpr std::array<float, 3> kD50{0.9642f, 1, 0.8249f};

constexpr uint32_t tag(const char (&s)[5]) {
    return static_cast<uint32_t>(static_cast<uint8_t>(s[0])) << 24 | static_cast<uint32_t>(static_cast<uint8_t>(s[1])) << 16 |
           static_cast<uint32_t>(static_cast<uint8_t>(s[2])) << 8 | static_cast<uint8_t>(s[3]);
}

float unit(float v) { return v > 0 ? std::min(v, 1.0f) : 0.0f; }

float encoded(float v) {
    v = unit(v);
    return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f;
}

/// Seen under D50 to sRGB, adapted to its white.
gfx::Color toSrgb(float x, float y, float z) {
    return {encoded(3.1338561f * x - 1.6168667f * y - 0.4906146f * z), encoded(-0.9787684f * x + 1.9161415f * y + 0.0334540f * z),
            encoded(0.0719453f * x - 0.2289914f * y + 1.4052427f * z), 1};
}

float fromLab(float t) { return t > 6.0f / 29 ? t * t * t : 108.0f / 841 * (t - 4.0f / 29); }

} // namespace

float IccProfile::Curve::operator()(float x) const {
    x = unit(x);
    if (kind < 0) {
        if (table.empty()) return x;
        const float at = x * static_cast<float>(table.size() - 1);
        const size_t i = std::min(static_cast<size_t>(at), table.size() - 1), j = std::min(i + 1, table.size() - 1);
        return table[i] + (table[j] - table[i]) * (at - static_cast<float>(i));
    }
    const float g = p[0], a = p[1], b = p[2], c = p[3], d = p[4], e = p[5], f = p[6];
    const auto power = [&](float v) { return v > 0 ? std::pow(v, g) : 0.0f; };
    switch (kind) {
    case 0: return unit(power(x));
    case 1: return unit(a * x + b >= 0 ? power(a * x + b) : 0);
    case 2: return unit(a * x + b >= 0 ? power(a * x + b) + c : c);
    case 3: return unit(x >= d ? power(a * x + b) : c * x);
    default: return unit(x >= d ? power(a * x + b) + e : c * x + f);
    }
}

bool IccProfile::find(uint32_t want, size_t& at, size_t& size) const {
    const size_t count = std::min<size_t>(u32(128), (file_.size() - 132) / 12);
    for (size_t i = 0; i < count; ++i) {
        const size_t p = 132 + 12 * i;
        if (u32(p) != want) continue;
        at = u32(p + 4);
        size = u32(p + 8);
        return at <= file_.size() && size <= file_.size() - at && size >= 8;
    }
    return false;
}

bool IccProfile::curve(size_t at, size_t end, Curve& out, size_t& used) const {
    if (at + 12 > end) return false;
    const uint32_t kind = u32(at);
    if (kind == tag("curv")) {
        const size_t n = u32(at + 8);
        if (n > (end - at - 12) / 2) return false;
        if (n == 1) {
            out.kind = 0;
            out.p[0] = static_cast<float>(u16(at + 12)) / 256;
        } else {
            out.table.resize(n);
            for (size_t i = 0; i < n; ++i) out.table[i] = static_cast<float>(u16(at + 12 + 2 * i)) / 65535;
        }
        used = 12 + 2 * n;
        return true;
    }
    if (kind != tag("para")) return false;
    static constexpr size_t kCounts[] = {1, 3, 4, 5, 7};
    const uint32_t form = u16(at + 8);
    if (form > 4 || at + 12 + 4 * kCounts[form] > end) return false;
    out.kind = static_cast<int>(form);
    for (size_t i = 0; i < kCounts[form]; ++i) out.p[i] = fixed(at + 12 + 4 * i);
    used = 12 + 4 * kCounts[form];
    return true;
}

bool IccProfile::curves(size_t at, size_t end, int count, std::vector<Curve>& out) const {
    out.resize(static_cast<size_t>(count));
    for (Curve& c : out) {
        size_t used = 0;
        if (at > end || !curve(at, end, c, used)) return false;
        at += (used + 3) & ~size_t{3};
    }
    return true;
}

std::shared_ptr<const IccProfile::Table> IccProfile::table(uint32_t want) const {
    size_t at = 0, size = 0;
    if (!find(want, at, size) || size < 32) return nullptr;
    const size_t end = at + size;
    const uint32_t kind = u32(at);
    auto t = std::make_shared<Table>();
    t->in = file_[at + 8];
    if (t->in != components_ || t->in > 15 || file_[at + 9] != 3) return nullptr;
    const size_t in = static_cast<size_t>(t->in);
    // As many samples as the grid has are there.
    const auto gridFits = [&] {
        double n = 3.0 * t->bytes;
        for (size_t i = 0; i < in; ++i) {
            if (t->grid[i] < 1) return false;
            n *= t->grid[i];
        }
        return t->samples <= end && n <= static_cast<double>(end - t->samples);
    };
    if (kind == tag("mft1") || kind == tag("mft2")) {
        const bool wide = kind == tag("mft2");
        if (size < 52) return nullptr;
        t->old = wide;
        t->bytes = wide ? 2 : 1;
        const size_t each = static_cast<size_t>(t->bytes), n = wide ? u16(at + 48) : 256, m = wide ? u16(at + 50) : 256, tables = at + (wide ? 52 : 48);
        std::fill_n(t->grid.begin(), in, static_cast<int>(file_[at + 10]));
        t->samples = tables + in * n * each;
        if (n < 2 || m < 2 || n > 4096 || m > 4096 || !gridFits()) return nullptr;
        size_t after = 3 * each;
        for (size_t i = 0; i < in; ++i) after *= static_cast<size_t>(t->grid[i]);
        after += t->samples;
        if (3 * m * each > end - after) return nullptr;
        const auto read = [&](size_t from, size_t count, size_t length, std::vector<Curve>& to) {
            to.resize(count);
            for (size_t c = 0; c < count; ++c) {
                to[c].table.resize(length);
                for (size_t i = 0; i < length; ++i) {
                    const size_t p = from + (c * length + i) * each;
                    to[c].table[i] = wide ? static_cast<float>(u16(p)) / 65535 : static_cast<float>(file_[p]) / 255;
                }
            }
        };
        read(tables, in, n, t->first);
        read(after, 3, m, t->last);
        return t;
    }
    if (kind != tag("mAB ")) return nullptr;
    const size_t b = u32(at + 12), matrix = u32(at + 16), m = u32(at + 20), grid = u32(at + 24), a = u32(at + 28);
    if (!b || b > size || !curves(at + b, end, 3, t->last)) return nullptr;
    if (m && (m > size || !curves(at + m, end, 3, t->middle))) return nullptr;
    if (matrix) {
        if (matrix > size || size - matrix < 48) return nullptr;
        for (size_t i = 0; i < 12; ++i) t->matrix[i] = fixed(at + matrix + 4 * i);
    }
    if (a && (a > size || !curves(at + a, end, t->in, t->first))) return nullptr;
    if (grid) {
        if (grid > size || size - grid < 20) return nullptr;
        for (size_t i = 0; i < in; ++i) t->grid[i] = file_[at + grid + i];
        t->bytes = file_[at + grid + 16];
        t->samples = at + grid + 20;
        if ((t->bytes != 1 && t->bytes != 2) || !gridFits()) return nullptr;
    } else if (in != 3) {
        return nullptr;
    }
    return t;
}

/// `v` holds the source's numbers from 0 to 1 and gets the three of the table.
bool IccProfile::lookUp(const Table& t, std::array<float, 16>& v) const {
    const size_t in = static_cast<size_t>(t.in);
    for (size_t i = 0; i < in; ++i) v[i] = i < t.first.size() ? t.first[i](v[i]) : unit(v[i]);
    if (t.bytes) {
        // Within a cell of the grid, along its edges in the order of how far
        // the point is along each: one corner more than there are components.
        std::array<size_t, 16> step{}, order{};
        std::array<float, 16> part{};
        size_t at = 0, stride = 1;
        for (size_t i = in; i-- > 0; stride *= static_cast<size_t>(t.grid[i])) {
            const float p = v[i] * static_cast<float>(t.grid[i] - 1);
            const size_t whole = std::min(static_cast<size_t>(p), static_cast<size_t>(std::max(t.grid[i] - 2, 0)));
            part[i] = t.grid[i] > 1 ? p - static_cast<float>(whole) : 0;
            step[i] = t.grid[i] > 1 ? stride : 0;
            at += whole * stride;
        }
        for (size_t i = 0; i < in; ++i) order[i] = i;
        std::sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(in), [&](size_t x, size_t y) { return part[x] > part[y]; });
        std::array<float, 3> sum{};
        const auto corner = [&](float weight) {
            for (size_t k = 0; k < 3; ++k) {
                const size_t p = t.samples + (at * 3 + k) * static_cast<size_t>(t.bytes);
                sum[k] += weight * (t.bytes == 2 ? static_cast<float>(u16(p)) / 65535 : static_cast<float>(file_[p]) / 255);
            }
        };
        float before = 1;
        for (size_t i = 0; i < in; ++i) {
            const float here = part[order[i]];
            if (before > here) corner(before - here);
            before = here;
            at += step[order[i]];
        }
        if (before > 0) corner(before);
        std::copy(sum.begin(), sum.end(), v.begin());
    }
    if (!t.middle.empty()) for (size_t i = 0; i < 3; ++i) v[i] = t.middle[i](v[i]);
    const std::array<float, 3> w{v[0], v[1], v[2]};
    const auto& m = t.matrix;
    for (size_t i = 0; i < 3; ++i) v[i] = t.last[i](m[3 * i] * w[0] + m[3 * i + 1] * w[1] + m[3 * i + 2] * w[2] + m[9 + i]);
    return true;
}

const IccProfile::Table* IccProfile::tableFor(Intent intent) const {
    const Table* const own = tables_[intent == Intent::Perceptual ? 0 : intent == Intent::Saturation ? 2 : 1].get();
    if (own) return own;
    for (const auto& t : tables_) if (t) return t.get();
    return nullptr;
}

/// Under D50, whose white is the paper's.
IccProfile::Xyz IccProfile::toXyz(const float* c, Intent intent) const {
    const auto lab = [](float l, float a, float b) {
        const float m = (l + 16) / 116;
        return Xyz{kD50[0] * fromLab(m + a / 500), fromLab(m), kD50[2] * fromLab(m - b / 200)};
    };
    if (const Table* const t = tableFor(intent)) {
        std::array<float, 16> v{};
        for (size_t i = 0; i < static_cast<size_t>(components_); ++i) v[i] = c[i];
        if (lab_) {
            const float most = t->old ? 65280.0f / 65535 : 1.0f, all = t->old ? 65535.0f / 256 : 255.0f;
            v[0] = c[0] / 100 * most;
            v[1] = (c[1] + 128) / all;
            v[2] = (c[2] + 128) / all;
        }
        lookUp(*t, v);
        if (pcsLab_) return t->old ? lab(v[0] * 65535 / 652.80f, v[1] * 65535 / 256 - 128, v[2] * 65535 / 256 - 128) : lab(v[0] * 100, v[1] * 255 - 128, v[2] * 255 - 128);
        constexpr float kAll = 65535.0f / 32768;
        return {v[0] * kAll, v[1] * kAll, v[2] * kAll};
    }
    if (tone_.size() == 1) {
        const float y = tone_[0](c[0]);
        return pcsLab_ ? lab(y * 100, 0, 0) : Xyz{kD50[0] * y, y, kD50[2] * y};
    }
    const float r = tone_[0](c[0]), g = tone_[1](c[1]), b = tone_[2](c[2]);
    const auto& m = primaries_;
    return {m[0] * r + m[1] * g + m[2] * b, m[3] * r + m[4] * g + m[5] * b, m[6] * r + m[7] * g + m[8] * b};
}

gfx::Color IccProfile::rgb(const float* c, const Rendering& how) const {
    Xyz v = toXyz(c, how.intent);
    if (how.intent == Intent::Absolute) {
        for (size_t i = 0; i < 3; ++i) v[i] *= white_[i] / kD50[i];
    } else if (how.blackPoint) {
        const float black = black_[how.intent == Intent::Perceptual ? 0 : how.intent == Intent::Saturation ? 2 : 1];
        for (size_t i = 0; i < 3; ++i) v[i] = (v[i] - kD50[i] * black) / (1 - black);
    }
    return toSrgb(v[0], v[1], v[2]);
}

std::shared_ptr<const IccProfile> IccProfile::load(Bytes file, int components) {
    if (file.size() < 144 || file.size() > (size_t{64} << 20)) return nullptr;
    const auto p = std::make_shared<IccProfile>();
    p->file_ = std::move(file);
    const uint32_t space = p->u32(16), pcs = p->u32(20);
    int n = space == tag("GRAY") ? 1 : space == tag("CMYK") ? 4 : space == tag("RGB ") || space == tag("Lab ") || space == tag("CMY ") || space == tag("HSV ") || space == tag("YCbr") || space == tag("XYZ ") ? 3 : 0;
    if (!n && (space & 0xFFFFFF) == (tag("0CLR") & 0xFFFFFF)) {   // "2CLR" to "FCLR"
        const uint32_t d = space >> 24;
        n = d >= '2' && d <= '9' ? static_cast<int>(d - '0') : d >= 'A' && d <= 'F' ? static_cast<int>(d - 'A') + 10 : 0;
    }
    if (n < 1 || n != components || (pcs != tag("Lab ") && pcs != tag("XYZ "))) return nullptr;
    p->components_ = n;
    p->lab_ = space == tag("Lab ");
    p->pcsLab_ = pcs == tag("Lab ");
    p->tables_ = {p->table(tag("A2B0")), p->table(tag("A2B1")), p->table(tag("A2B2"))};
    size_t at = 0, size = 0, used = 0;
    if (p->find(tag("wtpt"), at, size) && size >= 20)
        for (size_t i = 0; i < 3; ++i) if (const float w = p->fixed(at + 8 + 4 * i); w > 0.01f && w < 2) p->white_[i] = w;
    if (!p->tableFor(Intent::Relative)) {
        const auto tone = [&](uint32_t t) {
            Curve c;
            if (!p->find(t, at, size) || !p->curve(at, at + size, c, used)) return false;
            p->tone_.push_back(std::move(c));
            return true;
        };
        if (n == 1) {
            if (!tone(tag("kTRC"))) return nullptr;
        } else if (space == tag("RGB ") && !p->pcsLab_) {
            if (!tone(tag("rTRC")) || !tone(tag("gTRC")) || !tone(tag("bTRC"))) return nullptr;
            const uint32_t columns[] = {tag("rXYZ"), tag("gXYZ"), tag("bXYZ")};
            for (size_t i = 0; i < 3; ++i) {
                if (!p->find(columns[i], at, size) || size < 20) return nullptr;
                for (size_t k = 0; k < 3; ++k) p->primaries_[3 * k + i] = p->fixed(at + 8 + 4 * k);
            }
        } else {
            return nullptr;
        }
    }
    // The darkest it has: all inks, or no light.
    std::array<float, 16> dark{};
    if (space != tag("GRAY") && space != tag("RGB ") && !p->lab_) std::fill_n(dark.begin(), static_cast<size_t>(n), 1.0f);
    for (size_t i = 0; i < 3; ++i) {
        const float y = p->toXyz(dark.data(), i == 0 ? Intent::Perceptual : i == 1 ? Intent::Relative : Intent::Saturation)[1];
        p->black_[i] = std::clamp(y, 0.0f, 0.18f);
        if (!(p->black_[i] >= 0)) return nullptr;   // its numbers are none
    }
    if (space == tag("RGB ")) {
        p->srgb_ = true;
        for (int i = 0; i < 27 && p->srgb_; ++i) {
            const float c[] = {static_cast<float>(i % 3) / 2, static_cast<float>(i / 3 % 3) / 2, static_cast<float>(i / 9) / 2};
            const gfx::Color q = p->rgb(c, {});
            p->srgb_ = std::fabs(q.r - c[0]) < 0.012f && std::fabs(q.g - c[1]) < 0.012f && std::fabs(q.b - c[2]) < 0.012f;
        }
    }
    return p;
}

} // namespace bro::pdf::read
