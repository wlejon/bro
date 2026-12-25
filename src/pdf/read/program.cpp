// Embedded TrueType, OpenType and CFF programs. HarfBuzz draws them; what a PDF
// asks of them besides (CIDs, a CFF's encoding, old cmaps) is read here.

#include "pdf/read/font.h"

#include <hb.h>
#include <hb-ot.h>

#include <algorithm>
#include <cmath>

namespace bro::pdf::read {

namespace {

constexpr uint32_t tag(const char (&s)[5]) {
    return static_cast<uint32_t>(static_cast<uint8_t>(s[0])) << 24 | static_cast<uint32_t>(static_cast<uint8_t>(s[1])) << 16 |
           static_cast<uint32_t>(static_cast<uint8_t>(s[2])) << 8 | static_cast<uint32_t>(static_cast<uint8_t>(s[3]));
}

/// Numbers out of bounds are 0.
struct View {
    const uint8_t* p = nullptr;
    size_t size = 0;
    uint32_t u8(size_t at) const { return at < size ? p[at] : 0u; }
    uint32_t u16(size_t at) const { return at + 2 <= size ? static_cast<uint32_t>(p[at] << 8 | p[at + 1]) : 0u; }
    uint32_t u32(size_t at) const { return u16(at) << 16 | u16(at + 2); }
    uint32_t number(size_t at, uint32_t bytes) const {
        uint32_t v = 0;
        for (uint32_t i = 0; i < bytes; ++i) v = v << 8 | u8(at + i);
        return v;
    }
};

/// A CFF INDEX: where its items are.
struct Index {
    View file;
    size_t at = 0, data = 0, end = 0;
    uint32_t count = 0, width = 1;
    Index(View f, size_t where) : file(f), at(where) {
        count = f.u16(at);
        if (!count) {
            end = at + 2;
            return;
        }
        width = std::clamp<uint32_t>(f.u8(at + 2), 1, 4);
        data = at + 3 + (static_cast<size_t>(count) + 1) * width - 1;
        end = data + offset(count);
    }
    size_t offset(uint32_t i) const { return file.number(at + 3 + static_cast<size_t>(i) * width, width); }
    View item(uint32_t i) const {
        if (i >= count) return {};
        const size_t a = data + offset(i), b = data + offset(i + 1);
        return a <= b && b <= file.size ? View{file.p + a, b - a} : View{};
    }
};

/// A CFF DICT: the operands of each operator (two-byte ones from 1200).
std::unordered_map<int, std::vector<double>> readDict(View d) {
    std::unordered_map<int, std::vector<double>> out;
    std::vector<double> stack;
    for (size_t i = 0; i < d.size;) {
        const int b = static_cast<int>(d.p[i++]);
        if (b <= 21) {
            const int op = b == 12 ? 1200 + static_cast<int>(d.u8(i++)) : b;
            out[op] = std::move(stack);
            stack.clear();
        } else if (b == 28) {
            stack.push_back(static_cast<int16_t>(d.u16(i)));
            i += 2;
        } else if (b == 29) {
            stack.push_back(static_cast<int32_t>(d.u32(i)));
            i += 4;
        } else if (b == 30) {
            std::string s;
            for (bool more = true; more && i < d.size && s.size() < 64;) {
                const int two = static_cast<int>(d.p[i++]);
                for (const int n : {two >> 4, two & 15}) {
                    if (n == 15) { more = false; break; }
                    if (n < 10) s.push_back(static_cast<char>('0' + n));
                    else if (n == 10) s.push_back('.');
                    else if (n == 11) s.push_back('E');
                    else if (n == 12) s += "E-";
                    else if (n == 14) s.push_back('-');
                }
            }
            // Read by hand: strtod minds the locale.
            double v = 0, scale = 0;
            int exponent = 0;
            bool negative = false, down = false;
            size_t k = 0;
            if (k < s.size() && s[k] == '-') negative = true, ++k;
            for (; k < s.size() && s[k] != 'E'; ++k) {
                if (s[k] == '.') scale = 1;
                else if (s[k] != '-') {
                    v = v * 10 + (s[k] - '0');
                    scale *= 10;
                }
            }
            if (k < s.size()) ++k;
            for (; k < s.size(); ++k) {
                if (s[k] == '-') down = true;
                else if (s[k] >= '0' && s[k] <= '9') exponent = std::min(exponent * 10 + (s[k] - '0'), 400);
            }
            if (scale > 0) v /= scale;
            v *= std::pow(10.0, down ? -exponent : exponent);
            stack.push_back(std::isfinite(v) ? (negative ? -v : v) : 0);
        } else if (b >= 32 && b <= 246) {
            stack.push_back(b - 139);
        } else if (b >= 247 && b <= 250) {
            stack.push_back((b - 247) * 256 + static_cast<int>(d.u8(i++)) + 108);
        } else if (b >= 251 && b <= 254) {
            stack.push_back(-(b - 251) * 256 - static_cast<int>(d.u8(i++)) - 108);
        }
        if (stack.size() > 64) stack.clear();
    }
    return out;
}

gfx::Matrix toMatrix(const std::vector<double>& v) {
    const auto f = [&](size_t i) { return static_cast<float>(v[i]); };
    return {f(0), f(1), f(2), f(3), f(4), f(5)};
}

struct Pen {
    gfx::Path path;
    int left = 100'000;   // segments
};
Pen* pen(void* data) {
    Pen* p = static_cast<Pen*>(data);
    return p->left-- > 0 ? p : nullptr;
}

} // namespace

struct Program::Hb {
    hb_face_t* face = nullptr;
    hb_font_t* font = nullptr;
    ~Hb() {
        hb_font_destroy(font);
        hb_face_destroy(face);
    }
};

Program::~Program() = default;

std::shared_ptr<Program> Program::load(Bytes file) {
    std::shared_ptr<Program> p(new Program);
    p->file_ = std::move(file);
    p->codes_.fill(-1);
    View v{p->file_.data(), p->file_.size()};
    if (v.size < 12) return nullptr;
    size_t at = 0;
    if (v.u32(0) == tag("ttcf")) at = v.u32(12);
    const uint32_t magic = v.u32(at);
    float upem = 1000;
    if (magic == tag("OTTO") || magic == tag("true") || magic == 0x00010000 || magic == tag("typ1") || magic == 0x00020000) {
        const uint32_t n = std::min<uint32_t>(v.u16(at + 4), 256);
        for (uint32_t i = 0; i < n; ++i) {
            const size_t e = at + 12 + size_t{16} * i;
            const Table t{v.u32(e), v.u32(e + 8), v.u32(e + 12)};
            if (t.at < v.size) p->tables_.push_back({t.tag, t.at, std::min(t.size, v.size - t.at)});
        }
        for (const Table& t : p->tables_) {
            const View table{v.p + t.at, t.size};
            if (t.tag == tag("maxp")) p->glyphs_ = table.u16(4);
            else if (t.tag == tag("head") && table.u16(18) >= 16) upem = static_cast<float>(table.u16(18));
            else if (t.tag == tag("CFF ")) p->cff_ = true;
        }
        for (const Table& t : p->tables_)
            if (t.tag == tag("CFF ") && !p->readCff(v.p + t.at, t.size)) return nullptr;
        p->matrix_ = gfx::Matrix::scale(1 / upem, 1 / upem);
    } else if (v.u8(0) == 1 && v.u8(2) >= 4 && v.u8(2) < 64) {
        p->cff_ = true;
        if (!p->readCff(v.p, v.size)) return nullptr;
        p->tables_.push_back({tag("CFF "), 0, v.size});
        p->maxp_ = {0, 0, 0x50, 0, static_cast<uint8_t>(p->glyphs_ >> 8), static_cast<uint8_t>(p->glyphs_)};
    } else {
        return nullptr;
    }

    p->hb_ = std::make_unique<Hb>();
    p->hb_->face = hb_face_create_for_tables(
        [](hb_face_t*, hb_tag_t want, void* user) -> hb_blob_t* {
            const Program& self = *static_cast<const Program*>(user);
            const auto blob = [](const uint8_t* data, size_t size) {
                return hb_blob_create(reinterpret_cast<const char*>(data), static_cast<unsigned int>(size), HB_MEMORY_MODE_READONLY, nullptr, nullptr);
            };
            if (want == tag("maxp") && !self.maxp_.empty()) return blob(self.maxp_.data(), self.maxp_.size());
            for (const Table& t : self.tables_) if (t.tag == want) return blob(self.file_.data() + t.at, t.size);
            return nullptr;
        },
        p.get(), nullptr);
    hb_face_set_upem(p->hb_->face, static_cast<unsigned int>(upem));
    if (!p->maxp_.empty()) hb_face_set_glyph_count(p->hb_->face, p->glyphs_);
    p->hb_->font = hb_font_create(p->hb_->face);
    hb_font_set_scale(p->hb_->font, static_cast<int>(upem), static_cast<int>(upem));
    return p;
}

bool Program::readCff(const uint8_t* data, size_t size) {
    const View v{data, size};
    const Index names(v, v.u8(2)), tops(v, names.end), strings(v, tops.end);
    if (!tops.count) return false;
    auto top = readDict(tops.item(0));
    const auto offset = [&](int op, size_t other) {
        const auto it = top.find(op);
        return it == top.end() || it->second.empty() ? other : static_cast<size_t>(std::clamp(it->second[0], 0.0, 4e9));
    };
    const Index glyphs(v, offset(17, 0));
    if (!offset(17, 0) || !glyphs.count) return false;
    glyphs_ = glyphs.count;

    const bool cid = top.count(1230) != 0;
    const auto matrix = [](std::unordered_map<int, std::vector<double>>& d) -> const std::vector<double>* {
        const auto it = d.find(1207);
        return it != d.end() && it->second.size() == 6 && it->second[0] != 0 && it->second[3] != 0 ? &it->second : nullptr;
    };
    if (const auto* m = matrix(top)) matrix_ = toMatrix(*m);
    if (cid && offset(1236, 0)) {
        const Index fonts(v, offset(1236, 0));
        auto first = readDict(fonts.item(0));
        if (const auto* m = matrix(first)) matrix_ = matrix(top) ? matrix_ * toMatrix(*m) : toMatrix(*m);
    }

    // The charset: which SID or CID each glyph has.
    std::vector<uint32_t> sids{0};
    if (size_t at = offset(15, 0); at > 2) {
        const uint32_t format = v.u8(at++);
        while (sids.size() < glyphs_ && at < v.size) {
            uint32_t first = v.u16(at), left = 0;
            at += 2;
            if (format == 1) left = v.u8(at++);
            else if (format == 2) left = v.u16(at), at += 2;
            else if (format != 0) break;
            for (uint32_t k = 0; k <= left && sids.size() < glyphs_; ++k) sids.push_back(first + k);
        }
    } else {
        for (uint32_t i = 1; i < glyphs_; ++i) sids.push_back(i);
    }
    if (cid) {
        for (size_t i = 0; i < sids.size(); ++i) cids_.emplace(sids[i], static_cast<int>(i));
        return true;
    }

    size_t at = offset(16, 0);
    if (at <= 1) return true;   // a standard encoding: by name
    const uint32_t format = v.u8(at++), n = v.u8(at++);
    int glyph = 1;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t first = v.u8(at++), left = format & 127 ? v.u8(at++) : 0u;
        for (uint32_t k = 0; k <= left && first + k < 256; ++k, ++glyph) if (static_cast<uint32_t>(glyph) < glyphs_) codes_[first + k] = glyph;
    }
    if (format & 128) {
        const uint32_t more = v.u8(at++);
        for (uint32_t i = 0; i < more; ++i, at += 3) {
            const auto it = std::find(sids.begin(), sids.end(), v.u16(at + 1));
            if (it != sids.end()) codes_[v.u8(at)] = static_cast<int>(it - sids.begin());
        }
    }
    return true;
}

