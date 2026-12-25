// Fuzz harness for bro.linalg: matrices with the numbers and patterns that
// break solvers (empty, singular, of all sizes, not finite), through every
// factorisation and iteration.

#include "fuzz_driver.h"

#include "linalg/dense.h"
#include "linalg/sparse.h"

#include <algorithm>
#include <limits>
#include <string>
#include <vector>

using namespace bro::linalg;

namespace {

struct Input {
    const uint8_t* at;
    const uint8_t* end;
    uint8_t byte() { return at < end ? *at++ : 0; }
    double number() {
        const uint8_t b = byte();
        constexpr double kOdd[] = {0, -0.0, 1, -1, 1e-320, 1e-200, 1e200, 1.7e308, 1e-16, 0.5,
                                   std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()};
        if (b < std::size(kOdd)) return kOdd[b];
        return (b - 128) / 8.0;
    }
};

template <typename F>
void attempt(F f) {
    try {
        f();
    } catch (const std::exception&) {   // a refusal
    }
}

void dense(Input& in, Index m, Index n) {
    Dense a(m, n), b(m, 2);
    for (double& v : a.a) v = in.number();
    for (double& v : b.a) v = in.number();
    attempt([&] { (void)leastSquares(a, b); });
    attempt([&] { (void)svd(a); });
    if (m != n) return;
    attempt([&] { (void)eigenSymmetric(a); });
    attempt([&] { (void)eigenGeneral(a); });
    attempt([&] { (void)expm(a); });
}

void sparse(Input& in, Index m, Index n) {
    std::vector<int32_t> row, col;
    std::vector<double> value;
    const Index count = in.byte();
    const bool symmetric = m == n && (in.byte() & 1);
    for (Index k = 0; k < count && in.at < in.end; ++k) {
        const int32_t i = static_cast<int32_t>(in.byte() % m), j = static_cast<int32_t>(in.byte() % n);
        const double v = in.number();
        row.push_back(i), col.push_back(j), value.push_back(v);
        if (symmetric && i != j) row.push_back(j), col.push_back(i), value.push_back(v);
    }
    Sparse a;
    bool made = false;
    attempt([&] {
        a = fromTriplets(m, n, row.data(), col.data(), value.data(), static_cast<Index>(value.size()));
        made = true;
    });
    if (!made) return;
    std::vector<double> b(static_cast<size_t>(m)), x(static_cast<size_t>(std::max(m, n))), lo(static_cast<size_t>(n)), hi(static_cast<size_t>(n));
    for (double& v : b) v = in.number();
    for (size_t j = 0; j < lo.size(); ++j) {
        lo[j] = in.number(), hi[j] = in.number();
        if (hi[j] < lo[j]) std::swap(lo[j], hi[j]);
    }
    attempt([&] { (void)product(transpose(a), a); });
    attempt([&] {
        Dense rhs(m, 1);
        std::copy(b.begin(), b.end(), rhs.a.begin());
        (void)sparseLeastSquares(a, rhs);
    });
    BoundedOptions bounds;
    bounds.most = 30;
    attempt([&] { (void)boundedLeastSquares(a, b.data(), lo.data(), hi.data(), bounds); });
    if (m != n) return;
    attempt([&] { (void)SparseLU(a).solve(b.data(), x.data(), 1); });
    attempt([&] { (void)SparseCholesky(wholeSymmetric(a, "a")).solve(b.data(), x.data(), 1); });
    for (const char* kind : {"jacobi", "ic", "ilu", "amg"}) {
        attempt([&] {
            const auto p = makePreconditioner(kind, a);
            for (const char* method : {"cg", "minres", "gmres", "bicgstab"}) {
                IterativeOptions o;
                o.method = method;
                o.most = 20;
                attempt([&] { (void)iterate(a, b.data(), nullptr, p.get(), o); });
            }
        });
    }
    for (const char* which : {"smallest", "largest", "near"}) {
        EigenOptions o;
        o.count = 1 + n / 3;
        o.which = which;
        o.most = 10;
        attempt([&] { (void)eigenPairs(a, nullptr, nullptr, o); });
        o.method = "lobpcg";
        attempt([&] { (void)eigenPairs(a, nullptr, nullptr, o); });
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size < 4 || size > 4096) return 0;
    Input in{data, data + size};
    const uint8_t kind = in.byte();
    const Index m = 1 + in.byte() % 24, n = (kind & 2) ? m : 1 + in.byte() % 24;
    if (kind & 1) dense(in, m, n);
    else sparse(in, m, n);
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    using bro::fuzz::lit;
    const std::vector<std::string> seeds = {
        lit("\x03\x02\x90\x88\x88\x90\x80\x98\x90\x91\x92\x93"),
        lit("\x02\x03\x09\x01\x00\x00\xa0\x01\x01\xa0\x02\x02\xa0\x03\x03\xa0\x00\x01\x78\x01\x02\x78\x02\x03\x78\x90\x91\x92\x93"),
        lit("\x01\x05\x03\x90\x20\x30\x40\x50\x60\x70\x80\x90\xa0\xb0\xc0\xd0\xe0\xf0"),
    };
    return bro::fuzz::runStandalone("bro_fuzz_linalg", argc, argv, seeds, 3000, 512);
}
#endif
