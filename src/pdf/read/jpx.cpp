// JPEG 2000: the boxes of its files, the codestream's markers (Annex A), the
// packets of a tile (Annex B) and the tile put together from them.

#include "pdf/read/jpx.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace bro::pdf::read {

namespace jpx {

namespace {

constexpr int kMostComponents = 32;
constexpr int64_t kMostPixels = int64_t{1} << 27;
constexpr size_t kMostBlocks = size_t{1} << 22;   // of a tile

struct Reader {
    const uint8_t* p;
    size_t size, at = 0;
    size_t left() const { return size - at; }
    uint32_t u8() {
        if (at >= size) throw Failed{"it ends early"};
        return p[at++];
    }
    uint32_t u16() { const uint32_t a = u8(); return a << 8 | u8(); }
    uint32_t u32() { const uint32_t a = u16(); return a << 16 | u16(); }
    Reader part(size_t n) {
        if (n > left()) throw Failed{"it ends early"};
        Reader r{p + at, n};
        at += n;
        return r;
    }
};

int64_t up(int64_t a, int64_t b) { return (a + b - 1) / b; }          // a >= 0
int64_t upBits(int64_t a, int bits) { return (a + (int64_t{1} << bits) - 1) >> bits; }

// ---- What the markers say ----------------------------------------------------

struct Coding {
    int levels = 0, blockW = 6, blockH = 6, style = 0;
    bool reversible = false, own = false;                  // own: by a marker for this component alone
    std::array<uint8_t, 33> precincts{};                   // their sizes' bits: across, and down << 4
};
struct Quantizing {
    int kind = 0, guard = 0, count = 0;
    bool own = false;
    std::array<uint16_t, 97> steps{};
};
struct Order {
    uint32_t firstResolution = 0, firstComponent = 0, layers = 0, resolutions = 33, components = 16384;
    int kind = 0;
};
struct Settings {
    std::vector<Coding> coding;
    std::vector<Quantizing> quantizing;
    std::vector<int> shift;                                // regions of interest
    std::vector<Order> orders;
    bool startMarks = false, endMarks = false, mix = false;
    int order = 0;
    uint32_t layers = 1;
};
struct Component {
    int depth = 8, dx = 1, dy = 1;
    bool isSigned = false;
    int x0 = 0, y0 = 0, w = 0, h = 0;
    std::vector<uint16_t> px;                              // from 0 to 2^depth - 1
};
struct Tile {
    Settings settings;
    Bytes data, headers;                                   // headers: of its packets, where they are apart
    bool apart = false;
};

// ---- A tile's parts ------------------------------------------------------------

struct Bits {   // of a packet's header
    Reader& in;
    int byte = 0, left = 0;
    int bit() {
        if (!left) {
            left = byte == 0xFF ? 7 : 8;
            byte = static_cast<int>(in.u8());
        }
        return byte >> --left & 1;
    }
    uint32_t take(int n) {
        uint32_t v = 0;
        while (n--) v = v << 1 | static_cast<uint32_t>(bit());
        return v;
    }
    void end() {
        if (byte == 0xFF) in.u8();
        left = byte = 0;
    }
};

class TagTree {
public:
    TagTree(int w, int h) {
        for (;;) {
            levels_.push_back({w, nodes_.size()});
            nodes_.resize(nodes_.size() + static_cast<size_t>(w) * static_cast<size_t>(h));
            if (w <= 1 && h <= 1) break;
            w = (w + 1) / 2;
            h = (h + 1) / 2;
        }
    }
    /// Whether the value there is less than `limit`.
    bool below(Bits& in, int x, int y, int limit) {
        int low = 0;
        for (size_t k = levels_.size(); k--;) {
            Node& n = nodes_[levels_[k].at + static_cast<size_t>(y >> k) * static_cast<size_t>(levels_[k].w) + static_cast<size_t>(x >> k)];
            n.low = std::max(n.low, low);
            while (n.low < limit && !n.known) {
                if (in.bit()) n.known = true;
                else ++n.low;
            }
            low = n.low;
            if (!k) return n.known && n.low < limit;
        }
        return false;
    }

private:
    struct Level {
        int w;
        size_t at;
    };
    struct Node {
        int low = 0;
        bool known = false;   // `low` is the value
    };
    std::vector<Level> levels_;
    std::vector<Node> nodes_;
};

struct CodeBlock {
    int x0 = 0, y0 = 0, w = 0, h = 0;   // from its band's corner
    int empty = -1;                     // bit planes above its first; -1 until it is in a packet
    int lengthBits = 3, passes = 0;
    std::vector<Segment> segments;
};
struct Band {
    int orient = 0, planes = 0;
    int64_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    int left = 0, top = 0;              // in the tile's array
    float step = 1;
};
struct Part {                           // of a precinct, in one band
    const Band* band = nullptr;
    int across = 0, down = 0;
    TagTree seen{0, 0}, empty{0, 0};
    std::vector<CodeBlock> blocks;
};
struct Precinct {
    uint32_t component = 0, resolution = 0, index = 0, layer = 0;
    int64_t x = 0, y = 0;               // where it is in the order of places
    std::vector<Part> parts;
};
struct Resolution {
    int64_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    std::vector<Band> bands;
};
struct Plane {                          // a component of the tile
    int64_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    std::vector<Resolution> resolutions;
    std::vector<float> real;
    std::vector<int32_t> whole;
    int w() const { return static_cast<int>(x1 - x0); }
    int h() const { return static_cast<int>(y1 - y0); }
};

class Decoder {
public:
    Decoder(Reader in, Budget& budget, std::string& why) : in_(in), budget_(budget), why_(why) {}
    std::vector<Component> components;
    int64_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;