gfx::Path Program::outline(uint32_t glyph) const {
    static hb_draw_funcs_t* const funcs = [] {
        hb_draw_funcs_t* f = hb_draw_funcs_create();
        hb_draw_funcs_set_move_to_func(
            f, [](hb_draw_funcs_t*, void* d, hb_draw_state_t*, float x, float y, void*) { if (Pen* p = pen(d)) p->path.moveTo(x, y); }, nullptr, nullptr);
        hb_draw_funcs_set_line_to_func(
            f, [](hb_draw_funcs_t*, void* d, hb_draw_state_t*, float x, float y, void*) { if (Pen* p = pen(d)) p->path.lineTo(x, y); }, nullptr, nullptr);
        hb_draw_funcs_set_quadratic_to_func(
            f,
            [](hb_draw_funcs_t*, void* d, hb_draw_state_t*, float cx, float cy, float x, float y, void*) {
                if (Pen* p = pen(d)) p->path.quadTo({cx, cy}, {x, y});
            },
            nullptr, nullptr);
        hb_draw_funcs_set_cubic_to_func(
            f,
            [](hb_draw_funcs_t*, void* d, hb_draw_state_t*, float ax, float ay, float bx, float by, float x, float y, void*) {
                if (Pen* p = pen(d)) p->path.cubicTo({ax, ay}, {bx, by}, {x, y});
            },
            nullptr, nullptr);
        hb_draw_funcs_set_close_path_func(f, [](hb_draw_funcs_t*, void* d, hb_draw_state_t*, void*) { if (Pen* p = pen(d)) p->path.close(); }, nullptr, nullptr);
        hb_draw_funcs_make_immutable(f);
        return f;
    }();
    if (glyph >= glyphs_) return {};
    Pen p;
    hb_font_draw_glyph(hb_->font, glyph, funcs, &p);
    if (!p.path.finite()) return {};
    return p.path.transformed(matrix_);
}

