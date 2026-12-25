#pragma once

// Dense matrices in double precision (bro.linalg): products, factorisations and
// what is solved with them, eigenvalues, singular values, the exponential.
//
// Everything here is by columns: element (i, j) is a[i + j * ld]. Errors are
// Failure, a std::runtime_error that also says what kind it is and where.

#include "linalg/kernels.h"

#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace bro::linalg {

inline constexpr double kEps = 2.220446049250313e-16;

class Failure : public std::runtime_error {
public:
    /// kind: 'input', 'singular', 'indefinite', 'diverged'
    Failure(const char* kind, const std::string& why, Index at = -1) : std::runtime_error(why), kind(kind), at(at) {}
    const char* kind;
    Index at;  // the row, column or unknown, or -1
};

struct Dense {
    Index m = 0, n = 0;
    std::vector<double> a;
    Dense() = default;
    Dense(Index m, Index n) : m(m), n(n), a(static_cast<size_t>(m * n)) {}
    double* col(Index j) { return a.data() + j * m; }
    const double* col(Index j) const { return a.data() + j * m; }
    double& operator()(Index i, Index j) { return a[static_cast<size_t>(i + j * m)]; }
    double operator()(Index i, Index j) const { return a[static_cast<size_t>(i + j * m)]; }
    static Dense identity(Index n);
};

/// How far a result can be relied on.
struct Trust {
    double residual = 0;       // |b - A x| / |b|
    double backwardError = 0;  // the least relative change of A and b that makes x exact
    double condition = 0;      // an estimate, in the 1-norm; 0 when it was not made
    double digits = 0;         // figures of x that stand
    bool ok = false;
    std::string why;           // when it is not ok
};
/// Fills in digits, ok and why from the others.
void judge(Trust& t);

// ---- products (blas.cpp) ---------------------------------------------------------------

/// A matrix with any steps from row to row (rs) and column to column (cs), so
/// that a transposed one is the same numbers with the two exchanged.
struct In {
    const double* a;
    Index rs, cs;
    In t() const { return {a, cs, rs}; }
};
struct Out {
    double* a;
    Index rs, cs;
    Out t() const { return {a, cs, rs}; }
    operator In() const { return {a, rs, cs}; }
};
/// C += alpha A B, with A m by k and B k by n. C has a step of 1 one way or the
/// other. With `lower`, what is above C's diagonal may be anything afterwards.
/// On every core when it is large.
void gemm(Index m, Index n, Index k, double alpha, In a, In b, Out c, bool lower = false);
/// Solves T X = B in place, T n by n triangular, B n by k with a step of 1 one way.
void trsm(bool lower, bool unit, Index n, Index k, In t, Out b);
/// y = A x (added to nothing), A m by n by columns.
void gemv(Index m, Index n, const double* a, Index ld, const double* x, double* y);
/// y = A' x
void gemvT(Index m, Index n, const double* a, Index ld, const double* x, double* y);
double norm2(Index n, const double* x);
double norm1(const Dense& a);

/// The 1-norm of an inverse known only by solving with it (Higham and Tisseur's
/// method, with one vector). Seldom off by more than a factor of 3.
using Solve = std::function<void(double*)>;
double inverseNorm1(Index n, const Solve& solve, const Solve& solveT);

// ---- factorisations (factor.cpp, qr.cpp) ---------------------------------------------------

/// In place, P A = L U; pivot[k] is the row k was exchanged with. The first column
/// without a pivot, or -1.
Index luInPlace(Index m, Index n, double* a, Index ld, Index* pivot);
/// The lower half of A in place, A = L L'. The first column that is not positive
/// definite, or -1. The upper half is not read, and may be anything afterwards.
Index choleskyInPlace(Index n, double* a, Index ld);

/// A square matrix factored, and kept, so that answers can be checked.
class Factor {
public:
    virtual ~Factor() = default;
    Index n = 0;
    virtual const char* method() const = 0;
    /// Overwrites b with the solution, without a check.
    virtual void apply(double* b) const = 0;
    virtual void applyT(double* b) const { apply(b); }
    /// out = A x and |A| |x| in `size`.
    virtual void product(const double* x, double* out, double* size) const = 0;
    virtual void productT(const double* x, double* out, double* size) const { product(x, out, size); }
    virtual double norm() const = 0;  // the 1-norm of A
    double condition() const;         // estimated once

