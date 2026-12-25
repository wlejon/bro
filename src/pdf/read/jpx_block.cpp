// JPEG 2000's inner parts: the bit planes of a code block, and the wavelets.

#include "pdf/read/arithmetic.h"
#include "pdf/read/jpx.h"

#include <algorithm>
#include <array>
#include <type_traits>
#include <utility>

namespace bro::pdf::read::jpx {

namespace {

// Which of a coefficient's neighbours have a bit already.
enum Near : uint8_t { N = 1, S = 2, W = 4, E = 8, NW = 16, NE = 32, SW = 64, SE = 128 };
// What is known of the coefficient itself.
enum State : uint8_t { Found = 1, Negative = 2, Visited = 4, Refined = 8 };

constexpr size_t kSign = 9, kMagnitude = 14, kRun = 17, kUniform = 18;

/// The context of the first bit, by the neighbours (Table D.1).
std::array<std::array<uint8_t, 256>, 3> makeContexts() {
    std::array<std::array<uint8_t, 256>, 3> all{};
    for (int kind = 0; kind < 3; ++kind)
        for (int n = 0; n < 256; ++n) {
            int h = (n & W ? 1 : 0) + (n & E ? 1 : 0), v = (n & N ? 1 : 0) + (n & S ? 1 : 0);
            const int d = (n & NW ? 1 : 0) + (n & NE ? 1 : 0) + (n & SW ? 1 : 0) + (n & SE ? 1 : 0);
            int c = 0;
            if (kind == 2) {
                const int both = h + v;
                c = d >= 3 ? 8 : d == 2 ? (both ? 7 : 6) : d == 1 ? 3 + std::min(both, 2) : std::min(both, 2);
            } else {
                if (kind == 1) std::swap(h, v);
                c = h == 2 ? 8 : h == 1 ? (v ? 7 : d ? 6 : 5) : v ? 2 + v : std::min(d, 2);
            }
            all[static_cast<size_t>(kind)][static_cast<size_t>(n)] = static_cast<uint8_t>(c);
        }
    return all;
}

/// Bits that were not worth coding, as they are.
class Raw {
public:
    Raw(const uint8_t* p, size_t n) : p_(p), n_(n) {}
    int bit() {
        if (!left_) {
            const bool stuffed = byte_ == 0xFF;
            byte_ = at_ < n_ ? p_[at_++] : 0xFF;
            left_ = stuffed ? 7 : 8;
        }
        return byte_ >> --left_ & 1;
    }

private:
    const uint8_t* p_;
    size_t n_, at_ = 0;
    int byte_ = 0, left_ = 0;
};

class Block {
public:
    Block(int w, int h, int orient, int style, std::vector<int32_t>& out)
        : w_(w), h_(h), stride_(static_cast<size_t>(w) + 2), causal_(style & Causal), near_(stride_ * (static_cast<size_t>(h) + 2)), state_(near_.size()), out_(out) {
        static const std::array<std::array<uint8_t, 256>, 3> contexts = makeContexts();
        zero_ = contexts[orient == 1 ? 1 : orient == 3 ? 2 : 0].data();
        out_.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
        reset();
    }
    void reset() {
        cx_.fill(0);
        cx_[0] = 4 << 1;
        cx_[kRun] = 3 << 1;
        cx_[kUniform] = 46 << 1;
    }

