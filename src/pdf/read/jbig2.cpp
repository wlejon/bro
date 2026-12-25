// JBIG2 (ITU-T T.88) as PDF embeds it: arithmetic-coded, Huffman-coded and MMR
// regions, symbol dictionaries, text, halftones and refinement.

#include "pdf/read/arithmetic.h"
#include "pdf/read/filters.h"
#include "pdf/read/jbig2_huffman.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <map>
#include <memory>
#include <utility>

namespace bro::pdf::read {

namespace {

constexpr int64_t kLargest = int64_t{1} << 27;   // pixels of one bitmap

using jbig2::Failed;
using jbig2::HuffmanBits;
using jbig2::HuffmanLine;
using jbig2::HuffmanTable;
using jbig2::standardTable;

struct Bitmap {
    int w = 0, h = 0;
    Bytes px;   // a byte each
    Bitmap() = default;
    Bitmap(int64_t width, int64_t height, uint8_t v = 0) {
        if (width < 0 || height < 0 || (height && width > kLargest / height) || width > kLargest || height > kLargest)
            throw Failed{"a bitmap too large"};
        w = static_cast<int>(width);
        h = static_cast<int>(height);
        px.assign(static_cast<size_t>(width * height), v);
    }
    uint8_t* row(int y) { return px.data() + static_cast<size_t>(y) * static_cast<size_t>(w); }
    const uint8_t* row(int y) const { return px.data() + static_cast<size_t>(y) * static_cast<size_t>(w); }
    int get(int x, int y) const { return x < 0 || y < 0 || x >= w || y >= h ? 0 : row(y)[x]; }
};
using BitmapRef = std::shared_ptr<const Bitmap>;

void combine(Bitmap& to, const Bitmap& from, int64_t x, int64_t y, int op) {
    const int x0 = static_cast<int>(std::clamp<int64_t>(-x, 0, from.w)), x1 = static_cast<int>(std::clamp<int64_t>(to.w - x, 0, from.w));
    if (x0 >= x1) return;
    for (int j = 0; j < from.h; ++j) {
        if (y + j < 0 || y + j >= to.h) continue;
        const uint8_t* f = from.row(j);
        uint8_t* t = to.row(static_cast<int>(y + j)) + x;
        for (int i = x0; i < x1; ++i) {
            switch (op) {
            case 0: t[i] |= f[i]; break;
            case 1: t[i] &= f[i]; break;
            case 2: t[i] ^= f[i]; break;
            case 3: t[i] = t[i] == f[i]; break;
            default: t[i] = f[i]; break;
            }
        }
    }
}

/// Bytes, most significant first.
struct Reader {
    const uint8_t* p;
    size_t size, at = 0;
    uint32_t u8() {
        if (at >= size) throw Failed{"it ends early"};
        return p[at++];
    }
    uint32_t u16() { const uint32_t a = u8(); return a << 8 | u8(); }
    uint32_t u32() { const uint32_t a = u16(); return a << 16 | u16(); }
    int s8() { return static_cast<int8_t>(u8()); }
};

// ---- Numbers, arithmetic-coded (Annex A) -----------------------------------

struct Integers {   // one of the IAxx procedures
    Contexts cx = Contexts(512, 0);
    /// False for "out of band".
    bool read(Arithmetic& in, int& v) {
        uint32_t prev = 1;
        const auto bit = [&] {
            const uint32_t b = static_cast<uint32_t>(in.bit(cx[prev]));
            prev = prev < 256 ? prev << 1 | b : ((prev << 1 | b) & 511) | 256;
            return b;
        };
        const uint32_t sign = bit();
        static constexpr std::pair<int, uint32_t> kKinds[] = {{2, 0}, {4, 4}, {6, 20}, {8, 84}, {12, 340}, {32, 4436}};
        size_t kind = 0;
        while (kind < 5 && bit()) ++kind;
        uint32_t n = 0;
        for (int i = 0; i < kKinds[kind].first; ++i) n = n << 1 | bit();
        n += kKinds[kind].second;
        v = static_cast<int>(std::min<uint32_t>(n, 1u << 30));
        if (sign) {
            if (!v) return false;
            v = -v;
        }
        return true;
    }
    int must(Arithmetic& in) {
        int v = 0;
        if (!read(in, v)) throw Failed{"a number is missing"};
        return v;
    }
};

struct Ids {   // IAID
    int bits = 0;
    Contexts cx;
    explicit Ids(int n) : bits(n), cx(size_t{1} << n, 0) {}
    uint32_t read(Arithmetic& in) {
        uint32_t prev = 1;
        for (int i = 0; i < bits; ++i) prev = prev << 1 | static_cast<uint32_t>(in.bit(cx[prev]));
        return prev - (1u << bits);
    }
};

int bitsFor(uint32_t n) {   // to tell n things apart
    int bits = 0;
    while (bits < 31 && (1u << bits) < n) ++bits;
    return bits;
}

// ---- Generic regions (6.2) -------------------------------------------------

struct At {
    int x = 0, y = 0;
};

struct Generic {
    int kind = 0;
    bool typical = false;
    std::array<At, 4> at{};
    const Bitmap* skip = nullptr;
};

At readAt(Reader& r) {
    At a;
    a.x = r.s8();
    a.y = r.s8();
    return a;
}

void checkTime(const Arithmetic& in, Budget& budget) {
    if (in.dry()) throw Failed{"it ends early"};
    if (budget.spent()) throw Failed{"it takes too long"};
}

Bitmap genericRegion(Arithmetic& in, Contexts& cx, const Generic& g, int64_t width, int64_t height, Budget& budget) {
    Bitmap out(width, height);
    // The template's pixels, the lowest bit's first.
    std::vector<At> t;
    const auto& a = g.at;
    if (g.kind == 0)
        t = {{-1, 0}, {-2, 0}, {-3, 0}, {-4, 0}, a[0], {2, -1}, {1, -1}, {0, -1}, {-1, -1}, {-2, -1}, a[1], a[2], {1, -2}, {0, -2}, {-1, -2}, a[3]};
    else if (g.kind == 1)
        t = {{-1, 0}, {-2, 0}, {-3, 0}, a[0], {2, -1}, {1, -1}, {0, -1}, {-1, -1}, {-2, -1}, {2, -2}, {1, -2}, {0, -2}, {-1, -2}};
    else if (g.kind == 2)
        t = {{-1, 0}, {-2, 0}, a[0], {1, -1}, {0, -1}, {-1, -1}, {-2, -1}, {1, -2}, {0, -2}, {-1, -2}};
    else
        t = {{-1, 0}, {-2, 0}, {-3, 0}, {-4, 0}, a[0], {1, -1}, {0, -1}, {-1, -1}, {-2, -1}, {-3, -1}};
    for (const At& p : t) if (p.y > 0 || (p.y == 0 && p.x >= 0)) throw Failed{"a template that looks ahead"};
    // Going a pixel on, most of the context only shifts: a bit whose lower
    // neighbour is the pixel to its right takes that one's value.
    uint32_t moves = 0;
    std::vector<std::pair<int, At>> fresh;
    for (size_t i = 0; i < t.size(); ++i) {
        if (i && t[i - 1].y == t[i].y && t[i - 1].x == t[i].x + 1) moves |= 1u << i;
        else fresh.emplace_back(static_cast<int>(i), t[i]);
    }
    static constexpr uint32_t kTypical[] = {0x9B25, 0x0795, 0x00E5, 0x0195};
    int same = 0;
    for (int y = 0; y < out.h; ++y) {
        if (!(y & 15)) checkTime(in, budget);
        if (g.typical) {
            same ^= in.bit(cx[kTypical[g.kind]]);
            if (same) {
                if (y) std::copy_n(out.row(y - 1), out.w, out.row(y));
                continue;
            }
        }
        uint8_t* row = out.row(y);
        uint32_t c = 0;
        for (size_t i = 0; i < t.size(); ++i) c |= static_cast<uint32_t>(out.get(t[i].x - 1, y + t[i].y)) << i;   // as if at -1
        for (int x = 0; x < out.w; ++x) {
            c = c << 1 & moves;
            for (const auto& [i, p] : fresh) c |= static_cast<uint32_t>(out.get(x + p.x, y + p.y)) << i;
            if (g.skip && g.skip->get(x, y)) continue;
            row[x] = static_cast<uint8_t>(in.bit(cx[c]));
        }
    }
    return out;
}

Bitmap mmrRegion(const uint8_t* data, size_t size, int64_t width, int64_t height, size_t* used = nullptr) {
    Bitmap out(width, height);
    if (!out.w || !out.h) return out;
    FaxParams p;
    p.k = -1;
    p.columns = out.w;
    p.rows = out.h;
    p.blackIs1 = true;
    Bytes bits;
    faxDecode(data, size, p, static_cast<size_t>(kLargest), bits, used);
    const size_t stride = (static_cast<size_t>(out.w) + 7) / 8;
    for (int y = 0; y < out.h; ++y) {
        if ((static_cast<size_t>(y) + 1) * stride > bits.size()) break;
        const uint8_t* f = bits.data() + static_cast<size_t>(y) * stride;
        uint8_t* t = out.row(y);
        for (int x = 0; x < out.w; ++x) t[x] = f[x >> 3] >> (7 - (x & 7)) & 1;
    }
    return out;
}

// ---- Refinement (6.3) ------------------------------------------------------

Bitmap refine(Arithmetic& in, Contexts& cx, int kind, const std::array<At, 2>& at, bool typical, const Bitmap& ref, int64_t dx, int64_t dy,
              int64_t width, int64_t height, Budget& budget) {
    Bitmap out(width, height);
    if (at[0].y > 0 || (at[0].y == 0 && at[0].x >= 0)) throw Failed{"a template that looks ahead"};
    const auto old = [&](int64_t x, int64_t y) -> uint32_t {
        x -= dx;
        y -= dy;
        return x < 0 || y < 0 || x >= ref.w || y >= ref.h ? 0u : ref.row(static_cast<int>(y))[x];
    };
    const auto now = [&](int x, int y) { return static_cast<uint32_t>(out.get(x, y)); };
    int same = 0;
    for (int y = 0; y < out.h; ++y) {
        if (!(y & 15)) checkTime(in, budget);
        if (typical) same ^= in.bit(cx[kind ? 0x0080 : 0x0100]);
        uint8_t* row = out.row(y);
        for (int x = 0; x < out.w; ++x) {
            if (same) {
                const uint32_t v = old(x, y);
                bool all = true;
                for (int j = -1; j <= 1 && all; ++j) for (int i = -1; i <= 1; ++i) all = all && old(x + i, y + j) == v;
                if (all) {
                    row[x] = static_cast<uint8_t>(v);
                    continue;
                }
            }
            uint32_t c = now(x - 1, y) | now(x + 1, y - 1) << 1 | now(x, y - 1) << 2;
            if (kind)
                c |= now(x - 1, y - 1) << 3 | old(x + 1, y + 1) << 4 | old(x, y + 1) << 5 | old(x + 1, y) << 6 | old(x, y) << 7 | old(x - 1, y) << 8 |
                     old(x, y - 1) << 9;
            else
                c |= now(x + at[0].x, y + at[0].y) << 3 | old(x + 1, y + 1) << 4 | old(x, y + 1) << 5 | old(x - 1, y + 1) << 6 | old(x + 1, y) << 7 |
                     old(x, y) << 8 | old(x - 1, y) << 9 | old(x + 1, y - 1) << 10 | old(x, y - 1) << 11 | old(x + at[1].x, y + at[1].y) << 12;
            row[x] = static_cast<uint8_t>(in.bit(cx[c]));
        }
    }
    return out;
}

// ---- Text regions (6.4) ----------------------------------------------------

struct TextCoder {
    Integers dt, fs, ds, it, ri, rdw, rdh, rdx, rdy;
    Ids id;
    explicit TextCoder(int bits) : id(bits) {}
};

struct Text {
    int64_t width = 0, height = 0;
    uint32_t instances = 0;
    int logStrips = 0, corner = 1, op = 0, offset = 0;
    bool transposed = false, refines = false, ink = false;
    int refineKind = 0;
    std::array<At, 2> refineAt{};
};

/// A symbol as it was, refined into one that is `dw` and `dh` larger.
Bitmap refined(Arithmetic& in, Contexts& cx, const Text& t, const Bitmap& old, int dw, int dh, int dx, int dy, Budget& budget) {
    return refine(in, cx, t.refineKind, t.refineAt, false, old, int64_t{dw >> 1} + dx, int64_t{dh >> 1} + dy, int64_t{old.w} + dw, int64_t{old.h} + dh, budget);
}

struct ArithmeticText {   // the numbers of a text region, either way they are coded
    Arithmetic& in;
    TextCoder& c;
    Contexts& refineCx;
    int dt() { return c.dt.must(in); }
    int fs() { return c.fs.must(in); }
    bool ds(int& v) { return c.ds.read(in, v); }
    int it(int) { return c.it.must(in); }
    uint32_t id() { return c.id.read(in); }
    bool ri() { return c.ri.must(in) != 0; }
    Bitmap refined(const Text& t, const Bitmap& old, Budget& budget) {
        const int dw = c.rdw.must(in), dh = c.rdh.must(in), dx = c.rdx.must(in), dy = c.rdy.must(in);
        return pdf::read::refined(in, refineCx, t, old, dw, dh, dx, dy, budget);
    }
    void check(Budget& budget) { checkTime(in, budget); }
};

struct HuffmanText {
    HuffmanBits& in;
    Contexts& refineCx;
    const HuffmanTable &fsTable, &dsTable, &dtTable, &rdw, &rdh, &rdx, &rdy, &size;
    const HuffmanTable* ids = nullptr;   // or their numbers as they are, of `idBits`
    int idBits = 0;
    int dt() { return dtTable.must(in); }
    int fs() { return fsTable.must(in); }
    bool ds(int& v) { return dsTable.read(in, v); }
    int it(int bits) { return static_cast<int>(in.take(bits)); }
    uint32_t id() { return ids ? static_cast<uint32_t>(ids->must(in)) : in.take(idBits); }
    bool ri() { return in.bit() != 0; }
    Bitmap refined(const Text& t, const Bitmap& old, Budget& budget) {
        const int dw = rdw.must(in), dh = rdh.must(in), dx = rdx.must(in), dy = rdy.must(in);
        const size_t n = static_cast<size_t>(std::max(0, size.must(in)));
        in.align();
        Arithmetic coded(in.here(), std::min(n, in.left()));
        Bitmap out = pdf::read::refined(coded, refineCx, t, old, dw, dh, dx, dy, budget);
        in.skip(n);
        return out;
    }
    void check(Budget& budget) { if (budget.spent()) throw Failed{"it takes too long"}; }
};

template <class Coder> Bitmap textRegion(Coder&& c, const Text& t, const std::vector<BitmapRef>& symbols, Budget& budget) {
    Bitmap out(t.width, t.height, t.ink ? 1 : 0);
    const int strips = 1 << t.logStrips;
    int64_t strip = -int64_t{c.dt()} * strips, first = 0;
    for (uint32_t done = 0; done < t.instances;) {
        strip += int64_t{c.dt()} * strips;
        first += c.fs();
        int64_t s = first;
        c.check(budget);
        for (bool begins = true;; begins = false) {
            if (!begins) {
                int d = 0;
                if (!c.ds(d)) break;
                s += int64_t{d} + t.offset;
            }
            if (done >= t.instances) break;
            if (!(done & 255)) c.check(budget);
            const int64_t at = strip + (strips == 1 ? 0 : c.it(t.logStrips));
            const uint32_t id = c.id();
            if (id >= symbols.size() || !symbols[id]) throw Failed{"a symbol that is not there"};
            BitmapRef sym = symbols[id];
            if (t.refines && c.ri()) sym = std::make_shared<Bitmap>(c.refined(t, *sym, budget));
            const bool right = t.corner >= 2, bottom = t.corner == 0 || t.corner == 2;
            const int along = (t.transposed ? sym->h : sym->w) - 1;
            const bool before = t.transposed ? bottom : right;
            if (before) s += along;
            int64_t x = t.transposed ? at : s, y = t.transposed ? s : at;
            if (right) x -= sym->w - 1;
            if (bottom) y -= sym->h - 1;
            combine(out, *sym, x, y, t.op);
            if (!before) s += along;
            ++done;
            budget.take(static_cast<uint64_t>(sym->px.size()) / 64);
        }
    }
    return out;
}

// ---- Segments --------------------------------------------------------------

struct Segment {
    uint32_t number = 0;
    int type = 0;
    std::vector<uint32_t> refers;
    const uint8_t* data = nullptr;
    size_t size = 0;
};

struct Kept {   // what later segments refer to
    std::vector<BitmapRef> symbols;     // of a dictionary
    std::vector<BitmapRef> patterns;
    BitmapRef region;
    Contexts genericCx, refineCx;
    std::shared_ptr<const HuffmanTable> table;
};

struct Tables {   // a segment's choice of codes: standard ones, or the next that it refers to
    std::vector<const HuffmanTable*> own;
    size_t next = 0;
    const HuffmanTable& pick(uint32_t which, std::initializer_list<int> standard) {
        if (which < standard.size()) return standardTable(standard.begin()[which]);
        if (next >= own.size()) throw Failed{"a table that is not there"};
        return *own[next++];
    }
};

struct Region {
    int64_t w = 0, h = 0, x = 0, y = 0;
    int op = 0;
    explicit Region(Reader& r) {
        w = r.u32();
        h = r.u32();
        x = static_cast<int32_t>(r.u32());
        y = static_cast<int32_t>(r.u32());
        op = static_cast<int>(r.u8() & 7);
    }
};

class Decoder {
public:
    Decoder(int width, int height, Budget& budget, std::string& why) : page_(width, height), budget_(budget), why_(why) {}

