#include "render/av1_still_transform.h"

#include <algorithm>
#include <array>
#include <cstddef>

namespace bro::render::av1 {

namespace {

using std::ptrdiff_t;

struct Clip {
    int lo, hi;
    int operator()(int v) const { return std::clamp(v, lo, hi); }
};

// a and b turned by an angle: (x * a - y * b), (y * a + x * b), over 4096.
inline int turn(int a, int x, int b, int y) { return (a * x + b * y + 2048) >> 12; }
// Over the square root of two.
inline int half(int v) { return (v * 181 + 128) >> 8; }

void dct4(int32_t* c, ptrdiff_t s, Clip clip) {
    const int in0 = c[0], in1 = c[s], in2 = c[2 * s], in3 = c[3 * s];
    const int t0 = half(in0 + in2);
    const int t1 = half(in0 - in2);
    const int t2 = turn(in1, 1567, in3, -3784);
    const int t3 = turn(in1, 3784, in3, 1567);
    c[0] = clip(t0 + t3);
    c[s] = clip(t1 + t2);
    c[2 * s] = clip(t1 - t2);
    c[3 * s] = clip(t0 - t3);
}

void dct8(int32_t* c, ptrdiff_t s, Clip clip) {
    dct4(c, s * 2, clip);
    const int in1 = c[s], in3 = c[3 * s], in5 = c[5 * s], in7 = c[7 * s];
    const int t4a = turn(in1, 799, in7, -4017);
    int t5a = (in5 * 1703 - in3 * 1138 + 1024) >> 11;
    int t6a = (in5 * 1138 + in3 * 1703 + 1024) >> 11;
    const int t7a = turn(in1, 4017, in7, 799);

    const int t4 = clip(t4a + t5a);
    t5a = clip(t4a - t5a);
    const int t7 = clip(t7a + t6a);
    t6a = clip(t7a - t6a);
    const int t5 = half(t6a - t5a);
    const int t6 = half(t6a + t5a);

    const int t0 = c[0], t1 = c[2 * s], t2 = c[4 * s], t3 = c[6 * s];
    c[0] = clip(t0 + t7);
    c[s] = clip(t1 + t6);
    c[2 * s] = clip(t2 + t5);
    c[3 * s] = clip(t3 + t4);
    c[4 * s] = clip(t3 - t4);
    c[5 * s] = clip(t2 - t5);
    c[6 * s] = clip(t1 - t6);
    c[7 * s] = clip(t0 - t7);
}

void dct16(int32_t* c, ptrdiff_t s, Clip clip) {
    dct8(c, s * 2, clip);
    const int in1 = c[s], in3 = c[3 * s], in5 = c[5 * s], in7 = c[7 * s];
    const int in9 = c[9 * s], in11 = c[11 * s], in13 = c[13 * s], in15 = c[15 * s];

    int t8a = turn(in1, 401, in15, -4076);
    int t9a = (in9 * 1583 - in7 * 1299 + 1024) >> 11;
    int t10a = turn(in5, 1931, in11, -3612);
    int t11a = turn(in13, 3920, in3, -1189);
    int t12a = turn(in13, 1189, in3, 3920);
    int t13a = turn(in5, 3612, in11, 1931);
    int t14a = (in9 * 1299 + in7 * 1583 + 1024) >> 11;
    int t15a = turn(in1, 4076, in15, 401);

    const int t8 = clip(t8a + t9a);
    int t9 = clip(t8a - t9a);
    int t10 = clip(t11a - t10a);
    int t11 = clip(t11a + t10a);
    int t12 = clip(t12a + t13a);
    int t13 = clip(t12a - t13a);
    int t14 = clip(t15a - t14a);
    const int t15 = clip(t15a + t14a);

    t9a = turn(t14, 1567, t9, -3784);
    t14a = turn(t14, 3784, t9, 1567);
    t10a = turn(t13, -3784, t10, -1567);
    t13a = turn(t13, 1567, t10, -3784);

    t8a = clip(t8 + t11);
    t9 = clip(t9a + t10a);
    t10 = clip(t9a - t10a);
    t11a = clip(t8 - t11);
    t12a = clip(t15 - t12);
    t13 = clip(t14a - t13a);
    t14 = clip(t14a + t13a);
    t15a = clip(t15 + t12);

    t10a = half(t13 - t10);
    t13a = half(t13 + t10);
    t11 = half(t12a - t11a);
    t12 = half(t12a + t11a);

    const int t0 = c[0], t1 = c[2 * s], t2 = c[4 * s], t3 = c[6 * s];
    const int t4 = c[8 * s], t5 = c[10 * s], t6 = c[12 * s], t7 = c[14 * s];
    c[0] = clip(t0 + t15a);
    c[s] = clip(t1 + t14);
    c[2 * s] = clip(t2 + t13a);
    c[3 * s] = clip(t3 + t12);
    c[4 * s] = clip(t4 + t11);
    c[5 * s] = clip(t5 + t10a);
    c[6 * s] = clip(t6 + t9);
    c[7 * s] = clip(t7 + t8a);
    c[8 * s] = clip(t7 - t8a);
    c[9 * s] = clip(t6 - t9);
    c[10 * s] = clip(t5 - t10a);
    c[11 * s] = clip(t4 - t11);
    c[12 * s] = clip(t3 - t12);
    c[13 * s] = clip(t2 - t13a);
    c[14 * s] = clip(t1 - t14);
    c[15 * s] = clip(t0 - t15a);
}

void dct32(int32_t* c, ptrdiff_t s, Clip clip) {
    dct16(c, s * 2, clip);
    const int in1 = c[s], in3 = c[3 * s], in5 = c[5 * s], in7 = c[7 * s];
    const int in9 = c[9 * s], in11 = c[11 * s], in13 = c[13 * s], in15 = c[15 * s];
    const int in17 = c[17 * s], in19 = c[19 * s], in21 = c[21 * s], in23 = c[23 * s];
    const int in25 = c[25 * s], in27 = c[27 * s], in29 = c[29 * s], in31 = c[31 * s];

    int t16a = turn(in1, 201, in31, -4091);
    int t17a = turn(in17, 3035, in15, -2751);
    int t18a = turn(in9, 1751, in23, -3703);
    int t19a = turn(in25, 3857, in7, -1380);
    int t20a = turn(in5, 995, in27, -3973);
    int t21a = turn(in21, 3513, in11, -2106);
    int t22a = (in13 * 1220 - in19 * 1645 + 1024) >> 11;
    int t23a = turn(in29, 4052, in3, -601);
    int t24a = turn(in29, 601, in3, 4052);
    int t25a = (in13 * 1645 + in19 * 1220 + 1024) >> 11;
    int t26a = turn(in21, 2106, in11, 3513);
    int t27a = turn(in5, 3973, in27, 995);
    int t28a = turn(in25, 1380, in7, 3857);
    int t29a = turn(in9, 3703, in23, 1751);
    int t30a = turn(in17, 2751, in15, 3035);
    int t31a = turn(in1, 4091, in31, 201);

    int t16 = clip(t16a + t17a);
    int t17 = clip(t16a - t17a);
    int t18 = clip(t19a - t18a);
    int t19 = clip(t19a + t18a);
    int t20 = clip(t20a + t21a);
    int t21 = clip(t20a - t21a);
    int t22 = clip(t23a - t22a);
    int t23 = clip(t23a + t22a);
    int t24 = clip(t24a + t25a);
    int t25 = clip(t24a - t25a);
    int t26 = clip(t27a - t26a);
    int t27 = clip(t27a + t26a);
    int t28 = clip(t28a + t29a);
    int t29 = clip(t28a - t29a);
    int t30 = clip(t31a - t30a);
    int t31 = clip(t31a + t30a);

    t17a = turn(t30, 799, t17, -4017);
    t30a = turn(t30, 4017, t17, 799);
    t18a = turn(t29, -4017, t18, -799);
    t29a = turn(t29, 799, t18, -4017);
    t21a = (t26 * 1703 - t21 * 1138 + 1024) >> 11;
    t26a = (t26 * 1138 + t21 * 1703 + 1024) >> 11;
    t22a = (-(t25 * 1138 + t22 * 1703) + 1024) >> 11;
    t25a = (t25 * 1703 - t22 * 1138 + 1024) >> 11;

    t16a = clip(t16 + t19);
    t17 = clip(t17a + t18a);
    t18 = clip(t17a - t18a);
    t19a = clip(t16 - t19);
    t20a = clip(t23 - t20);
    t21 = clip(t22a - t21a);
    t22 = clip(t22a + t21a);
    t23a = clip(t23 + t20);
    t24a = clip(t24 + t27);
    t25 = clip(t25a + t26a);
    t26 = clip(t25a - t26a);
    t27a = clip(t24 - t27);
    t28a = clip(t31 - t28);
    t29 = clip(t30a - t29a);
    t30 = clip(t30a + t29a);
    t31a = clip(t31 + t28);

    t18a = turn(t29, 1567, t18, -3784);
    t29a = turn(t29, 3784, t18, 1567);
    t19 = turn(t28a, 1567, t19a, -3784);
    t28 = turn(t28a, 3784, t19a, 1567);
    t20 = turn(t27a, -3784, t20a, -1567);
    t27 = turn(t27a, 1567, t20a, -3784);
    t21a = turn(t26, -3784, t21, -1567);
    t26a = turn(t26, 1567, t21, -3784);

    t16 = clip(t16a + t23a);
    t17a = clip(t17 + t22);
    t18 = clip(t18a + t21a);
    t19a = clip(t19 + t20);
    t20a = clip(t19 - t20);
    t21 = clip(t18a - t21a);
    t22a = clip(t17 - t22);
    t23 = clip(t16a - t23a);
    t24 = clip(t31a - t24a);
    t25a = clip(t30 - t25);
    t26 = clip(t29a - t26a);
    t27a = clip(t28 - t27);
    t28a = clip(t28 + t27);
    t29 = clip(t29a + t26a);
    t30a = clip(t30 + t25);
    t31 = clip(t31a + t24a);

    t20 = half(t27a - t20a);
    t27 = half(t27a + t20a);
    t21a = half(t26 - t21);
    t26a = half(t26 + t21);
    t22 = half(t25a - t22a);
    t25 = half(t25a + t22a);
    t23a = half(t24 - t23);
    t24a = half(t24 + t23);

    int even[16];
    for (int i = 0; i < 16; ++i) even[i] = c[2 * i * s];
    const int odd[16] = {t31, t30a, t29, t28a, t27, t26a, t25, t24a, t23a, t22, t21a, t20, t19a, t18, t17a, t16};
    for (int i = 0; i < 16; ++i) {
        c[i * s] = clip(even[i] + odd[i]);
        c[(31 - i) * s] = clip(even[i] - odd[i]);
    }
}

void adst4(int32_t* c, ptrdiff_t s, Clip) {
    const int in0 = c[0], in1 = c[s], in2 = c[2 * s], in3 = c[3 * s];
    c[0] = (1321 * in0 + 3803 * in2 + 2482 * in3 + 3344 * in1 + 2048) >> 12;
    c[s] = (2482 * in0 - 1321 * in2 - 3803 * in3 + 3344 * in1 + 2048) >> 12;
    c[2 * s] = (209 * (in0 - in2 + in3) + 128) >> 8;
    c[3 * s] = (3803 * in0 + 2482 * in2 - 1321 * in3 - 3344 * in1 + 2048) >> 12;
}

void adst8(int32_t* c, ptrdiff_t s, Clip clip) {
    const int in0 = c[0], in1 = c[s], in2 = c[2 * s], in3 = c[3 * s];
    const int in4 = c[4 * s], in5 = c[5 * s], in6 = c[6 * s], in7 = c[7 * s];

    const int t0a = turn(in7, 4076, in0, 401);
    const int t1a = turn(in7, 401, in0, -4076);
    const int t2a = turn(in5, 3612, in2, 1931);
    const int t3a = turn(in5, 1931, in2, -3612);
    int t4a = (1299 * in3 + 1583 * in4 + 1024) >> 11;
    int t5a = (1583 * in3 - 1299 * in4 + 1024) >> 11;
    int t6a = turn(in1, 1189, in6, 3920);
    int t7a = turn(in1, 3920, in6, -1189);

    const int t0 = clip(t0a + t4a);
    const int t1 = clip(t1a + t5a);
    int t2 = clip(t2a + t6a);
    int t3 = clip(t3a + t7a);
    const int t4 = clip(t0a - t4a);
    const int t5 = clip(t1a - t5a);
    int t6 = clip(t2a - t6a);
    int t7 = clip(t3a - t7a);

    t4a = turn(t4, 3784, t5, 1567);
    t5a = turn(t4, 1567, t5, -3784);
    t6a = turn(t7, 3784, t6, -1567);
    t7a = turn(t7, 1567, t6, 3784);

    c[0] = clip(t0 + t2);
    c[7 * s] = -clip(t1 + t3);
    t2 = clip(t0 - t2);
    t3 = clip(t1 - t3);
    c[s] = -clip(t4a + t6a);
    c[6 * s] = clip(t5a + t7a);
    t6 = clip(t4a - t6a);
    t7 = clip(t5a - t7a);

    c[3 * s] = -half(t2 + t3);
    c[4 * s] = half(t2 - t3);
    c[2 * s] = half(t6 + t7);
    c[5 * s] = -half(t6 - t7);
}

void adst16(int32_t* c, ptrdiff_t s, Clip clip) {
    int in[16];
    for (int i = 0; i < 16; ++i) in[i] = c[i * s];

    int t0 = turn(in[15], 4091, in[0], 201);
    int t1 = turn(in[15], 201, in[0], -4091);
    int t2 = turn(in[13], 3973, in[2], 995);
    int t3 = turn(in[13], 995, in[2], -3973);
    int t4 = turn(in[11], 3703, in[4], 1751);
    int t5 = turn(in[11], 1751, in[4], -3703);
    int t6 = (in[9] * 1645 + in[6] * 1220 + 1024) >> 11;
    int t7 = (in[9] * 1220 - in[6] * 1645 + 1024) >> 11;
    int t8 = turn(in[7], 2751, in[8], 3035);
    int t9 = turn(in[7], 3035, in[8], -2751);
    int t10 = turn(in[5], 2106, in[10], 3513);
    int t11 = turn(in[5], 3513, in[10], -2106);
    int t12 = turn(in[3], 1380, in[12], 3857);
    int t13 = turn(in[3], 3857, in[12], -1380);
    int t14 = turn(in[1], 601, in[14], 4052);
    int t15 = turn(in[1], 4052, in[14], -601);

    int t0a = clip(t0 + t8);
    int t1a = clip(t1 + t9);
    int t2a = clip(t2 + t10);
    int t3a = clip(t3 + t11);
    int t4a = clip(t4 + t12);
    int t5a = clip(t5 + t13);
    int t6a = clip(t6 + t14);
    int t7a = clip(t7 + t15);
    int t8a = clip(t0 - t8);
    int t9a = clip(t1 - t9);
    int t10a = clip(t2 - t10);
    int t11a = clip(t3 - t11);
    int t12a = clip(t4 - t12);
    int t13a = clip(t5 - t13);
    int t14a = clip(t6 - t14);
    int t15a = clip(t7 - t15);

    t8 = turn(t8a, 4017, t9a, 799);
    t9 = turn(t8a, 799, t9a, -4017);
    t10 = turn(t10a, 2276, t11a, 3406);
    t11 = turn(t10a, 3406, t11a, -2276);
    t12 = turn(t13a, 4017, t12a, -799);
    t13 = turn(t13a, 799, t12a, 4017);
    t14 = turn(t15a, 2276, t14a, -3406);
    t15 = turn(t15a, 3406, t14a, 2276);

    t0 = clip(t0a + t4a);
    t1 = clip(t1a + t5a);
    t2 = clip(t2a + t6a);
    t3 = clip(t3a + t7a);
    t4 = clip(t0a - t4a);
    t5 = clip(t1a - t5a);
    t6 = clip(t2a - t6a);
    t7 = clip(t3a - t7a);
    t8a = clip(t8 + t12);
    t9a = clip(t9 + t13);
    t10a = clip(t10 + t14);
    t11a = clip(t11 + t15);
    t12a = clip(t8 - t12);
    t13a = clip(t9 - t13);
    t14a = clip(t10 - t14);
    t15a = clip(t11 - t15);

    t4a = turn(t4, 3784, t5, 1567);
    t5a = turn(t4, 1567, t5, -3784);
    t6a = turn(t7, 3784, t6, -1567);
    t7a = turn(t7, 1567, t6, 3784);
    t12 = turn(t12a, 3784, t13a, 1567);
    t13 = turn(t12a, 1567, t13a, -3784);
    t14 = turn(t15a, 3784, t14a, -1567);
    t15 = turn(t15a, 1567, t14a, 3784);

    c[0] = clip(t0 + t2);
    c[15 * s] = -clip(t1 + t3);
    t2a = clip(t0 - t2);
    t3a = clip(t1 - t3);
    c[3 * s] = -clip(t4a + t6a);
    c[12 * s] = clip(t5a + t7a);
    t6 = clip(t4a - t6a);
    t7 = clip(t5a - t7a);
    c[s] = -clip(t8a + t10a);
    c[14 * s] = clip(t9a + t11a);
    t10 = clip(t8a - t10a);
    t11 = clip(t9a - t11a);
    c[2 * s] = clip(t12 + t14);
    c[13 * s] = -clip(t13 + t15);
    t14a = clip(t12 - t14);
    t15a = clip(t13 - t15);

    c[7 * s] = -half(t2a + t3a);
    c[8 * s] = half(t2a - t3a);
    c[4 * s] = half(t6 + t7);
    c[11 * s] = -half(t6 - t7);
    c[6 * s] = half(t10 + t11);
    c[9 * s] = -half(t10 - t11);
    c[5 * s] = -half(t14a + t15a);
    c[10 * s] = half(t14a - t15a);
}

void identity4(int32_t* c, ptrdiff_t s, Clip) {
    for (int i = 0; i < 4; ++i) c[i * s] += (c[i * s] * 1697 + 2048) >> 12;
}
void identity8(int32_t* c, ptrdiff_t s, Clip) {
    for (int i = 0; i < 8; ++i) c[i * s] *= 2;
}
void identity16(int32_t* c, ptrdiff_t s, Clip) {
    for (int i = 0; i < 16; ++i) c[i * s] = 2 * c[i * s] + ((c[i * s] * 1697 + 1024) >> 11);
}
void identity32(int32_t* c, ptrdiff_t s, Clip) {
    for (int i = 0; i < 32; ++i) c[i * s] *= 4;
}

using Line = void (*)(int32_t*, ptrdiff_t, Clip);
enum Kind { kDct, kAdst, kIdentity };
constexpr Line kLines[4][3] = {
    {dct4, adst4, identity4}, {dct8, adst8, identity8}, {dct16, adst16, identity16}, {dct32, dct32, identity32}};
constexpr int kRowShift[4] = {0, 1, 2, 2};

Kind verticalOf(TxType t) {
    return t == TxType::Identity ? kIdentity : (t == TxType::AdstDct || t == TxType::AdstAdst) ? kAdst : kDct;
}
Kind horizontalOf(TxType t) {
    return t == TxType::Identity ? kIdentity : (t == TxType::DctAdst || t == TxType::AdstAdst) ? kAdst : kDct;
}

// The transpose of one inverse line, scaled to undo it: entry [k * n + i] is
// what sample i gives coefficient k.
struct Forward {
    std::array<float, 32 * 32> m{};
    float energy = 0;   // of one coefficient of 1, in squared samples
};

Forward makeForward(int size, Kind kind) {
    const int n = 4 << size;
    const Clip open{-(1 << 30), 1 << 30};
    constexpr int kOne = 1 << 13;
    Forward f;
    double total = 0;
    for (int k = 0; k < n; ++k) {
        int32_t line[32] = {};
        line[k] = kOne;
        kLines[size][kind](line, 1, open);
        double sum = 0;
        for (int i = 0; i < n; ++i) sum += double(line[i]) * line[i];
        for (int i = 0; i < n; ++i) f.m[std::size_t(k * n + i)] = float(double(line[i]) * kOne / sum);
        total += sum / (double(kOne) * kOne);
    }
    f.energy = float(total / n);
    return f;
}

const Forward& forwardOf(int size, Kind kind) {
    static const std::array<std::array<Forward, 3>, 4> all = [] {
        std::array<std::array<Forward, 3>, 4> a;
        for (int s = 0; s < 4; ++s)
            for (int k = 0; k < 3; ++k) a[std::size_t(s)][std::size_t(k)] = makeForward(s, Kind(k));
        return a;
    }();
    return all[std::size_t(size)][std::size_t(kind)];
}

}  // namespace

void forwardTransform(const int16_t* residual, int stride, int size, TxType type, float* coefs) {
    const int n = 4 << size;
    const Forward& v = forwardOf(size, verticalOf(type));
    const Forward& h = forwardOf(size, horizontalOf(type));
    // Down the columns: row k of `mid` is vertical frequency k.
    float mid[32 * 32];
    std::fill_n(mid, n * n, 0.0f);
    for (int i = 0; i < n; ++i) {
        float line[32];
        for (int x = 0; x < n; ++x) line[x] = float(residual[i * stride + x]);
        for (int k = 0; k < n; ++k) {
            const float w = v.m[std::size_t(k * n + i)];
            if (w == 0) continue;
            float* to = mid + k * n;
            for (int x = 0; x < n; ++x) to[x] += w * line[x];
        }
    }
    // Then along the rows, leaving horizontal frequency x at coefs + x * n.
    float turned[32 * 32];
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) turned[x * n + y] = mid[y * n + x];
    const float scale = float(1 << (kRowShift[size] + 4));
    for (int k = 0; k < n; ++k) {
        float* to = coefs + k * n;
        std::fill_n(to, n, 0.0f);
        for (int i = 0; i < n; ++i) {
            const float w = h.m[std::size_t(k * n + i)] * scale;
            if (w == 0) continue;
            const float* from = turned + i * n;
            for (int y = 0; y < n; ++y) to[y] += w * from[y];
        }
    }
}