    /// Significance: those beside one that has a bit.
    template <class Bits> void significance(Bits& in, int plane) {
        each([&](size_t i, size_t o, int y) {
            const uint8_t near = nearOf(i, y);
            if ((state_[i] & Found) || !near) return;
            if (first(in, near)) found(in, i, o, y, plane);
            state_[i] |= Visited;
        });
    }
    template <class Bits> void refinement(Bits& in, int plane) {
        const int32_t half = 1 << plane;
        each([&](size_t i, size_t o, int y) {
            if ((state_[i] & (Found | Visited)) != Found) return;
            int b = 0;
            if constexpr (std::is_same_v<Bits, Raw>) b = in.bit();
            else b = in.bit(cx_[state_[i] & Refined ? kMagnitude + 2 : nearOf(i, y) ? kMagnitude + 1 : kMagnitude]);
            state_[i] |= Refined;
            const int32_t by = b ? half : -half;
            out_[o] += out_[o] < 0 ? -by : by;
        });
    }
    void cleanup(Arithmetic& in, int plane) {
        for (int top = 0; top < h_; top += 4) {
            const int rows = std::min(4, h_ - top);
            for (int x = 0; x < w_; ++x) {
                int y = top;
                bool known = false;   // that the one at y has its first bit here
                if (rows == 4) {
                    bool quiet = true;
                    for (int j = 0; j < 4 && quiet; ++j) quiet = !(state_[at(x, top + j)] & (Found | Visited)) && !nearOf(at(x, top + j), top + j);
                    if (quiet) {
                        if (!in.bit(cx_[kRun])) continue;
                        const int high = in.bit(cx_[kUniform]);
                        y += high << 1 | in.bit(cx_[kUniform]);
                        known = true;
                    }
                }
                for (; y < top + rows; ++y) {
                    const size_t i = at(x, y);
                    if (known || !(state_[i] & (Found | Visited)))
                        if (known || first(in, nearOf(i, y))) found(in, i, static_cast<size_t>(y) * static_cast<size_t>(w_) + static_cast<size_t>(x), y, plane);
                    known = false;
                }
            }
        }
        for (uint8_t& s : state_) s &= static_cast<uint8_t>(~Visited);
    }
    void marker(Arithmetic& in) { for (int i = 0; i < 4; ++i) in.bit(cx_[kUniform]); }

private:
    size_t at(int x, int y) const { return (static_cast<size_t>(y) + 1) * stride_ + static_cast<size_t>(x) + 1; }
    /// Four rows at a time, down each column of them.
    template <class F> void each(F&& f) {
        for (int top = 0; top < h_; top += 4)
            for (int x = 0; x < w_; ++x)
                for (int y = top; y < std::min(top + 4, h_); ++y) f(at(x, y), static_cast<size_t>(y) * static_cast<size_t>(w_) + static_cast<size_t>(x), y);
    }
    uint8_t nearOf(size_t i, int y) const { return causal_ && (y & 3) == 3 ? static_cast<uint8_t>(near_[i] & ~(S | SW | SE)) : near_[i]; }

    int first(Arithmetic& in, uint8_t near) { return in.bit(cx_[zero_[near]]); }
    int first(Raw& in, uint8_t) { return in.bit(); }

    int sign(Raw& in, size_t, int) { return in.bit(); }
    int sign(Arithmetic& in, size_t i, int y) {
        const auto of = [&](size_t k) { return !(state_[k] & Found) ? 0 : state_[k] & Negative ? -1 : 1; };
        int h = std::clamp(of(i - 1) + of(i + 1), -1, 1);
        int v = std::clamp(of(i - stride_) + (causal_ && (y & 3) == 3 ? 0 : of(i + stride_)), -1, 1);
        const int turn = h < 0 || (!h && v < 0) ? 1 : 0;
        if (turn) {
            h = -h;
            v = -v;
        }
        return in.bit(cx_[kSign + static_cast<size_t>(h ? 3 + v : v)]) ^ turn;
    }
    template <class Bits> void found(Bits& in, size_t i, size_t o, int y, int plane) {
        const int negative = sign(in, i, y);
        const int32_t value = 3 << plane;   // the bit, and half of it
        out_[o] = negative ? -value : value;
        state_[i] |= static_cast<uint8_t>(Found | (negative ? Negative : 0));
        near_[i - stride_] |= S;
        near_[i + stride_] |= N;
        near_[i - 1] |= E;
        near_[i + 1] |= W;
        near_[i - stride_ - 1] |= SE;
        near_[i - stride_ + 1] |= SW;
        near_[i + stride_ - 1] |= NE;
        near_[i + stride_ + 1] |= NW;
    }