    void run(const uint8_t* data, size_t size) {
        Reader r{data, size};
        while (r.at + 11 <= size && !budget_.spent()) {
            Segment s;
            try {
                s = header(r);
            } catch (const Failed&) {
                return;
            }
            try {
                read(s);
            } catch (const Failed& f) {
                why_ = f.why;
            }
        }
    }
    const Bitmap& page() const { return page_; }

private:
    static Segment header(Reader& r) {
        Segment s;
        s.number = r.u32();
        const uint32_t flags = r.u8();
        s.type = static_cast<int>(flags & 63);
        uint32_t n = r.u8();
        if (n >> 5 == 7) {
            n = (n & 31) << 24;
            n |= r.u8() << 16;
            n |= r.u16();
            const size_t kept = (static_cast<size_t>(n) + 8) / 8;
            if (kept > r.size - r.at) throw Failed{"it ends early"};
            r.at += kept;
        } else {
            n >>= 5;
        }
        if (n > r.size) throw Failed{"it ends early"};
        for (uint32_t i = 0; i < n; ++i) s.refers.push_back(s.number <= 256 ? r.u8() : s.number <= 65536 ? r.u16() : r.u32());
        if (flags & 64) r.u32();
        else r.u8();
        const uint32_t length = r.u32();
        s.data = r.p + r.at;
        s.size = std::min<size_t>(length, r.size - r.at);   // an unknown length is all there is
        r.at += s.size;
        return s;
    }