    void run() {
        if (in_.u16() != 0xFF4F) throw Failed{"it does not begin as one"};
        std::map<uint32_t, Tile> tiles;
        try {
            read(tiles);
        } catch (const Failed& f) {
            if (tiles.empty()) throw;
            why_ = f.why;
        }
        for (auto& [n, t] : tiles) {
            time();
            try {
                decode(n, t);
            } catch (const Failed& f) {
                why_ = f.why;
            }
            t = {};
        }
    }

private:
    void time() { if (budget_.spent()) throw Failed{"it takes too long, or too much memory"}; }

    // ---- Markers ----

    void size(Reader r) {
        r.u16();
        x1 = r.u32();
        y1 = r.u32();
        x0 = r.u32();
        y0 = r.u32();
        tileW_ = r.u32();
        tileH_ = r.u32();
        tileX_ = r.u32();
        tileY_ = r.u32();
        const uint32_t n = r.u16();
        if (x1 > INT32_MAX || y1 > INT32_MAX || x0 >= x1 || y0 >= y1 || !tileW_ || !tileH_ || tileX_ > x0 || tileY_ > y0 || tileX_ + tileW_ <= x0 || tileY_ + tileH_ <= y0 ||
            !n || n > kMostComponents || (x1 - x0) > kMostPixels / (y1 - y0))
            throw Failed{"its size is not one"};
        across_ = up(x1 - tileX_, tileW_);
        down_ = up(y1 - tileY_, tileH_);
        components.resize(n);
        for (Component& c : components) {
            const uint32_t depth = r.u8();
            c.isSigned = depth & 128;
            c.depth = static_cast<int>(depth & 127) + 1;
            c.dx = static_cast<int>(r.u8());
            c.dy = static_cast<int>(r.u8());
            if (!c.dx || !c.dy) throw Failed{"its size is not one"};
            if (c.depth > 16) throw Failed{"it has more than 16 bits a sample"};
            c.x0 = static_cast<int>(up(x0, c.dx));
            c.y0 = static_cast<int>(up(y0, c.dy));
            c.w = static_cast<int>(up(x1, c.dx)) - c.x0;
            c.h = static_cast<int>(up(y1, c.dy)) - c.y0;
            const size_t count = static_cast<size_t>(std::max(c.w, 0)) * static_cast<size_t>(std::max(c.h, 0));
            budget_.take(count * 2);
            time();
            c.px.assign(count, 0);
        }
        main_.coding.resize(n);
        main_.quantizing.resize(n);
        main_.shift.assign(n, 0);
    }

    static Coding coding(Reader& r, bool sized) {
        Coding c;
        c.levels = static_cast<int>(r.u8());
        c.blockW = static_cast<int>(r.u8() & 15) + 2;
        c.blockH = static_cast<int>(r.u8() & 15) + 2;
        c.style = static_cast<int>(r.u8());
        c.reversible = r.u8() == 1;
        if (c.levels > 32 || c.blockW > 10 || c.blockH > 10 || c.blockW + c.blockH > 12) throw Failed{"its coding is not one"};
        c.precincts.fill(0xFF);
        if (sized) for (int i = 0; i <= c.levels; ++i) c.precincts[static_cast<size_t>(i)] = static_cast<uint8_t>(r.u8());
        return c;
    }
    static Quantizing quantizing(Reader& r) {
        Quantizing q;
        const uint32_t how = r.u8();
        q.kind = static_cast<int>(how & 31);
        q.guard = static_cast<int>(how >> 5);
        if (q.kind > 2) throw Failed{"its quantization is not one"};
        const size_t each = q.kind ? 2 : 1;
        while (r.left() >= each && q.count < 97) q.steps[static_cast<size_t>(q.count++)] = static_cast<uint16_t>(q.kind ? r.u16() : r.u8() >> 3 << 11);
        return q;
    }
    /// The component a marker is for.
    size_t componentOf(Reader& r) const {
        const uint32_t c = r.u8();   // there are never more than 256 here
        if (c >= components.size()) throw Failed{"it speaks of a component that is not there"};
        return c;
    }