float coefErrorScale(int size, TxType type) {
    const float down = 1.0f / float(1 << (kRowShift[size] + 4));
    return forwardOf(size, verticalOf(type)).energy * forwardOf(size, horizontalOf(type)).energy * down * down;
}

void inverseTransformAdd(const int32_t* coefs, int size, TxType type, int lastX, int lastY, uint16_t* dst, int stride,
                         int bitDepth) {
    const int n = 4 << size;
    const int shift = kRowShift[size];
    const int rnd = (1 << shift) >> 1;
    const int rowTop = (1 << (bitDepth + 7)) - 1;
    const Clip row{-rowTop - 1, rowTop};
    const Clip col{-32768, 32767};
    const Line across = kLines[size][horizontalOf(type)];
    const Line down = kLines[size][verticalOf(type)];
    int32_t tmp[32 * 32];
    std::fill_n(tmp, n * n, 0);
    for (int y = 0; y <= lastY; ++y) {
        int32_t* line = tmp + y * n;
        for (int x = 0; x <= lastX; ++x) line[x] = coefs[x * n + y];
        across(line, 1, row);
        for (int x = 0; x < n; ++x) line[x] = col((line[x] + rnd) >> shift);
    }
    for (int x = 0; x < n; ++x) down(tmp + x, n, col);
    const int top = (1 << bitDepth) - 1;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x)
            dst[y * stride + x] = uint16_t(std::clamp(dst[y * stride + x] + ((tmp[y * n + x] + 8) >> 4), 0, top));
}

void forwardWht(const int16_t* residual, int stride, int32_t* levels) {
    int mid[16];
    const auto line = [](int o0, int o1, int o2, int o3, int& in0, int& in1, int& in2, int& in3) {
        const int t0 = o0 + o1;
        const int t2 = o3 - o2;
        const int t4 = (t0 - t2) >> 1;
        in3 = t4 - o1;
        in1 = t4 - o2;
        in0 = t0 - in1;
        in2 = t2 + in3;
    };
    for (int x = 0; x < 4; ++x)
        line(residual[x], residual[stride + x], residual[2 * stride + x], residual[3 * stride + x], mid[x], mid[4 + x],
             mid[8 + x], mid[12 + x]);
    for (int y = 0; y < 4; ++y) {
        const int* m = mid + y * 4;
        int out[4];
        line(m[0], m[1], m[2], m[3], out[0], out[1], out[2], out[3]);
        for (int x = 0; x < 4; ++x) levels[x * 4 + y] = out[x];
    }
}

}  // namespace bro::render::av1