    void read(const Segment& s) {
        Reader r{s.data, s.size};
        switch (s.type) {
        case 0: symbolDictionary(s, r); break;
        case 4: case 6: case 7: text(s, r); break;
        case 16: patternDictionary(s, r); break;
        case 20: case 22: case 23: halftone(s, r); break;
        case 36: case 38: case 39: generic(s, r); break;
        case 40: case 42: case 43: refinement(s, r); break;
        case 48: {
            r.at = 16;
            const uint32_t flags = r.u8();
            if (flags & 4) std::fill(page_.px.begin(), page_.px.end(), uint8_t{1});
            break;
        }
        case 53: kept_[s.number].table = std::make_shared<HuffmanTable>(jbig2::readTable(s.data, s.size)); break;
        default: break;
        }
    }

    void place(const Segment& s, const Region& at, Bitmap&& b) {
        const bool later = s.type == 4 || s.type == 20 || s.type == 36 || s.type == 40;
        if (later) kept_[s.number].region = std::make_shared<Bitmap>(std::move(b));
        else combine(page_, b, at.x, at.y, at.op);
    }

    std::vector<BitmapRef> symbolsOf(const Segment& s) const {
        std::vector<BitmapRef> all;
        for (const uint32_t n : s.refers) {
            if (const auto it = kept_.find(n); it != kept_.end()) all.insert(all.end(), it->second.symbols.begin(), it->second.symbols.end());
            if (all.size() > size_t{1} << 22) throw Failed{"too many symbols"};
        }
        return all;
    }