    int w_, h_;
    size_t stride_;
    bool causal_;
    std::vector<uint8_t> near_, state_;   // with a border
    std::vector<int32_t>& out_;
    const uint8_t* zero_;
    std::array<uint8_t, 19> cx_{};
};

} // namespace

void decodeBlock(const std::vector<Segment>& segments, int w, int h, int planes, int orient, int style, std::vector<int32_t>& out) {
    Block block(w, h, orient, style, out);
    int pass = 2, plane = planes - 1, done = 0;   // it begins with a cleanup
    for (const Segment& s : segments) {
        const bool raw = (style & Bypass) && done >= 10 && pass != 2;
        Arithmetic coded(s.data.data(), s.data.size());
        Raw plain(s.data.data(), s.data.size());
        for (int i = 0; i < s.passes; ++i, ++done) {
            if (plane < 0) return;
            if (pass == 0) raw ? block.significance(plain, plane) : block.significance(coded, plane);
            else if (pass == 1) raw ? block.refinement(plain, plane) : block.refinement(coded, plane);
            else {
                block.cleanup(coded, plane);
                if (style & Marked) block.marker(coded);
            }
            if (style & Reset) block.reset();
            if (++pass == 3) {
                pass = 0;
                --plane;
            }
        }
    }
}

// ---- Wavelets ---------------------------------------------------------------

namespace {

/// x[i] of every other i, from `from`, changed by its two neighbours; beyond the
/// ends they are mirrored. Each x[i] is `Wide` values side by side.
template <int Wide, class T, class F> void lift(T* x, int n, int from, F&& f) {
    for (int i = from; i < n; i += 2) {
        T* to = x + i * Wide;
        const T *a = x + (i > 0 ? i - 1 : i + 1) * Wide, *b = x + (i + 1 < n ? i + 1 : i - 1) * Wide;
        for (int k = 0; k < Wide; ++k) to[k] = f(to[k], a[k], b[k]);
    }
}

int32_t sum(int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b)); }

/// `odd`: the first is of the high half.
template <int Wide> void line(int32_t* x, int n, int odd) {
    if (n == 1) {
        if (odd) for (int k = 0; k < Wide; ++k) x[k] /= 2;
        return;
    }
    lift<Wide>(x, n, odd, [](int32_t v, int32_t a, int32_t b) { return sum(v, -(sum(sum(a, b), 2) >> 2)); });
    lift<Wide>(x, n, 1 - odd, [](int32_t v, int32_t a, int32_t b) { return sum(v, sum(a, b) >> 1); });
}
template <int Wide> void line(float* x, int n, int odd) {
    if (n == 1) {
        if (odd) for (int k = 0; k < Wide; ++k) x[k] *= 0.5f;
        return;
    }
    constexpr float kLow = 1.230174105f, kHigh = 1 / kLow;
    for (int i = 0; i < n; ++i) for (int k = 0; k < Wide; ++k) x[i * Wide + k] *= (i ^ odd) & 1 ? kHigh : kLow;
    const auto step = [&](int from, float by) { lift<Wide>(x, n, from, [by](float v, float a, float b) { return v - by * (a + b); }); };
    step(odd, 0.443506852f);
    step(1 - odd, 0.882911075f);
    step(odd, -0.052980118f);
    step(1 - odd, -1.586134342f);
}

template <class T> void both(T* a, size_t stride, int w, int h, int x0, int y0) {
    if (w < 1 || h < 1) return;
    constexpr int kWide = 16;
    std::vector<T> x(static_cast<size_t>(std::max(w, h * kWide)));
    const int left = x0 & 1, up = y0 & 1;
    const int low = (w + 1 - left) / 2, above = (h + 1 - up) / 2;   // of the low halves
    for (int y = 0; y < h; ++y) {
        T* row = a + static_cast<size_t>(y) * stride;
        for (int i = 0; i < w; ++i) x[static_cast<size_t>(i)] = row[((i ^ left) & 1 ? low : 0) + i / 2];
        line<1>(x.data(), w, left);
        std::copy_n(x.data(), w, row);
    }
    for (int from = 0; from < w; from += kWide) {
        const int n = std::min(kWide, w - from);
        std::fill(x.begin(), x.end(), T{});
        for (int i = 0; i < h; ++i) std::copy_n(a + static_cast<size_t>(((i ^ up) & 1 ? above : 0) + i / 2) * stride + from, n, x.data() + i * kWide);
        line<kWide>(x.data(), h, up);
        for (int i = 0; i < h; ++i) std::copy_n(x.data() + i * kWide, n, a + static_cast<size_t>(i) * stride + from);
    }
}

} // namespace

void synthesize(float* a, size_t stride, int w, int h, int x0, int y0) { both(a, stride, w, h, x0, y0); }
void synthesize(int32_t* a, size_t stride, int w, int h, int x0, int y0) { both(a, stride, w, h, x0, y0); }

} // namespace bro::pdf::read::jpx