    void marker(uint32_t what, Reader r, Settings& s) {
        switch (what) {
        case 0xFF52: {   // COD
            const uint32_t flags = r.u8();
            s.startMarks = flags & 2;
            s.endMarks = flags & 4;
            s.order = static_cast<int>(r.u8());
            s.layers = r.u16();
            s.mix = r.u8() == 1;
            const Coding c = coding(r, flags & 1);
            for (Coding& to : s.coding) if (!to.own) to = c;
            break;
        }
        case 0xFF53: {   // COC
            Coding& to = s.coding[componentOf(r)];
            const uint32_t flags = r.u8();
            to = coding(r, flags & 1);
            to.own = true;
            break;
        }
        case 0xFF5C: {   // QCD
            const Quantizing q = quantizing(r);
            for (Quantizing& to : s.quantizing) if (!to.own) to = q;
            break;
        }
        case 0xFF5D: {   // QCC
            Quantizing& to = s.quantizing[componentOf(r)];
            to = quantizing(r);
            to.own = true;
            break;
        }
        case 0xFF5E: {   // RGN
            const size_t c = componentOf(r);
            r.u8();
            s.shift[c] = static_cast<int>(r.u8());
            break;
        }
        case 0xFF5F:     // POC
            while (r.left() >= 7) {
                Order o;
                o.firstResolution = r.u8();
                o.firstComponent = r.u8();
                o.layers = r.u16();
                o.resolutions = r.u8();
                o.components = r.u8();
                if (!o.components) o.components = 256;
                o.kind = static_cast<int>(r.u8());
                s.orders.push_back(o);
            }
            break;
        default: break;
        }
    }

    void read(std::map<uint32_t, Tile>& tiles) {
        std::map<uint32_t, Bytes> packed;   // PPM
        std::optional<Reader> packedAll;
        Bytes joined;
        for (;;) {
            const size_t start = in_.at;
            const uint32_t what = in_.u16();
            if (what == 0xFFD9) return;
            if (what < 0xFF00) throw Failed{"a marker is missing"};
            const uint32_t length = in_.u16();
            if (length < 2) throw Failed{"a marker is broken"};
            Reader r = in_.part(length - 2);
            if (what == 0xFF51) {
                if (!components.empty()) throw Failed{"it has two sizes"};
                size(r);
                continue;
            }
            if (components.empty()) throw Failed{"it does not say its size"};
            if (what == 0xFF60) {
                const uint32_t n = r.u8();
                packed[n].assign(r.p + r.at, r.p + r.size);
                continue;
            }
            if (what != 0xFF90) {
                marker(what, r, main_);
                continue;
            }
            // A part of a tile.
            if (!packed.empty() && !packedAll) {
                for (const auto& [n, b] : packed) joined.insert(joined.end(), b.begin(), b.end());
                packedAll = Reader{joined.data(), joined.size()};
            }
            const uint32_t number = r.u16(), size = r.u32();
            if (number >= across_ * down_) throw Failed{"it has a tile that is not there"};
            const size_t end = size && size <= in_.size - start ? start + size : in_.size;
            const auto [it, fresh] = tiles.try_emplace(number);
            Tile& t = it->second;
            if (fresh) {
                t.settings = main_;
                for (Coding& c : t.settings.coding) c.own = false;
                for (Quantizing& q : t.settings.quantizing) q.own = false;
            }
            bool ordered = false;
            std::map<uint32_t, Bytes> apart;   // PPT
            for (;;) {
                const uint32_t m = in_.u16();
                if (m == 0xFF93) break;
                const uint32_t n = in_.u16();
                if (n < 2) throw Failed{"a marker is broken"};
                Reader part = in_.part(n - 2);
                if (m == 0xFF61) {
                    const uint32_t k = part.u8();
                    apart[k].assign(part.p + part.at, part.p + part.size);
                    continue;
                }
                if (m == 0xFF5F && fresh && !ordered) {
                    t.settings.orders.clear();
                    ordered = true;
                }
                marker(m, part, t.settings);
            }
            if (packedAll) {
                Reader one = packedAll->part(packedAll->u32());
                t.headers.insert(t.headers.end(), one.p, one.p + one.size);
                t.apart = true;
            }
            for (const auto& [k, b] : apart) {
                t.headers.insert(t.headers.end(), b.begin(), b.end());
                t.apart = true;
            }
            if (in_.at < end) t.data.insert(t.data.end(), in_.p + in_.at, in_.p + end);
            in_.at = std::max(in_.at, end);
            if (in_.left() < 2) return;
        }
    }

    // ---- The layout of a tile ----