int Program::named(const std::string& name) const {
    if (name.empty() || cidKeyed()) return -1;
    hb_codepoint_t g = 0;
    if (!hb_font_get_glyph_from_name(hb_->font, name.data(), static_cast<int>(name.size()), &g)) return -1;
    return static_cast<int>(g);
}

int Program::ofCid(uint32_t cid) const {
    const auto it = cids_.find(cid);
    return it == cids_.end() ? 0 : it->second;
}

uint32_t Program::lookup(const uint8_t* data, size_t size, uint32_t code) {
    const View t{data, size};
    switch (t.u16(0)) {
    case 0: return code < 256 ? t.u8(6 + code) : 0;
    case 4: {
        if (code > 0xFFFF) return 0;
        const size_t n = t.u16(6) / 2;
        size_t low = 0, high = n;
        while (low < high) {
            const size_t mid = (low + high) / 2;
            if (t.u16(14 + 2 * mid) < code) low = mid + 1;
            else high = mid;
        }
        if (low >= n) return 0;
        const size_t starts = 16 + 2 * n, deltas = starts + 2 * n, offsets = deltas + 2 * n;
        const uint32_t start = t.u16(starts + 2 * low), delta = t.u16(deltas + 2 * low), offset = t.u16(offsets + 2 * low);
        if (code < start) return 0;
        if (!offset) return (code + delta) & 0xFFFF;
        const uint32_t g = t.u16(offsets + 2 * low + offset + 2 * static_cast<size_t>(code - start));
        return g ? (g + delta) & 0xFFFF : 0;
    }
    case 6: {
        const uint32_t first = t.u16(6), count = t.u16(8);
        return code >= first && code - first < count ? t.u16(10 + 2 * static_cast<size_t>(code - first)) : 0;
    }
    case 12: {
        size_t low = 0, high = std::min<size_t>(t.u32(12), size / 12);
        while (low < high) {
            const size_t mid = (low + high) / 2;
            if (t.u32(16 + 12 * mid + 4) < code) low = mid + 1;
            else high = mid;
        }
        const size_t e = 16 + 12 * low;
        if (e + 12 > size || code < t.u32(e) || code > t.u32(e + 4)) return 0;
        return t.u32(e + 8) + (code - t.u32(e));
    }
    default: return 0;
    }
}

