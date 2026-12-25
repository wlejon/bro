#include "pdf/read/type1.h"

#include "pdf/read/encoding.h"

#include <algorithm>
#include <cstdlib>

namespace bro::pdf::read {

namespace {

constexpr size_t kMostGlyphs = 70'000;

/// Type 1's cipher: eexec's key is 55665, a charstring's 4330.
void open(const uint8_t* data, size_t size, uint16_t key, size_t skip, std::string& out) {
    out.clear();
    out.reserve(size);
    for (size_t i = 0; i < size; ++i) {
        const uint8_t c = data[i];
        if (i >= skip) out.push_back(static_cast<char>(c ^ (key >> 8)));
        key = static_cast<uint16_t>((c + key) * 52845u + 22719u);
    }
}

bool isHex(int c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

/// Hexadecimal digits up to the first thing that is not one.
void asciiHex(const uint8_t* data, size_t size, Bytes& out) {
    int high = -1;
    for (size_t i = 0; i < size; ++i) {
        const int c = data[i];
        if (!isHex(c)) {
            if (isSpace(c)) continue;
            break;
        }
        const int d = c <= '9' ? c - '0' : (c | 32) - 'a' + 10;
        if (high < 0) high = d;
        else {
            out.push_back(static_cast<uint8_t>(high << 4 | d));
            high = -1;
        }
    }
}

/// A PFB's segments joined.
Bytes unwrapped(const Bytes& file) {
    if (file.size() < 6 || file[0] != 0x80) return file;
    Bytes out;
    for (size_t at = 0; at + 6 <= file.size() && file[at] == 0x80 && file[at + 1] != 3;) {
        const size_t n = file[at + 2] | static_cast<size_t>(file[at + 3]) << 8 | static_cast<size_t>(file[at + 4]) << 16 | static_cast<size_t>(file[at + 5]) << 24;
        at += 6;
        const size_t take = std::min(n, file.size() - at);
        out.insert(out.end(), file.begin() + static_cast<std::ptrdiff_t>(at), file.begin() + static_cast<std::ptrdiff_t>(at + take));
        at += take;
    }
    return out;
}

} // namespace

struct Type1::Run {
    gfx::Path path;
    std::array<float, 48> stack{};
    int n = 0;
    std::vector<float> ps;        // what othersubrs leave for pop
    std::vector<gfx::Point> flex;
    bool flexing = false, ended = false;
    gfx::Point at, bearing;
    int steps = 0;