    void layOut(uint32_t number, const Settings& s, std::vector<Plane>& planes, std::vector<Precinct>& precincts) {
        const int64_t p = number % across_, q = number / across_;
        const int64_t tx0 = std::max(tileX_ + p * tileW_, x0), ty0 = std::max(tileY_ + q * tileH_, y0);
        const int64_t tx1 = std::min(tileX_ + (p + 1) * tileW_, x1), ty1 = std::min(tileY_ + (q + 1) * tileH_, y1);
        size_t blocks = 0;
        planes.resize(components.size());
        for (size_t c = 0; c < planes.size(); ++c) {
            const Component& comp = components[c];
            const Coding& code = s.coding[c];
            const Quantizing& quant = s.quantizing[c];
            Plane& plane = planes[c];
            plane.x0 = up(tx0, comp.dx);
            plane.y0 = up(ty0, comp.dy);
            plane.x1 = up(tx1, comp.dx);
            plane.y1 = up(ty1, comp.dy);
            const size_t area = static_cast<size_t>(plane.w()) * static_cast<size_t>(plane.h());
            budget_.take(area * 4);
            time();
            if (code.reversible) plane.whole.assign(area, 0);
            else plane.real.assign(area, 0);
            plane.resolutions.resize(static_cast<size_t>(code.levels) + 1);
            for (int r = 0; r <= code.levels; ++r) {
                Resolution& res = plane.resolutions[static_cast<size_t>(r)];
                const int down = code.levels - r;
                res.x0 = upBits(plane.x0, down);
                res.y0 = upBits(plane.y0, down);
                res.x1 = upBits(plane.x1, down);
                res.y1 = upBits(plane.y1, down);
                const int level = r ? down + 1 : down;
                for (int orient = r ? 1 : 0; orient <= (r ? 3 : 0); ++orient) {
                    Band b;
                    b.orient = orient;
                    const int64_t half = level ? int64_t{1} << (level - 1) : 0;
                    const int64_t ox = orient & 1 ? half : 0, oy = orient & 2 ? half : 0;
                    const auto edge = [&](int64_t v, int64_t o) { return v <= o ? int64_t{0} : upBits(v - o, level); };
                    b.x0 = edge(plane.x0, ox);
                    b.x1 = edge(plane.x1, ox);
                    b.y0 = edge(plane.y0, oy);
                    b.y1 = edge(plane.y1, oy);
                    if (r) {
                        const Resolution& low = plane.resolutions[static_cast<size_t>(r) - 1];
                        if (orient & 1) b.left = static_cast<int>(low.x1 - low.x0);
                        if (orient & 2) b.top = static_cast<int>(low.y1 - low.y0);
                    }
                    const int index = r ? 3 * (r - 1) + orient : 0;
                    if (quant.count < 1 || (quant.kind != 1 && index >= quant.count)) throw Failed{"its quantization leaves out a band"};
                    const int given = quant.steps[quant.kind == 1 ? 0 : static_cast<size_t>(index)];
                    const int exponent = (given >> 11) - (quant.kind == 1 && r ? r - 1 : 0), gain = orient == 3 ? 2 : orient ? 1 : 0;
                    b.planes = quant.guard + exponent - 1;
                    if (!code.reversible) b.step = std::ldexp(1 + static_cast<float>(given & 2047) / 2048, comp.depth + gain - exponent);
                    res.bands.push_back(b);
                }
            }
            for (int r = 0; r <= code.levels; ++r) {
                const Resolution& res = plane.resolutions[static_cast<size_t>(r)];
                if (res.x1 <= res.x0 || res.y1 <= res.y0) continue;
                const int size = code.precincts[static_cast<size_t>(r)], pw = size & 15, ph = size >> 4, down = code.levels - r;
                if (r && (!pw || !ph)) throw Failed{"its precincts are not any"};
                const int64_t px0 = res.x0 >> pw, px1 = upBits(res.x1, pw), py0 = res.y0 >> ph, py1 = upBits(res.y1, ph);
                if ((px1 - px0) * (py1 - py0) + static_cast<int64_t>(precincts.size()) > int64_t{1} << 20) throw Failed{"it has too many precincts"};
                budget_.take(static_cast<uint64_t>((px1 - px0) * (py1 - py0)) * 256);
                time();
                const int bw = r ? pw - 1 : pw, bh = r ? ph - 1 : ph;                     // of a precinct in a band
                const int cw = std::min(code.blockW, bw), ch = std::min(code.blockH, bh);  // of a code block
                for (int64_t y = py0; y < py1; ++y)
                    for (int64_t x = px0; x < px1; ++x) {
                        Precinct one;
                        one.component = static_cast<uint32_t>(c);
                        one.resolution = static_cast<uint32_t>(r);
                        one.index = static_cast<uint32_t>((y - py0) * (px1 - px0) + x - px0);
                        one.x = std::max(tx0, ((x << pw) << down) * comp.dx);
                        one.y = std::max(ty0, ((y << ph) << down) * comp.dy);
                        for (const Band& b : res.bands) {
                            const int64_t left = std::max(b.x0, x << bw), right = std::min(b.x1, (x + 1) << bw);
                            const int64_t top = std::max(b.y0, y << bh), bottom = std::min(b.y1, (y + 1) << bh);
                            if (left >= right || top >= bottom) continue;
                            Part part;
                            part.band = &b;
                            const int64_t bx = left >> cw, by = top >> ch;
                            part.across = static_cast<int>(upBits(right, cw) - bx);
                            part.down = static_cast<int>(upBits(bottom, ch) - by);
                            blocks += static_cast<size_t>(part.across) * static_cast<size_t>(part.down);
                            if (blocks > kMostBlocks) throw Failed{"it has too many code blocks"};
                            budget_.take(static_cast<uint64_t>(part.across) * static_cast<uint64_t>(part.down) * (sizeof(CodeBlock) + 32));
                            time();
                            part.seen = TagTree(part.across, part.down);
                            part.empty = TagTree(part.across, part.down);
                            for (int64_t j = by; j < by + part.down; ++j)
                                for (int64_t i = bx; i < bx + part.across; ++i) {
                                    CodeBlock k;
                                    const int64_t l = std::max(left, i << cw), t = std::max(top, j << ch);
                                    k.x0 = static_cast<int>(l - b.x0);
                                    k.y0 = static_cast<int>(t - b.y0);
                                    k.w = static_cast<int>(std::min(right, (i + 1) << cw) - l);
                                    k.h = static_cast<int>(std::min(bottom, (j + 1) << ch) - t);
                                    part.blocks.push_back(std::move(k));
                                }
                            one.parts.push_back(std::move(part));
                        }
                        precincts.push_back(std::move(one));
                    }
            }
        }
    }

