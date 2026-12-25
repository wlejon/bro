#pragma once

// Sparse matrices in double precision (bro.linalg), by compressed columns: column
// j's rows are i[p[j]] .. i[p[j + 1] - 1], rising, with the values x beside them.
// The same three arrays read as rows are the transposed matrix.

#include "linalg/dense.h"

#include <cstdint>
#include <memory>

namespace bro::linalg {

/// A matrix somewhere else.
struct Csc {
    Index m = 0, n = 0;
    const int32_t* p = nullptr;
    const int32_t* i = nullptr;
    const double* x = nullptr;
    Index count() const { return n ? p[n] : 0; }
};

struct Sparse {
    Index m = 0, n = 0;
    std::vector<int32_t> p{0}, i;
    std::vector<double> x;
    Csc view() const { return {m, n, p.data(), i.data(), x.data()}; }
    operator Csc() const { return view(); }
};

// ---- the matrix (sparse.cpp) ---------------------------------------------------------

/// Failure 'input' unless the arrays (pn, in and xn long) make a matrix.
void checkPattern(const Csc& a, Index pn, Index in, Index xn);
/// Entries of one place are added up.
Sparse fromTriplets(Index m, Index n, const int32_t* row, const int32_t* col, const double* value, Index count);
Sparse copyOf(const Csc& a);
Sparse transpose(const Csc& a);
/// a + s b
Sparse add(const Csc& a, const Csc& b, double s);
Sparse product(const Csc& a, const Csc& b);
/// y = A x, and y = A' x, the second on every core.
void multiply(const Csc& a, const double* x, double* y);
void multiplyT(const Csc& a, const double* x, double* y);
double norm1(const Csc& a);
/// A symmetric matrix given whole, or as the half on and above, or on and below,
/// its diagonal: whole. Failure 'input' when it is whole and not symmetric.
Sparse wholeSymmetric(const Csc& a, const char* what);

// ---- ordering (order.cpp) ----------------------------------------------------------------

/// An order of elimination that keeps the factors of a symmetric pattern sparse:
/// approximate minimum degree. order[k] is what goes k-th. The pattern may hold the
/// diagonal; both halves must be there.
std::vector<int32_t> minimumDegree(Index n, const int32_t* p, const int32_t* i);
/// The pattern of A + A', or of A' A, without values. Rows of A that are nearly full
/// are left out of the second.
Sparse symmetricPattern(const Csc& a, bool normal);

// ---- Cholesky (sparse_cholesky.cpp) --------------------------------------------------------

/// What the factor of a pattern looks like: worked out once, for any values.
struct CholeskyPlan {
    Index n = 0;
    std::vector<int32_t> p, i;        // the pattern it is for (whole)
    std::vector<int32_t> order, at;   // order[k] goes k-th; at is the other way round
    // Supernodes: columns with the same rows below them, kept as one dense block.
    std::vector<int32_t> first;       // its first column; one more at the end
    std::vector<int32_t> parent;      // -1 for a root
    std::vector<int64_t> rowAt;       // its rows, its own columns among them
    std::vector<int32_t> rows;
    std::vector<int32_t> into;        // where each row is in the parent's rows, or -1
    std::vector<int64_t> blockAt;     // its block in the factor
    std::vector<int64_t> entry;       // where entry q of the matrix goes, or -1
    std::vector<std::vector<int32_t>> children;
    std::vector<std::vector<int32_t>> levels;  // those of one level need nothing of each other
    int64_t entries = 0;              // of the factor
    double work = 0;                  // multiplications, about

