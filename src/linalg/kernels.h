#pragma once

// The innermost loops of bro::linalg, picked once for the processor it runs on:
// AVX2 with FMA where there is one, NEON on ARM64, plain C++ otherwise.

#include <cstddef>

namespace bro::linalg {

using Index = std::ptrdiff_t;

struct Kernels {
    const char* name;
    /// The tile gemm() writes at a time: mr rows by nr columns.
    Index mr, nr;
    /// C += A B for one tile. A is k columns of mr numbers, B k rows of nr, both
    /// packed one after another; C is by columns, ldc apart.
    void (*tile)(Index k, const double* a, const double* b, double* c, Index ldc);
    double (*dot)(Index n, const double* x, const double* y);
    /// y += a x
    void (*axpy)(Index n, double a, const double* x, double* y);
    /// (x, y) := (c x + s y, c y - s x)
    void (*rotate)(Index n, double c, double s, double* x, double* y);
};

const Kernels& kernels();
/// The plain C++ ones, for tests against the others.
const Kernels& plainKernels();

inline double dot(Index n, const double* x, const double* y) { return kernels().dot(n, x, y); }
inline void axpy(Index n, double a, const double* x, double* y) { kernels().axpy(n, a, x, y); }

}  // namespace bro::linalg