    /// Solves for each column of B (n by k), refined while that helps, with the
    /// worst column's trust.
    Trust solve(const double* b, double* x, Index k, bool transposed = false) const;

protected:
    void valuesChanged() { condition_ = -1; }

private:
    mutable std::mutex once_;  // two threads may ask at the same time
    mutable double condition_ = -1;
};

class DenseFactor : public Factor {
public:
    Dense a;  // the matrix itself
    void product(const double* x, double* out, double* size) const override;
    void productT(const double* x, double* out, double* size) const override;
    double norm() const override { return norm1(a); }
};

class DenseLU : public DenseFactor {
public:
    explicit DenseLU(Dense matrix);  // Failure 'singular'
    const char* method() const override { return "lu"; }
    void apply(double* b) const override;
    void applyT(double* b) const override;
    /// As sign and the natural logarithm of its size, which does not overflow.
    void determinant(double& sign, double& logSize) const;
    Dense f;
    std::vector<Index> pivot;
};
class DenseCholesky : public DenseFactor {
public:
    explicit DenseCholesky(Dense matrix);  // Failure 'indefinite'
    const char* method() const override { return "cholesky"; }
    void apply(double* b) const override;
    double logDeterminant() const;
    Dense f;
};
/// P A P' = L D L' of a symmetric matrix that need not be definite, D in blocks of
/// one and two (Bunch and Kaufman).
class DenseLDLT : public DenseFactor {
public:
    explicit DenseLDLT(Dense matrix);  // Failure 'singular'
    const char* method() const override { return "ldlt"; }
    void apply(double* b) const override;
    /// How many eigenvalues of A are above and below zero.
    void inertia(Index& positive, Index& negative) const;
    Dense f;
    std::vector<Index> pivot;  // of a block of two, both are ~row
};

/// A P = Q R by Householder's reflections. With pivoting the diagonal of R falls,
/// and shows the rank.
class DenseQR {
public:
    DenseQR(Dense matrix, bool pivoting);
    Index m, n, rank;
    Dense f;                    // R above, the reflections below the diagonal
    std::vector<double> tau;
    std::vector<Index> order;   // column k of A P is column order[k] of A
    void applyQ(double* b, Index k) const;   // B (m by k) := Q B
    void applyQt(double* b, Index k) const;  // B := Q' B
    Dense q() const;  // m by min(m, n)
    Dense r() const;  // min(m, n) by n
};

struct LeastSquares {
    Dense x;
    Index rank = 0;
    std::vector<double> residuals;  // |b - A x| for each column of B
    Trust trust;                    // its residual is |A'(b - A x)| / (|A| |b - A x|), 0 at a true least
};
/// The x of least |A x - B|, and of those the shortest.
LeastSquares leastSquares(const Dense& a, const Dense& b, double tolerance = -1);

// ---- eigenvalues and singular values (eigen.cpp, eigen_general.cpp, svd.cpp) -----------------

struct SymmetricEigen {
    std::vector<double> values;  // rising
    Dense vectors;               // orthonormal, a column for each; empty when not asked for
    double residual = 0;         // the largest |A v - w v| / |A|
};
/// Reads the lower half.
SymmetricEigen eigenSymmetric(const Dense& a, bool vectors = true);
/// Of a symmetric tridiagonal matrix, d its diagonal and e[i] beside d[i] and d[i + 1].
/// z's columns are turned along when it is not null.
void tridiagonalEigen(std::vector<double>& d, std::vector<double>& e, Dense* z);

struct GeneralEigen {
    std::vector<double> re, im;  // conjugates beside each other, the positive imaginary part first
    /// Of length 1. For a real value column j is its vector; for a pair j, j + 1
    /// they are the real and imaginary part of the first one's.
    Dense vectors;
    double residual = 0;
};
GeneralEigen eigenGeneral(const Dense& a, bool vectors = true);

struct SVD {
    Dense u;                // m by min(m, n)
    std::vector<double> s;  // falling
    Dense v;                // n by min(m, n)
    double residual = 0;    // |A - U S V'| / |A|
};
SVD svd(const Dense& a, bool vectors = true);

/// e^A (Higham's scaling and squaring).
Dense expm(const Dense& a);

}  // namespace bro::linalg