    void generic(const Segment& s, Reader& r) {
        const Region at(r);
        const uint32_t flags = r.u8();
        Generic g;
        g.kind = static_cast<int>(flags >> 1 & 3);
        g.typical = flags & 8;
        if (flags & 1) return place(s, at, mmrRegion(r.p + r.at, r.size - r.at, at.w, at.h));
        for (int i = 0; i < (g.kind ? 1 : 4); ++i) g.at[static_cast<size_t>(i)] = readAt(r);
        Arithmetic in(r.p + r.at, r.size - r.at);
        Contexts cx(1 << 16, 0);
        place(s, at, genericRegion(in, cx, g, at.w, at.h, budget_));
    }

    void refinement(const Segment& s, Reader& r) {
        const Region at(r);
        const uint32_t flags = r.u8();
        std::array<At, 2> pixels{};
        if (!(flags & 1)) for (At& a : pixels) a = readAt(r);
        else pixels[0] = {-1, -1};
        const Bitmap* from = &page_;
        int64_t dx = -at.x, dy = -at.y;
        BitmapRef other;
        for (const uint32_t n : s.refers)
            if (const auto it = kept_.find(n); it != kept_.end() && it->second.region) other = it->second.region;
        if (other) {
            from = other.get();
            dx = dy = 0;
        }
        Arithmetic in(r.p + r.at, r.size - r.at);
        Contexts cx(1 << 13, 0);
        place(s, at, refine(in, cx, static_cast<int>(flags & 1), pixels, flags & 2, *from, dx, dy, at.w, at.h, budget_));
    }