    Index supernodes() const { return static_cast<Index>(parent.size()); }
};
std::shared_ptr<const CholeskyPlan> planCholesky(const Sparse& whole);

class SparseCholesky : public Factor {
public:
    /// With a plan of the same pattern only the numbers are worked out.
    explicit SparseCholesky(Sparse whole, std::shared_ptr<const CholeskyPlan> plan = nullptr);
    const char* method() const override { return "cholesky"; }
    void apply(double* b) const override;
    void product(const double* x, double* out, double* size) const override;
    double norm() const override { return norm1(a.view()); }
    /// New values on the same pattern; false when the pattern is another.
    bool refactor(Sparse whole);
    double logDeterminant() const;
    Sparse a;
    std::shared_ptr<const CholeskyPlan> plan;
    std::vector<double> l;

private:
    void factor();
};

// ---- LU (sparse_lu.cpp) ----------------------------------------------------------------------

class SparseLU : public Factor {
public:
    /// The pivot is the diagonal while that is at least `threshold` times the
    /// column's largest, which keeps to the order chosen for sparsity.
    explicit SparseLU(Sparse matrix, double threshold = 0.1);
    const char* method() const override { return "lu"; }
    void apply(double* b) const override;
    void applyT(double* b) const override;
    void product(const double* x, double* out, double* size) const override;
    void productT(const double* x, double* out, double* size) const override;
    double norm() const override { return norm1(a.view()); }
    /// New values, with the old pivots while those stay good (`kept`), else anew.
    /// False when the pattern is another.
    bool refactor(Sparse matrix);
    Index entries() const { return static_cast<Index>(li_.size() + ui_.size()); }
    Sparse a;
    bool kept = false;

private:
    void rowScale();
    void factor();
    bool sameSteps();
    double threshold_;
    std::vector<int32_t> order_, place_;     // column k is order_[k]; row r is the place_[r]-th pivot
    std::vector<double> scale_;              // each row by its largest
    std::vector<int64_t> lp_, up_;
    std::vector<int32_t> li_, ui_;           // L's diagonal comes first, U's last
    std::vector<double> lx_, ux_;
};

/// The least |A x - b| for tall sparse A of full rank, by LU of the system that
/// holds x and the residual together. Its trust is as leastSquares'.
LeastSquares sparseLeastSquares(const Csc& a, const Dense& b);

// ---- least squares within bounds (bounded.cpp) ---------------------------------------------------

struct BoundedOptions {
    double damp = 0;          // adds |damp x|^2
    double tolerance = 1e-9;  // of the optimality
    Index most = 0;           // steps; 0: 200
};
struct BoundedLeastSquares {
    std::vector<double> x;
    double residual = 0;          // |A x - b|
    double optimality = 0;        // how far a step down the slope would still go, beside |b|, with columns of length 1
    std::vector<int32_t> active;  // -1 at the lower bound, 1 at the upper, 0 between
    Index iterations = 0;
    bool converged = false;
    bool polished = false;        // the free unknowns were solved for by themselves
};
/// The x of least |A x - b|^2 + |damp x|^2 with lo <= x <= hi, for sparse A of any shape
/// and rank. The bounds may be infinite.
BoundedLeastSquares boundedLeastSquares(const Csc& a, const double* b, const double* lo, const double* hi, const BoundedOptions& o);

// ---- iterative (precondition.cpp, krylov.cpp)----------------------------------------------------

class Preconditioner {
public:
    virtual ~Preconditioner() = default;
    virtual const char* name() const = 0;
    /// z = M^-1 r
    virtual void apply(const double* r, double* z) const = 0;
    Index n = 0;
};
/// 'jacobi', 'ilu', 'ic' or 'amg'. IC and AMG are for symmetric matrices with
/// positive eigenvalues.
std::shared_ptr<Preconditioner> makePreconditioner(const std::string& kind, const Csc& a);

struct IterativeOptions {
    std::string method = "cg";  // 'cg', 'minres', 'gmres', 'bicgstab'
    double tolerance = 1e-10;   // of |b - A x| / |b|
    Index most = 0;             // steps; 0: ten times the size of the matrix, at most 100,000
    Index restart = 50;         // gmres
};
struct IterativeResult {
    std::vector<double> x;
    Trust trust;                  // digits is -1 where nothing is known of the condition
    Index iterations = 0;
    bool converged = false;
    std::vector<double> history;  // of the residual, as the method reckons it
};
/// x0 may be null.
IterativeResult iterate(const Csc& a, const double* b, const double* x0, const Preconditioner* m, const IterativeOptions& o);

// ---- a few eigenpairs (sparse_eigen.cpp) -----------------------------------------------------------

struct EigenOptions {
    Index count = 6;
    std::string which = "smallest";  // 'smallest', 'largest' or 'near'
    double near = 0;
    std::string method = "lanczos";  // or 'lobpcg'
    double tolerance = 1e-9;
    Index most = 300;                // restarts, or steps of lobpcg
    uint64_t seed = 1;
};
struct EigenPairs {
    std::vector<double> values;     // rising
    Dense vectors;                  // v' B v = 1
    std::vector<double> residuals;  // |A v - w B v| / (|A| |v| + |w| |B v|)
    Index iterations = 0;
    bool converged = false;
};
/// A v = w B v for symmetric A, and B symmetric with positive eigenvalues, or empty
/// for the identity. Lanczos goes by a factorisation for 'smallest' and 'near';
/// lobpcg needs none, and takes a preconditioner. For Lanczos's 'smallest' and 'near'
/// some of B's eigenvalues may be zero: what has no mass has no eigenvalue, and there
/// can be fewer pairs than were asked for.
EigenPairs eigenPairs(const Csc& a, const Csc* b, const Preconditioner* m, const EigenOptions& o);

}  // namespace bro::linalg