    // ---- Packets ----

    static int passesOf(Bits& in) {
        if (!in.bit()) return 1;
        if (!in.bit()) return 2;
        if (const uint32_t n = in.take(2); n < 3) return 3 + static_cast<int>(n);
        if (const uint32_t n = in.take(5); n < 31) return 6 + static_cast<int>(n);
        return 37 + static_cast<int>(in.take(7));
    }
    /// How many passes the next segment of a block takes at most.
    static int mostOf(int style, int done) {
        if (style & Terminate) return 1;
        if (!(style & Bypass)) return 1 << 20;
        if (done < 10) return 10 - done;
        return done % 3 == 1 ? 2 : 1;   // the two raw ones, then a cleanup
    }

    void packet(const Settings& s, Precinct& p, Reader& data, Reader* headers) {
        if (s.startMarks && data.left() >= 6 && data.p[data.at] == 0xFF && data.p[data.at + 1] == 0x91) data.at += 6;
        Reader& head = headers ? *headers : data;
        struct Piece {
            CodeBlock* block;
            size_t segment, size;
        };
        std::vector<Piece> pieces;
        const int style = s.coding[p.component].style, layer = static_cast<int>(p.layer++);
        Bits in{head};
        if (in.bit())
            for (Part& part : p.parts)
                for (int y = 0; y < part.down; ++y)
                    for (int x = 0; x < part.across; ++x) {
                        CodeBlock& b = part.blocks[static_cast<size_t>(y) * static_cast<size_t>(part.across) + static_cast<size_t>(x)];
                        if (b.empty >= 0 ? !in.bit() : !part.seen.below(in, x, y, layer + 1)) continue;
                        if (b.empty < 0) {
                            int n = 1;
                            while (!part.empty.below(in, x, y, n)) if (++n > 80) throw Failed{"a packet is broken"};
                            b.empty = n - 1;
                        }
                        int passes = passesOf(in);
                        while (in.bit()) if (++b.lengthBits > 32) throw Failed{"a packet is broken"};
                        while (passes > 0) {
                            if (b.segments.empty() || b.segments.back().passes >= b.segments.back().most) b.segments.push_back({0, mostOf(style, b.passes), {}});
                            Segment& g = b.segments.back();
                            const int n = std::min(passes, g.most - g.passes);
                            int bits = b.lengthBits;
                            for (int k = n; k > 1; k >>= 1) ++bits;
                            if (bits > 32) throw Failed{"a packet is broken"};
                            pieces.push_back({&b, b.segments.size() - 1, in.take(bits)});
                            g.passes += n;
                            b.passes += n;
                            passes -= n;
                        }
                    }
        in.end();
        if (s.endMarks && head.left() >= 2 && head.p[head.at] == 0xFF && head.p[head.at + 1] == 0x92) head.at += 2;
        for (const Piece& piece : pieces) {
            const size_t n = std::min(piece.size, data.left());
            Bytes& to = piece.block->segments[piece.segment].data;
            to.insert(to.end(), data.p + data.at, data.p + data.at + n);
            data.at += n;
            if (n < piece.size) throw Failed{"it ends early"};
        }
    }