    Tables tablesOf(const Segment& s) const {
        Tables t;
        for (const uint32_t n : s.refers)
            if (const auto it = kept_.find(n); it != kept_.end() && it->second.table) t.own.push_back(it->second.table.get());
        return t;
    }

    /// The codes of `n` symbols (7.4.3.1.7): their lengths, themselves coded.
    static HuffmanTable symbolCodes(HuffmanBits& in, size_t n) {
        const auto line = [](size_t what, uint32_t length) {
            HuffmanLine l;
            l.low = static_cast<int>(what);
            l.prefix = static_cast<uint8_t>(length);
            return l;
        };
        std::vector<HuffmanLine> runs, lines;
        for (size_t i = 0; i < 35; ++i) runs.push_back(line(i, in.take(4)));
        const HuffmanTable run(runs);
        uint32_t last = 0;
        while (lines.size() < n) {
            const int code = run.must(in);
            size_t times = 1;
            uint32_t length = 0;
            if (code < 32) length = last = static_cast<uint32_t>(code);
            else if (code == 32) {
                if (lines.empty()) throw Failed{"codes that are none"};
                times = in.take(2) + 3;
                length = last;
            } else {
                times = code == 33 ? in.take(3) + 3 : in.take(7) + 11;
                last = 0;
            }
            while (times-- && lines.size() < n) lines.push_back(line(lines.size(), length));
        }
        in.align();
        return HuffmanTable(lines);
    }

    Bitmap huffmanText(const Segment& s, const Reader& r, const Text& t, uint32_t which, const std::vector<BitmapRef>& symbols) {
        Tables tables = tablesOf(s);
        const HuffmanTable& fs = tables.pick(which & 3, {6, 7});
        const HuffmanTable& ds = tables.pick(which >> 2 & 3, {8, 9, 10});
        const HuffmanTable& dt = tables.pick(which >> 4 & 3, {11, 12, 13});
        const HuffmanTable& rdw = tables.pick(which >> 6 & 3, {14, 15});
        const HuffmanTable& rdh = tables.pick(which >> 8 & 3, {14, 15});
        const HuffmanTable& rdx = tables.pick(which >> 10 & 3, {14, 15});
        const HuffmanTable& rdy = tables.pick(which >> 12 & 3, {14, 15});
        const HuffmanTable& size = tables.pick(which >> 14 & 1, {1});
        HuffmanBits in(r.p + r.at, r.size - r.at);
        const HuffmanTable ids = symbolCodes(in, symbols.size());
        Contexts cx(1 << 13, 0);
        return textRegion(HuffmanText{in, cx, fs, ds, dt, rdw, rdh, rdx, rdy, size, &ids, 0}, t, symbols, budget_);
    }