    void push(float v) { if (n < 48) stack[static_cast<size_t>(n++)] = v; }
    float pop() { return n ? stack[static_cast<size_t>(--n)] : 0; }
    float arg(int i) const { return i >= 0 && i < n ? stack[static_cast<size_t>(i)] : 0; }
    void move(float dx, float dy) {
        at = at + gfx::Point{dx, dy};
        if (flexing) flex.push_back(at);
        else path.moveTo(at);
    }
    void line(float dx, float dy) {
        at = at + gfx::Point{dx, dy};
        path.lineTo(at);
    }
    void curve(float a, float b, float c, float d, float e, float f) {
        const gfx::Point p1 = at + gfx::Point{a, b}, p2 = p1 + gfx::Point{c, d};
        at = p2 + gfx::Point{e, f};
        path.cubicTo(p1, p2, at);
    }
};

std::shared_ptr<const Type1> Type1::load(const Bytes& file) {
    const Bytes b = unwrapped(file);
    const std::string_view all(reinterpret_cast<const char*>(b.data()), b.size());
    size_t eexec = all.find("eexec");
    if (eexec == std::string_view::npos) return nullptr;
    auto font = std::make_shared<Type1>();

    // The open part: the matrix and the encoding.
    const std::string_view head = all.substr(0, eexec);
    if (const size_t m = head.find("/FontMatrix"); m != std::string_view::npos) {
        Parser in(b.data(), eexec, m + 11, false);
        const Object a = in.next();
        if (a.items().size() == 6) {
            float v[6];
            for (size_t i = 0; i < 6; ++i) v[i] = static_cast<float>(a.items()[i].number());
            if (v[0] != 0 && v[3] != 0) font->matrix_ = {v[0], v[1], v[2], v[3], v[4], v[5]};
        }
    }
    if (const size_t e = head.find("/Encoding"); e != std::string_view::npos) {
        Parser in(b.data(), eexec, e + 9, false);
        Object o = in.next();
        if (!o.isKeyword("StandardEncoding")) {
            font->standard_ = false;
            if (o.isArray()) {
                for (size_t i = 0; i < o.items().size() && i < 256; ++i) font->encoding_[i] = o.items()[i].text();
            } else {
                for (int guard = 0; guard < 4096; ++guard) {
                    o = in.next();
                    if (o.kind() == Object::Kind::End || o.isKeyword("def") || o.isKeyword("readonly")) break;
                    if (!o.isKeyword("dup")) continue;
                    const Object code = in.next(), name = in.next();
                    if (code.isInt() && code.integer() >= 0 && code.integer() < 256 && name.isName())
                        font->encoding_[static_cast<size_t>(code.integer())] = name.text();
                }
            }
        }
    }

    // The sealed part: in bytes, or in hexadecimal digits.
    eexec += 5;
    while (eexec < b.size() && isSpace(b[eexec])) ++eexec;
    if (b.size() - eexec < 8) return nullptr;
    std::string plain;
    if (std::all_of(b.begin() + static_cast<std::ptrdiff_t>(eexec), b.begin() + static_cast<std::ptrdiff_t>(eexec) + 4, isHex)) {
        Bytes raw;
        asciiHex(b.data() + eexec, b.size() - eexec, raw);
        open(raw.data(), raw.size(), 55665, 4, plain);
    } else {
        open(b.data() + eexec, b.size() - eexec, 55665, 4, plain);
    }
    if (!font->readPrivate(Bytes(plain.begin(), plain.end()))) return nullptr;
    return font;
}

bool Type1::readPrivate(const Bytes& b) {
    const std::string_view all(reinterpret_cast<const char*>(b.data()), b.size());
    if (const size_t p = all.find("/lenIV"); p != std::string_view::npos) {
        Parser in(b.data(), b.size(), p + 6, false);
        skip_ = std::clamp(in.next().integer(4), -1, 64);
    }
    // "<length> RD <bytes>": RD is any word, and one space follows it.
    const auto binary = [&](Parser& in, std::string& out) {
        const Object n = in.next(), word = in.next();
        if (!n.isInt() || word.kind() != Object::Kind::Keyword || n.integer() < 0) return false;
        const size_t from = in.at + 1, size = static_cast<size_t>(n.integer());
        if (from > b.size() || size > b.size() - from) return false;
        if (skip_ < 0) out.assign(all.substr(from, size));
        else open(b.data() + from, size, 4330, static_cast<size_t>(skip_), out);
        in.at = from + size;
        return true;
    };
    const size_t chars = all.find("/CharStrings");
    if (const size_t s = all.find("/Subrs"); s != std::string_view::npos) {
        Parser in(b.data(), chars != std::string_view::npos && chars > s ? chars : b.size(), s + 6, false);
        for (;;) {
            const Object o = in.next();
            if (o.kind() == Object::Kind::End) break;
            if (!o.isKeyword("dup")) continue;
            const Object index = in.next();
            std::string code;
            if (!index.isInt() || !binary(in, code)) break;
            if (subrs_.size() < kMostGlyphs) subrs_[index.integer()] = std::move(code);
        }
    }
    if (chars == std::string_view::npos) return false;
    Parser in(b.data(), b.size(), chars + 12, false);
    while (glyphs_.size() < kMostGlyphs) {
        const Object o = in.next();
        if (o.kind() == Object::Kind::End || (o.isKeyword("end") && !glyphs_.empty())) break;
        if (!o.isName()) continue;
        std::string code;
        if (!binary(in, code)) break;
        glyphs_.emplace(o.text(), std::move(code));
    }
    return !glyphs_.empty();
}

gfx::Path Type1::outline(std::string_view name) const {
    const auto it = glyphs_.find(std::string(name));
    if (it == glyphs_.end()) return {};
    Run r;
    run(r, it->second, 0);
    return r.path.transformed(matrix_);
}

void Type1::run(Run& r, const std::string& code, int depth) const {
    if (depth > 12) return;
    for (size_t i = 0; i < code.size() && !r.ended;) {
        if (++r.steps > 200'000) {
            r.ended = true;
            return;
        }
        const int c = static_cast<uint8_t>(code[i++]);
        const auto byte = [&] { return i < code.size() ? static_cast<int>(static_cast<uint8_t>(code[i++])) : 0; };
        if (c >= 32) {
            if (c < 247) r.push(static_cast<float>(c - 139));
            else if (c < 251) r.push(static_cast<float>((c - 247) * 256 + byte() + 108));
            else if (c < 255) r.push(static_cast<float>(-(c - 251) * 256 - byte() - 108));
            else {
                uint32_t v = 0;
                for (int k = 0; k < 4; ++k) v = v << 8 | static_cast<uint32_t>(byte());
                r.push(static_cast<float>(static_cast<int32_t>(v)));
            }
            continue;
        }
        switch (c) {
        case 13:   // hsbw
            r.bearing = {r.arg(0), 0};
            r.at = r.at + r.bearing;
            break;
        case 4: r.move(0, r.arg(r.n - 1)); break;
        case 21: r.move(r.arg(r.n - 2), r.arg(r.n - 1)); break;
        case 22: r.move(r.arg(r.n - 1), 0); break;
        case 5: r.line(r.arg(0), r.arg(1)); break;
        case 6: r.line(r.arg(0), 0); break;
        case 7: r.line(0, r.arg(0)); break;
        case 8: r.curve(r.arg(0), r.arg(1), r.arg(2), r.arg(3), r.arg(4), r.arg(5)); break;
        case 30: r.curve(0, r.arg(0), r.arg(1), r.arg(2), r.arg(3), 0); break;
        case 31: r.curve(r.arg(0), 0, r.arg(1), r.arg(2), 0, r.arg(3)); break;
        case 9: r.path.close(); break;
        case 10: {   // callsubr
            const auto it = subrs_.find(static_cast<int>(r.pop()));
            if (it != subrs_.end()) run(r, it->second, depth + 1);
            continue;
        }
        case 11: return;
        case 14: r.ended = true; return;
        case 12: {
            const int e = byte();
            if (e == 12) {   // div
                const float b = r.pop(), a = r.pop();
                r.push(b != 0 ? a / b : 0);
                continue;
            }
            if (e == 16) {   // callothersubr
                const int which = static_cast<int>(r.pop()), n = std::clamp(static_cast<int>(r.pop()), 0, r.n);
                r.ps.clear();
                for (int k = 0; k < n; ++k) r.ps.push_back(r.pop());   // the last is popped first
                if (which == 1) {
                    r.flexing = true;
                    r.flex.clear();
                } else if (which == 0 && r.flexing) {
                    r.flexing = false;
                    if (r.flex.size() >= 7) {
                        const auto& f = r.flex;
                        r.path.cubicTo(f[1], f[2], f[3]);
                        r.path.cubicTo(f[4], f[5], f[6]);
                        r.at = f[6];
                    }
                    r.ps = {r.at.y, r.at.x};
                } else if (which == 3) {
                    r.ps = {3};
                }
                continue;
            }
            if (e == 17) {   // pop
                float v = 0;
                if (!r.ps.empty()) {
                    v = r.ps.back();
                    r.ps.pop_back();
                }
                r.push(v);
                continue;
            }
            if (e == 33) {   // setcurrentpoint
                r.at = {r.arg(0), r.arg(1)};
            } else if (e == 7) {   // sbw
                r.bearing = {r.arg(0), r.arg(1)};
                r.at = r.at + r.bearing;
            } else if (e == 6) {   // seac: a letter and its accent, by their standard codes
                const float asb = r.arg(0), adx = r.arg(1), ady = r.arg(2);
                const auto named = [&](float v) { return std::string(nameOfChar(encodedChar(Encoding::Standard, static_cast<int>(v)))); };
                const std::string base = named(r.arg(3)), accent = named(r.arg(4));
                const gfx::Point bearing = r.bearing;
                r.n = 0;
                if (const auto it = glyphs_.find(base); it != glyphs_.end()) {
                    r.at = {};
                    run(r, it->second, depth + 1);
                }
                if (const auto it = glyphs_.find(accent); it != glyphs_.end()) {
                    r.ended = false;
                    r.n = 0;
                    r.at = {bearing.x - asb + adx, ady};
                    run(r, it->second, depth + 1);
                }
                r.ended = true;
                return;
            }
            break;   // hints and dotsection leave no mark
        }
        default: break;
        }
        r.n = 0;
    }
}

} // namespace bro::pdf::read