    void packets(const Tile& t, std::vector<Precinct>& all) {
        const Settings& s = t.settings;
        Reader data{t.data.data(), t.data.size()}, apart{t.headers.data(), t.headers.size()};
        Reader* const headers = t.apart ? &apart : nullptr;
        std::vector<Order> orders = s.orders;
        if (orders.empty()) {
            Order o;
            o.layers = s.layers;
            o.kind = s.order;
            orders.push_back(o);
        }
        uint32_t steps = 0;
        const auto one = [&](Precinct& p, uint32_t layer) {
            if (p.layer != layer) return true;   // it has been, in an order before
            if (headers ? !headers->left() : !data.left()) return false;
            if (!(++steps & 255)) time();
            packet(s, p, data, headers);
            return true;
        };
        for (const Order& o : orders) {
            std::vector<Precinct*> some;
            for (Precinct& p : all)
                if (p.component >= o.firstComponent && p.component < o.components && p.resolution >= o.firstResolution && p.resolution < o.resolutions) some.push_back(&p);
            const auto key = [&](const Precinct* p) -> std::array<int64_t, 5> {
                const int64_t c = p->component, r = p->resolution, k = p->index;
                switch (o.kind) {
                case 2: return {r, p->y, p->x, c, k};
                case 3: return {p->y, p->x, c, r, k};
                case 4: return {c, p->y, p->x, r, k};
                default: return {r, c, k, 0, 0};
                }
            };
            std::sort(some.begin(), some.end(), [&](const Precinct* a, const Precinct* b) { return key(a) < key(b); });
            const uint32_t layers = std::min(o.layers, s.layers);
            if (o.kind == 0) {
                for (uint32_t l = 0; l < layers; ++l) for (Precinct* p : some) if (!one(*p, l)) return;
            } else if (o.kind == 1) {
                for (size_t from = 0; from < some.size();) {
                    size_t to = from;
                    while (to < some.size() && some[to]->resolution == some[from]->resolution) ++to;
                    for (uint32_t l = 0; l < layers; ++l) for (size_t i = from; i < to; ++i) if (!one(*some[i], l)) return;
                    from = to;
                }
            } else {
                for (Precinct* p : some) for (uint32_t l = p->layer; l < layers; ++l) if (!one(*p, l)) return;
            }
        }
    }

    // ---- Samples ----

    void decode(uint32_t number, const Tile& t) {
        std::vector<Plane> planes;
        std::vector<Precinct> precincts;
        const Settings& s = t.settings;
        layOut(number, s, planes, precincts);
        try {
            packets(t, precincts);
        } catch (const Failed& f) {
            why_ = f.why;   // what came before it is good
        }
        std::vector<int32_t> values;
        for (const Precinct& p : precincts) {
            Plane& plane = planes[p.component];
            const Coding& code = s.coding[p.component];
            const int shift = s.shift[p.component];
            const size_t stride = static_cast<size_t>(plane.w());
            for (const Part& part : p.parts)
                for (const CodeBlock& b : part.blocks) {
                    if (b.segments.empty()) continue;
                    time();
                    const int bits = part.band->planes + shift - b.empty;
                    if (bits < 1) continue;
                    if (bits > 30) {
                        why_ = "it has too many bit planes";
                        continue;
                    }
                    decodeBlock(b.segments, b.w, b.h, bits, part.band->orient, code.style, values);
                    if (shift && shift < 30)
                        for (int32_t& v : values)
                            if (std::abs(v) >= int32_t{1} << (shift + 1)) v = v < 0 ? -(-v >> shift) : v >> shift;
                    const size_t at = static_cast<size_t>(part.band->top + b.y0) * stride + static_cast<size_t>(part.band->left + b.x0), w = static_cast<size_t>(b.w);
                    for (size_t y = 0; y < static_cast<size_t>(b.h); ++y)
                        for (size_t x = 0; x < w; ++x) {
                            const int32_t v = values[y * w + x];
                            if (code.reversible) plane.whole[at + y * stride + x] = v / 2;
                            else plane.real[at + y * stride + x] = static_cast<float>(v) * 0.5f * part.band->step;
                        }
                }
        }
        for (size_t c = 0; c < planes.size(); ++c) {
            Plane& plane = planes[c];
            for (size_t r = 1; r < plane.resolutions.size(); ++r) {
                time();
                const Resolution& res = plane.resolutions[r];
                const int w = static_cast<int>(res.x1 - res.x0), h = static_cast<int>(res.y1 - res.y0), left = static_cast<int>(res.x0 & 1), top = static_cast<int>(res.y0 & 1);
                if (s.coding[c].reversible) synthesize(plane.whole.data(), static_cast<size_t>(plane.w()), w, h, left, top);
                else synthesize(plane.real.data(), static_cast<size_t>(plane.w()), w, h, left, top);
            }
        }
        if (s.mix && planes.size() >= 3) unmix(planes, s.coding);
        for (size_t c = 0; c < planes.size(); ++c) store(planes[c], components[c], s.coding[c].reversible);
    }

    /// Red, green and blue of what they were made into (Annex G).
    static void unmix(std::vector<Plane>& p, const std::vector<Coding>& coding) {
        if (coding[0].reversible && coding[1].reversible && coding[2].reversible) {
            const size_t n = p[0].whole.size();
            if (p[1].whole.size() != n || p[2].whole.size() != n) return;
            for (size_t i = 0; i < n; ++i) {
                const int64_t y = p[0].whole[i], u = p[1].whole[i], v = p[2].whole[i], g = y - ((u + v) >> 2);
                const auto held = [](int64_t x) { return static_cast<int32_t>(std::clamp<int64_t>(x, INT32_MIN, INT32_MAX)); };
                p[0].whole[i] = held(v + g);
                p[1].whole[i] = held(g);
                p[2].whole[i] = held(u + g);
            }
            return;
        }
        const size_t n = p[0].real.size();
        if (!n || p[1].real.size() != n || p[2].real.size() != n) return;
        for (size_t i = 0; i < n; ++i) {
            const float y = p[0].real[i], b = p[1].real[i], r = p[2].real[i];
            p[0].real[i] = y + 1.402f * r;
            p[1].real[i] = y - 0.344136f * b - 0.714136f * r;
            p[2].real[i] = y + 1.772f * b;
        }
    }