    void text(const Segment& s, Reader& r) {
        const Region at(r);
        const uint32_t flags = r.u16(), tables = flags & 1 ? r.u16() : 0;
        Text t;
        t.width = at.w;
        t.height = at.h;
        t.refines = flags & 2;
        t.logStrips = static_cast<int>(flags >> 2 & 3);
        t.corner = static_cast<int>(flags >> 4 & 3);
        t.transposed = flags & 64;
        t.op = static_cast<int>(flags >> 7 & 3);
        t.ink = flags & 512;
        t.offset = static_cast<int>(flags >> 10 & 31);
        if (t.offset > 15) t.offset -= 32;
        t.refineKind = static_cast<int>(flags >> 15 & 1);
        t.refineAt[0] = {-1, -1};
        if (t.refines && !t.refineKind) for (At& a : t.refineAt) a = readAt(r);
        t.instances = r.u32();
        const std::vector<BitmapRef> symbols = symbolsOf(s);
        if (flags & 1) return place(s, at, huffmanText(s, r, t, tables, symbols));
        Arithmetic in(r.p + r.at, r.size - r.at);
        TextCoder coder(bitsFor(static_cast<uint32_t>(symbols.size())));
        Contexts cx(1 << 13, 0);
        place(s, at, textRegion(ArithmeticText{in, coder, cx}, t, symbols, budget_));
    }

    /// Symbols until there are `end` (6.5): those of one height are a single
    /// picture, side by side, unless they are made of others.
    void huffmanSymbols(HuffmanBits& in, const Segment& s, uint32_t flags, Text& t, std::vector<BitmapRef>& symbols, size_t end, Contexts& refineCx) {
        const bool aggregate = flags & 2;
        Tables tables = tablesOf(s);
        const HuffmanTable& dh = tables.pick(flags >> 2 & 3, {4, 5});
        const HuffmanTable& dw = tables.pick(flags >> 4 & 3, {2, 3});
        const HuffmanTable& bytes = tables.pick(flags >> 6 & 1, {1});
        const HuffmanTable& count = tables.pick(flags >> 7 & 1, {1});
        const HuffmanTable &moved = standardTable(15), &plain = standardTable(1);
        HuffmanText coder{in, refineCx, standardTable(6), standardTable(8), standardTable(11), moved, moved, moved, moved, plain, nullptr,
                          std::max(1, bitsFor(static_cast<uint32_t>(end)))};
        int64_t height = 0;
        while (symbols.size() < end) {
            height += dh.must(in);
            int64_t width = 0, total = 0;
            std::vector<int64_t> widths;
            for (int d = 0; dw.read(in, d);) {
                coder.check(budget_);
                if (symbols.size() + widths.size() >= end) throw Failed{"more symbols than it says"};
                width += d;
                if (width < 0 || height < 0 || total + width > kLargest) throw Failed{"a bitmap too large"};
                if (!aggregate) {
                    widths.push_back(width);
                    total += width;
                    continue;
                }
                Bitmap b;
                if (const int n = count.must(in); n == 1) {
                    const uint32_t id = coder.id();
                    if (id >= symbols.size()) throw Failed{"a symbol that is not there"};
                    const int dx = moved.must(in), dy = moved.must(in);
                    const size_t size = static_cast<size_t>(std::max(0, plain.must(in)));
                    in.align();
                    Arithmetic coded(in.here(), std::min(size, in.left()));
                    b = refine(coded, refineCx, t.refineKind, t.refineAt, false, *symbols[id], dx, dy, width, height, budget_);
                    in.skip(size);
                } else {
                    t.width = width;
                    t.height = height;
                    t.instances = static_cast<uint32_t>(std::max(0, n));
                    b = textRegion(coder, t, symbols, budget_);
                }
                budget_.take(b.px.size());
                symbols.push_back(std::make_shared<Bitmap>(std::move(b)));
            }
            coder.check(budget_);
            if (aggregate) continue;
            const size_t size = static_cast<size_t>(std::max(0, bytes.must(in)));
            in.align();
            Bitmap all;
            if (size) {
                all = mmrRegion(in.here(), std::min(size, in.left()), total, height);
                in.skip(size);
            } else {   // as it is
                all = Bitmap(total, height);
                for (int y = 0; y < all.h; ++y) {
                    uint8_t* row = all.row(y);
                    for (int x = 0; x < all.w; ++x) row[x] = static_cast<uint8_t>(in.bit());
                    in.align();
                }
            }
            budget_.take(all.px.size());
            int64_t from = 0;
            for (const int64_t w : widths) {
                auto one = std::make_shared<Bitmap>(w, height);
                combine(*one, all, -from, 0, 4);
                symbols.push_back(std::move(one));
                from += w;
            }
        }
    }