int Program::mapped(int platform, int encoding, uint32_t code) const {
    for (const Table& table : tables_) {
        if (table.tag != tag("cmap")) continue;
        const View t{file_.data() + table.at, table.size};
        const uint32_t n = std::min<uint32_t>(t.u16(2), 64);
        size_t best = 0;
        for (uint32_t i = 0; i < n; ++i) {
            const size_t e = 4 + size_t{8} * i;
            const int p = static_cast<int>(t.u16(e)), q = static_cast<int>(t.u16(e + 2));
            const size_t where = t.u32(e + 4);
            if (where >= t.size) continue;
            if (p == platform && q == encoding) {
                best = where;
                break;
            }
            // Any other Unicode table will do for (3, 1).
            if (platform == 3 && encoding == 1 && (p == 0 || (p == 3 && q == 10)) && t.u16(where) != 14) best = where;
        }
        return best ? static_cast<int>(std::min<uint32_t>(lookup(t.p + best, t.size - best, code), 0xFFFF)) : -1;
    }
    return -1;
}

char32_t Program::charOf(uint32_t glyph) const {
    if (!listed_) {
        listed_ = true;
        if (mapped(3, 1, 0x20) >= 0) {
            for (uint32_t c = 0x20; c < 0x10000; ++c)
                if (const int g = mapped(3, 1, c); g > 0 && (c < 0xE000 || c >= 0xF900)) chars_.emplace(static_cast<uint32_t>(g), c);
        }
    }
    const auto it = chars_.find(glyph);
    return it == chars_.end() ? 0 : it->second;
}

} // namespace bro::pdf::read