    static void store(const Plane& plane, Component& c, bool reversible) {
        const int most = (1 << c.depth) - 1, middle = 1 << (c.depth - 1);   // signed ones are moved up likewise
        for (int y = 0; y < plane.h(); ++y) {
            const int64_t to = plane.y0 - c.y0 + y, left = plane.x0 - c.x0;
            if (to < 0 || to >= c.h || left < 0 || left + plane.w() > c.w) return;
            uint16_t* out = c.px.data() + static_cast<size_t>(to) * static_cast<size_t>(c.w) + static_cast<size_t>(left);
            const size_t from = static_cast<size_t>(y) * static_cast<size_t>(plane.w());
            for (int x = 0; x < plane.w(); ++x) {
                const size_t i = from + static_cast<size_t>(x);
                const int v = reversible ? std::clamp(plane.whole[i], -65536, 65536) : static_cast<int>(std::floor(std::clamp(plane.real[i], -65536.0f, 65536.0f) + 0.5f));
                out[x] = static_cast<uint16_t>(std::clamp(v + middle, 0, most));
            }
        }
    }

    Reader in_;
    Budget& budget_;
    std::string& why_;
    Settings main_;
    int64_t tileW_ = 0, tileH_ = 0, tileX_ = 0, tileY_ = 0, across_ = 0, down_ = 0;
};

// ---- The file around it ----------------------------------------------------------

struct Palette {
    std::vector<int> depths;
    std::vector<uint32_t> values;                          // a row for each colour
    struct Channel {
        uint32_t component = 0, column = 0;
        bool mapped = false;
    };
    std::vector<Channel> channels;
};
struct Header {
    std::optional<Reader> stream;
    Palette palette;
    uint32_t space = 0;                                    // the number of its colour space, or 0
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> kinds;   // of channels: 0 a colour, 1 opacity; which colour's
};

void boxes(Reader in, Header& h, int depth) {
    while (in.left() >= 8) {
        uint64_t size = in.u32();
        const uint32_t kind = in.u32();
        size_t head = 8;
        if (size == 1) {
            size = uint64_t{in.u32()} << 32;
            size |= in.u32();
            head = 16;
        }
        if (!size || size > in.left() + head) size = in.left() + head;
        if (size < head) return;
        Reader r = in.part(static_cast<size_t>(size) - head);
        switch (kind) {
        case 0x6A703268:   // jp2h
            if (depth < 2) boxes(r, h, depth + 1);
            break;
        case 0x6A703263:   // jp2c
            if (!h.stream) h.stream = r;
            break;
        case 0x636F6C72:   // colr
            if (!h.space && r.u8() == 1) {
                r.u16();
                h.space = r.u32();
            }
            break;
        case 0x70636C72: { // pclr
            const uint32_t rows = r.u16(), columns = r.u8();
            for (uint32_t i = 0; i < columns; ++i) h.palette.depths.push_back(static_cast<int>(r.u8() & 127) + 1);
            for (uint32_t i = 0; i < rows * columns; ++i) {
                uint32_t v = 0;
                for (int b = 0; b < (h.palette.depths[i % columns] + 7) / 8; ++b) v = v << 8 | r.u8();
                h.palette.values.push_back(v);
            }
            break;
        }
        case 0x636D6170:   // cmap
            while (r.left() >= 4) {
                Palette::Channel c;
                c.component = r.u16();
                c.mapped = r.u8() == 1;
                c.column = r.u8();
                h.palette.channels.push_back(c);
            }
            break;
        case 0x63646566: { // cdef
            const uint32_t n = r.u16();
            for (uint32_t i = 0; i < n; ++i) {
                const uint32_t channel = r.u16(), what = r.u16();
                h.kinds[channel] = {what, r.u16()};
            }
            break;
        }
        default: break;
        }
    }
}

uint8_t byteOf(uint32_t v, int depth) {
    if (depth == 8) return static_cast<uint8_t>(std::min(v, 255u));
    const uint64_t most = (uint64_t{1} << depth) - 1;
    return static_cast<uint8_t>((std::min<uint64_t>(v, most) * 255 + most / 2) / most);
}

/// A channel at the size of the picture, a byte each.
Bytes channelOf(const Decoder& d, const Header& h, bool indices, uint32_t channel) {
    const bool palette = !indices && !h.palette.channels.empty() && !h.palette.depths.empty();
    Palette::Channel from;
    from.component = channel;
    if (palette) from = h.palette.channels[channel];
    if (from.component >= d.components.size()) throw Failed{"it has a channel of nothing"};
    const Component& c = d.components[from.component];
    if (c.w < 1 || c.h < 1) throw Failed{"it has a component of no size"};
    std::vector<uint8_t> table(size_t{1} << c.depth);
    const size_t columns = h.palette.depths.size();
    for (size_t v = 0; v < table.size(); ++v) {
        if (indices) table[v] = static_cast<uint8_t>(std::min<size_t>(v, 255));
        else if (palette && from.mapped && from.column < columns) {
            const size_t rows = h.palette.values.size() / columns;
            if (rows) table[v] = byteOf(h.palette.values[std::min(v, rows - 1) * columns + from.column], std::min(h.palette.depths[from.column], 32));
        } else table[v] = byteOf(static_cast<uint32_t>(v), c.depth);
    }
    const int w = static_cast<int>(d.x1 - d.x0), height = static_cast<int>(d.y1 - d.y0);
    Bytes out(static_cast<size_t>(w) * static_cast<size_t>(height));
    std::vector<int> column(static_cast<size_t>(w));
    for (int x = 0; x < w; ++x) column[static_cast<size_t>(x)] = static_cast<int>(std::clamp<int64_t>((d.x0 + x) / c.dx - c.x0, 0, c.w - 1));
    for (int y = 0; y < height; ++y) {
        const uint16_t* row = c.px.data() + static_cast<size_t>(std::clamp<int64_t>((d.y0 + y) / c.dy - c.y0, 0, c.h - 1)) * static_cast<size_t>(c.w);
        uint8_t* to = out.data() + static_cast<size_t>(y) * static_cast<size_t>(w);
        for (int x = 0; x < w; ++x) to[x] = table[row[column[static_cast<size_t>(x)]]];
    }
    return out;
}

} // namespace

} // namespace jpx