    /// Keeps the symbols that later segments may use: runs of them, let out and not by turns.
    template <class F> void letOut(Kept& kept, const std::vector<BitmapRef>& symbols, uint32_t exported, F&& run) {
        bool out = false;
        for (size_t i = 0, idle = 0; i < symbols.size();) {
            const int n = run();
            if (n < 0 || static_cast<size_t>(n) > symbols.size() - i || (idle = n ? 0 : idle + 1) > 4) throw Failed{"it exports what is not there"};
            if (out) kept.symbols.insert(kept.symbols.end(), symbols.begin() + static_cast<std::ptrdiff_t>(i), symbols.begin() + static_cast<std::ptrdiff_t>(i) + n);
            i += static_cast<size_t>(n);
            out = !out;
        }
        if (kept.symbols.size() > exported) kept.symbols.resize(exported);
    }

    void symbolDictionary(const Segment& s, Reader& r) {
        const uint32_t flags = r.u16();
        const bool huffman = flags & 1, aggregate = flags & 2;
        Generic g;
        g.kind = static_cast<int>(flags >> 10 & 3);
        for (int i = 0; !huffman && i < (g.kind ? 1 : 4); ++i) g.at[static_cast<size_t>(i)] = readAt(r);
        Text t;
        t.refines = true;
        t.refineKind = static_cast<int>(flags >> 12 & 1);
        t.refineAt[0] = {-1, -1};
        if (aggregate && !t.refineKind) for (At& a : t.refineAt) a = readAt(r);
        const uint32_t exported = r.u32(), made = r.u32();
        std::vector<BitmapRef> symbols = symbolsOf(s);
        const size_t given = symbols.size();
        if (made > 1u << 20 || given > 1u << 22) throw Failed{"too many symbols"};
        Kept& kept = kept_[s.number];
        Contexts genericCx(1 << 16, 0), refineCx(1 << 13, 0);
        if (flags & 256 && !s.refers.empty()) {
            if (const auto it = kept_.find(s.refers.back()); it != kept_.end() && !it->second.genericCx.empty()) {
                genericCx = it->second.genericCx;
                refineCx = it->second.refineCx;
            }
        }
        if (huffman) {
            HuffmanBits in(r.p + r.at, r.size - r.at);
            huffmanSymbols(in, s, flags, t, symbols, given + made, refineCx);
            letOut(kept, symbols, exported, [&] { return standardTable(1).must(in); });
            if (flags & 512) {
                kept.genericCx = std::move(genericCx);
                kept.refineCx = std::move(refineCx);
            }
            return;
        }
        Arithmetic in(r.p + r.at, r.size - r.at);
        Integers dh, dw, ex, ai;
        TextCoder coder(bitsFor(static_cast<uint32_t>(given) + made));
        int64_t height = 0;
        while (symbols.size() < given + made) {
            height += dh.must(in);
            int64_t width = 0;
            for (;;) {
                int d = 0;
                if (!dw.read(in, d)) break;
                if (symbols.size() >= given + made) throw Failed{"more symbols than it says"};
                width += d;
                checkTime(in, budget_);
                Bitmap b;
                if (!aggregate) {
                    b = genericRegion(in, genericCx, g, width, height, budget_);
                } else if (const int n = ai.must(in); n == 1) {
                    const uint32_t id = coder.id.read(in);
                    const int dx = coder.rdx.must(in), dy = coder.rdy.must(in);
                    if (id >= symbols.size()) throw Failed{"a symbol that is not there"};
                    b = refine(in, refineCx, t.refineKind, t.refineAt, false, *symbols[id], dx, dy, width, height, budget_);
                } else {
                    t.width = width;
                    t.height = height;
                    t.instances = static_cast<uint32_t>(std::max(0, n));
                    b = textRegion(ArithmeticText{in, coder, refineCx}, t, symbols, budget_);
                }
                budget_.take(b.px.size());
                symbols.push_back(std::make_shared<Bitmap>(std::move(b)));
            }
            checkTime(in, budget_);
        }
        letOut(kept, symbols, exported, [&] { return ex.must(in); });
        if (flags & 512) {
            kept.genericCx = std::move(genericCx);
            kept.refineCx = std::move(refineCx);
        }
    }

    void patternDictionary(const Segment& s, Reader& r) {
        const uint32_t flags = r.u8();
        const int w = static_cast<int>(r.u8()), h = static_cast<int>(r.u8());
        const int64_t n = int64_t{r.u32()} + 1;
        if (!w || !h || n > 1 << 20) throw Failed{"patterns of no size"};
        Generic g;
        g.kind = static_cast<int>(flags >> 1 & 3);
        g.at = {{{-w, 0}, {-3, -1}, {2, -2}, {-2, -2}}};
        Bitmap all;
        if (flags & 1) all = mmrRegion(r.p + r.at, r.size - r.at, n * w, h);
        else {
            Arithmetic in(r.p + r.at, r.size - r.at);
            Contexts cx(1 << 16, 0);
            all = genericRegion(in, cx, g, n * w, h, budget_);
        }
        Kept& kept = kept_[s.number];
        for (int64_t i = 0; i < n; ++i) {
            auto b = std::make_shared<Bitmap>(w, h);
            combine(*b, all, -i * w, 0, 4);
            kept.patterns.push_back(std::move(b));
        }
    }

    void halftone(const Segment& s, Reader& r) {
        const Region at(r);
        const uint32_t flags = r.u8();
        const int64_t gw = r.u32(), gh = r.u32();
        const int64_t gx = static_cast<int32_t>(r.u32()), gy = static_cast<int32_t>(r.u32());
        const int64_t rx = r.u16(), ry = r.u16();
        const std::vector<BitmapRef>* patterns = nullptr;
        for (const uint32_t n : s.refers)
            if (const auto it = kept_.find(n); it != kept_.end() && !it->second.patterns.empty()) patterns = &it->second.patterns;
        if (!patterns) throw Failed{"a halftone without its patterns"};
        if (gh && gw > (int64_t{1} << 24) / gh) throw Failed{"a halftone too large"};
        const int pw = patterns->front()->w, ph = patterns->front()->h;
        Bitmap out(at.w, at.h, flags >> 7 & 1);
        Bitmap level(gw, gh), skip;
        const auto place = [&](int64_t m, int64_t n) { return std::pair{(gx + m * ry + n * rx) >> 8, (gy + m * rx - n * ry) >> 8}; };
        Generic g;
        g.kind = static_cast<int>(flags >> 1 & 3);
        g.at = {{{g.kind <= 1 ? 3 : 2, -1}, {-3, -1}, {2, -2}, {-2, -2}}};
        if (flags & 8) {
            skip = Bitmap(gw, gh);
            for (int m = 0; m < skip.h; ++m)
                for (int n = 0; n < skip.w; ++n) {
                    const auto [x, y] = place(m, n);
                    skip.row(m)[n] = x + pw <= 0 || x >= out.w || y + ph <= 0 || y >= out.h;
                }
            g.skip = &skip;
        }
        const int planes = bitsFor(static_cast<uint32_t>(patterns->size()));
        std::vector<uint32_t> value(level.px.size(), 0);
        Bitmap before;
        size_t from = r.at;
        Arithmetic in(r.p + r.at, r.size - r.at);
        Contexts cx(1 << 16, 0);
        for (int p = planes; p--;) {
            Bitmap b;
            if (flags & 1) {
                size_t used = 0;
                b = mmrRegion(r.p + from, r.size - from, gw, gh, &used);
                from += used;
            } else {
                b = genericRegion(in, cx, g, gw, gh, budget_);
            }
            if (!before.px.empty()) for (size_t i = 0; i < b.px.size(); ++i) b.px[i] ^= before.px[i];
            for (size_t i = 0; i < b.px.size(); ++i) value[i] |= static_cast<uint32_t>(b.px[i]) << p;
            before = std::move(b);
        }
        const int op = static_cast<int>(flags >> 4 & 7);
        for (int m = 0; m < level.h; ++m) {
            for (int n = 0; n < level.w; ++n) {
                if (!(n & 1023) && budget_.spent()) throw Failed{"it takes too long"};
                const auto [x, y] = place(m, n);
                const size_t v = value[static_cast<size_t>(m) * static_cast<size_t>(level.w) + static_cast<size_t>(n)];
                combine(out, *(*patterns)[std::min(v, patterns->size() - 1)], x, y, op);
            }
        }
        this->place(s, at, std::move(out));
    }

    Bitmap page_;
    std::map<uint32_t, Kept> kept_;
    Budget& budget_;
    std::string& why_;
};

} // namespace

bool jbig2Decode(const uint8_t* data, size_t size, const Bytes& globals, int width, int height, Budget& budget, Bytes& out,
                 std::string& why) {
    out.clear();
    try {
        Decoder d(width, height, budget, why);
        if (!globals.empty()) d.run(globals.data(), globals.size());
        d.run(data, size);
        const Bitmap& page = d.page();
        const size_t stride = (static_cast<size_t>(page.w) + 7) / 8;
        out.assign(stride * static_cast<size_t>(page.h), 0);
        for (int y = 0; y < page.h; ++y) {
            const uint8_t* f = page.row(y);
            uint8_t* t = out.data() + static_cast<size_t>(y) * stride;
            for (int x = 0; x < page.w; ++x) t[x >> 3] |= static_cast<uint8_t>(f[x] << (7 - (x & 7)));
        }
        return true;
    } catch (const Failed& f) {
        why = f.why;
        return false;
    }
}

} // namespace bro::pdf::read