bool jpxDecode(const uint8_t* data, size_t size, bool indices, Budget& budget, Jpx& out, std::string& why) {
    using namespace jpx;
    out = {};
    try {
        const Reader file{data, size};
        Header h;
        if (size >= 2 && data[0] == 0xFF && data[1] == 0x4F) h.stream = file;
        else {
            try {
                boxes(file, h, 0);
            } catch (const Failed&) {
                if (!h.stream) throw;
            }
        }
        if (!h.stream) throw Failed{"there is no picture in it"};
        Decoder d(*h.stream, budget, why);
        d.run();
        out.w = static_cast<int>(d.x1 - d.x0);
        out.h = static_cast<int>(d.y1 - d.y0);

        const bool palette = !indices && !h.palette.channels.empty() && !h.palette.depths.empty();
        const uint32_t channels = static_cast<uint32_t>(palette ? std::min<size_t>(h.palette.channels.size(), 32) : d.components.size());
        std::vector<std::pair<uint32_t, uint32_t>> colours;   // which colour, by which channel
        int opacity = -1;
        for (uint32_t i = 0; i < channels; ++i) {
            const auto it = h.kinds.find(i);
            if (it == h.kinds.end()) colours.emplace_back(i + 1, i);
            else if (it->second.first == 0) colours.emplace_back(it->second.second && it->second.second < 0xFFFF ? it->second.second : i + 1, i);
            else if (it->second.first == 1 && opacity < 0) opacity = static_cast<int>(i);
        }
        std::sort(colours.begin(), colours.end());
        if (h.kinds.empty() && (colours.size() == 2 || (colours.size() == 4 && (h.space == 16 || h.space == 18)))) {   // it does not say, but there is one
            opacity = static_cast<int>(colours.back().second);
            colours.pop_back();
        }
        if (indices && colours.size() > 1) colours.resize(1);
        if (colours.empty()) throw Failed{"it has no colours"};
        const size_t pixels = static_cast<size_t>(out.w) * static_cast<size_t>(out.h), n = colours.size();
        budget.take(static_cast<uint64_t>(pixels) * (n + 2));
        if (budget.spent()) throw Failed{"it takes too long, or too much memory"};
        out.components = static_cast<int>(n);
        out.data.resize(pixels * n);
        for (size_t k = 0; k < n; ++k) {
            const Bytes one = channelOf(d, h, indices, colours[k].second);
            for (size_t i = 0; i < pixels; ++i) out.data[i * n + k] = one[i];
        }
        if (opacity >= 0) out.alpha = channelOf(d, h, false, static_cast<uint32_t>(opacity));
        if (h.space == 18 && n == 3) {   // sYCC
            for (size_t i = 0; i < pixels; ++i) {
                uint8_t* p = out.data.data() + 3 * i;
                const float y = p[0], b = static_cast<float>(p[1]) - 128, r = static_cast<float>(p[2]) - 128;
                const auto held = [](float v) { return static_cast<uint8_t>(std::clamp(v, 0.0f, 255.0f) + 0.5f); };
                p[0] = held(y + 1.402f * r);
                p[1] = held(y - 0.344136f * b - 0.714136f * r);
                p[2] = held(y + 1.772f * b);
            }
        }
        return true;
    } catch (const Failed& f) {
        why = f.why;
        out = {};
        return false;
    }
}

} // namespace bro::pdf::read
