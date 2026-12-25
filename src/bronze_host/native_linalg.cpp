// bro.linalg for script. Every native takes `async` first and does its work either at
// once, on the numbers where they are, or on a thread of the solver pool with the
// buffers held in place; then it gives a promise. What fails is an answer
// { error, kind, at }, which js/linalg.js throws, the same either way.
//
// Matrices come and go by rows. src/linalg goes by columns.

#include "bronze_host/native_linalg.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_solve.h"
#include "bronze_host/host_values.h"
#include "linalg/sparse.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <shared_mutex>

extern "C" void bro_linalg_main();

namespace bro::bronze_host {

namespace la = bro::linalg;
using la::Csc;
using la::Dense;
using la::Failure;
using la::Index;
using la::Sparse;

namespace {

HostClass g_factorClass, g_preconditionerClass;

using Build = std::function<Value()>;
using Work = std::function<Build()>;

// ---- arguments ----------------------------------------------------------------------------

struct Numbers {
    const double* d = nullptr;
    size_t n = 0;
    std::shared_ptr<void> hold;  // of work on another thread
};
struct Integers {
    const int32_t* d = nullptr;
    size_t n = 0;
    std::shared_ptr<std::vector<int32_t>> hold;
};
struct Matrix {  // sparse
    Index m = 0, n = 0;
    Integers p, i;
    Numbers x;
    bool given = false;

    /// Of what the arrays say only this is certain to lie inside them.
    Csc checked() const {
        const Csc a{m, n, p.d, i.d, x.d};
        la::checkPattern(a, static_cast<Index>(p.n), static_cast<Index>(i.n), static_cast<Index>(x.n));
        return a;
    }
};

class Args {
public:
    explicit Args(std::span<const Value> a) : a_(a), async(boolAt(a, 0)), copy_(async) {
        // Another worker could change the indices of a shared buffer after they were
        // checked. (Asked before any pointer is taken: asking may allocate.)
        for (const Value& v : a)
            if (ev::isTypedArray(v) && ev::isSharedArrayBuffer(ev::typedArrayBuffer(v))) copy_ = true;
    }
    Value value(size_t i) const { return argAt(a_, i); }
    bool has(size_t i) const { return hasArg(a_, i) && !ev::isNull(a_[i]); }
    bool flag(size_t i) const { return boolAt(a_, i); }
    double number(size_t i) const { return numAt(a_, i); }
    std::string text(size_t i) const { return has(i) && ev::isString(a_[i]) ? ev::toUtf8(a_[i]) : std::string(); }
    Index size(size_t i) const {
        const double d = numAt(a_, i);
        if (!(d >= 0 && d <= 2e9)) ev::throwRangeError("bro.linalg: a size of " + std::to_string(d));
        return static_cast<Index>(d);
    }
    Numbers numbers(size_t i) const {
        Numbers out;
        if (!has(i)) return out;
        const auto t = ev::typedArrayInfo(a_[i]);
        if (!t && ev::isTypedArray(a_[i])) return out;  // an empty one
        if (!t || t.elementKind != ev::elements::Float64) ev::throwTypeError("bro.linalg: a Float64Array is needed");
        out.d = reinterpret_cast<const double*>(t.data), out.n = t.elementCount;
        if (!async) return out;
        if (const auto e = ev::externalizeArrayBuffer(a_[i]); e && e.store) {
            out.d = reinterpret_cast<const double*>(e.data);
            out.hold = std::shared_ptr<void>(e.store, [](void* s) { ev::releaseExternalStore(s); });
        } else {
            const auto now = ev::typedArrayInfo(a_[i]);
            auto own = std::make_shared<std::vector<double>>(now.elementCount);
            if (now.elementCount) std::memcpy(own->data(), now.data, now.elementCount * 8);
            out.d = own->data();
            out.hold = own;
        }
        return out;
    }
    Integers integers(size_t i) const {
        const auto t = ev::typedArrayInfo(value(i));
        if (!t && ev::isTypedArray(value(i))) return {};
        if (!t || t.elementKind != ev::elements::Int32) ev::throwTypeError("bro.linalg: an Int32Array is needed");
        Integers out{reinterpret_cast<const int32_t*>(t.data), t.elementCount, nullptr};
        if (copy_) {
            out.hold = std::make_shared<std::vector<int32_t>>(out.d, out.d + out.n);
            out.d = out.hold->data();
        }
        return out;
    }
    /// Five arguments: rows, columns, p, i, x.
    Matrix sparse(size_t i) const {
        if (!has(i)) return {};
        return {size(i), size(i + 1), integers(i + 2), integers(i + 3), numbers(i + 4), true};
    }

private:
    std::span<const Value> a_;

public:
    const bool async;

private:
    bool copy_;
};

void fits(const Numbers& v, Index m, Index n) {
    if (static_cast<double>(m) * static_cast<double>(n) != static_cast<double>(v.n))
        throw Failure("input", "a matrix of " + std::to_string(m) + " by " + std::to_string(n) + " needs " + std::to_string(static_cast<double>(m) * static_cast<double>(n)) + " numbers, not " + std::to_string(v.n));
}
/// By rows in, by columns out.
Dense columnsOf(const Numbers& v, Index m, Index n) {
    fits(v, m, n);
    Dense a(m, n);
    constexpr Index kSide = 32;
    for (Index i0 = 0; i0 < m; i0 += kSide)
        for (Index j0 = 0; j0 < n; j0 += kSide)
            for (Index i = i0; i < std::min(m, i0 + kSide); ++i)
                for (Index j = j0; j < std::min(n, j0 + kSide); ++j) {
                    const double x = a(i, j) = v.d[i * n + j];
                    if (!std::isfinite(x)) throw Failure("input", "entry (" + std::to_string(i) + ", " + std::to_string(j) + ") is not a finite number", i);
                }
    return a;
}
std::vector<double> rowsOf(const Dense& a) {
    std::vector<double> v(a.a.size());
    constexpr Index kSide = 32;
    for (Index j0 = 0; j0 < a.n; j0 += kSide)
        for (Index i0 = 0; i0 < a.m; i0 += kSide)
            for (Index j = j0; j < std::min(a.n, j0 + kSide); ++j)
                for (Index i = i0; i < std::min(a.m, i0 + kSide); ++i) v[static_cast<size_t>(i * a.n + j)] = a(i, j);
    return v;
}
void limited(Index m, Index n) {
    if (static_cast<double>(m) * static_cast<double>(n) * 8 > static_cast<double>(ev::kMaxArrayBufferBytes))
        throw Failure("input", "a dense matrix of " + std::to_string(m) + " by " + std::to_string(n) + " is larger than an array may be (2 GB)");
}
bool symmetric(const Dense& a) {
    if (a.m != a.n) return false;
    double most = 0;
    for (const double v : a.a) most = std::max(most, std::fabs(v));
    for (Index j = 0; j < a.n; ++j)
        for (Index i = j + 1; i < a.m; ++i)
            if (std::fabs(a(i, j) - a(j, i)) > 1e-12 * most) return false;
    return true;
}

// ---- answers ----------------------------------------------------------------------------------

Value numbersOut(std::vector<double> v) {
    if (v.size() < 512) {
        const Value out = ev::createTypedArray(ev::elements::Float64, static_cast<uint32_t>(v.size()));
        if (!v.empty()) ev::fillTypedArray(out, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(v.data()), v.size() * 8));
        return out;
    }
    if (v.size() * 8 > ev::kMaxArrayBufferBytes) ev::throwRangeError("bro.linalg: the answer is larger than an array may be (2 GB)");
    auto* const own = new std::vector<double>(std::move(v));
    const auto n = static_cast<uint32_t>(own->size());
    const Value buffer = ev::createExternalArrayBuffer(reinterpret_cast<uint8_t*>(own->data()), n * 8, [](void* o, uint8_t*) { delete static_cast<std::vector<double>*>(o); }, own);
    return ev::createTypedArrayView(ev::elements::Float64, buffer, 0, n);
}
Value sparseOut(Sparse& a) {
    ObjectBuilder o;
    o.set("rows", static_cast<double>(a.m)), o.set("cols", static_cast<double>(a.n));
    o.set("p", makeInt32Array(a.p)), o.set("i", makeInt32Array(a.i)), o.set("x", numbersOut(std::move(a.x)));
    return o.get();
}
Value trustOut(const la::Trust& t) {
    ObjectBuilder o;
    o.set("ok", t.ok);
    o.set("residual", t.residual), o.set("backwardError", t.backwardError);
    o.set("condition", t.condition > 0 ? ev::fromDouble(t.condition) : ev::null());
    o.set("digits", t.digits >= 0 ? ev::fromDouble(t.digits) : ev::null());
    o.set("why", t.why);
    return o.get();
}
Build failed(std::string why, std::string kind, Index at) {
    return [why = std::move(why), kind = std::move(kind), at] {
        ObjectBuilder o;
        o.set("error", why), o.set("kind", kind), o.set("at", static_cast<double>(at));
        return o.get();
    };
}

Value launch(const Args& a, Work work) {
    auto safe = [work = std::move(work)]() -> Build {
        try {
            return work();
        } catch (const Failure& e) {
            return failed(e.what(), e.kind, e.at);
        } catch (const std::bad_alloc&) {
            return failed("there is not enough memory", "memory", -1);
        } catch (const std::exception& e) {
            return failed(e.what(), "input", -1);
        }
    };
    if (!a.async) return safe()();
    return launchCustomSolveAsync([safe = std::move(safe)]() -> AsyncResultBuilder {
        return [build = safe()](std::string&) { return build(); };
    });
}
/// An answer made by the work, kept till script gets it.
template <class T, class F>
Build answer(T value, F&& say) {
    return [own = std::make_shared<T>(std::move(value)), say = std::forward<F>(say)] { return say(*own); };
}
Build matrixAnswer(const Dense& a) {
    limited(a.m, a.n);
    return answer(rowsOf(a), [](std::vector<double>& v) { return numbersOut(std::move(v)); });
}

// ---- dense -----------------------------------------------------------------------------------------

// gemm(async, m, n, A, transposed, m, n, B, transposed)
Value gemmFn(Value, std::span<const Value> v) {
    const Args a(v);
    const Index am = a.size(1), an = a.size(2), bm = a.size(5), bn = a.size(6);
    return launch(a, [=, A = a.numbers(3), B = a.numbers(7), ta = a.flag(4), tb = a.flag(8)]() -> Build {
        fits(A, am, an), fits(B, bm, bn);
        const la::In x{A.d, an, 1}, y{B.d, bn, 1};
        const Index m = ta ? an : am, k = ta ? am : an, k2 = tb ? bn : bm, n = tb ? bm : bn;
        if (k != k2) throw Failure("input", "multiply: " + std::to_string(m) + " by " + std::to_string(k) + " and " + std::to_string(k2) + " by " + std::to_string(n) + " do not fit");
        limited(m, n);
        std::vector<double> c(static_cast<size_t>(m * n));
        la::gemm(m, n, k, 1, ta ? x.t() : x, tb ? y.t() : y, {c.data(), n, 1});
        return answer(std::move(c), [](std::vector<double>& r) { return numbersOut(std::move(r)); });
    });
}

struct QRAnswer {
    std::vector<double> q, r;
    std::vector<int32_t> order;
    Index rank;
};
// qr(async, m, n, A, pivoting)
Value qrFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [m = a.size(1), n = a.size(2), A = a.numbers(3), pivoting = a.flag(4)]() -> Build {
        const la::DenseQR f(columnsOf(A, m, n), pivoting);
        QRAnswer out{rowsOf(f.q()), rowsOf(f.r()), {f.order.begin(), f.order.end()}, f.rank};
        return answer(std::move(out), [](QRAnswer& r) {
            ObjectBuilder o;
            o.set("q", numbersOut(std::move(r.q))), o.set("r", numbersOut(std::move(r.r)));
            o.set("order", makeInt32Array(r.order)), o.set("rank", static_cast<double>(r.rank));
            return o.get();
        });
    });
}

Value leastOut(la::LeastSquares& r) {
    ObjectBuilder o;
    o.set("x", numbersOut(rowsOf(r.x)));
    o.set("rank", static_cast<double>(r.rank));
    o.set("residuals", numbersOut(std::move(r.residuals)));
    o.set("trust", trustOut(r.trust));
    return o.get();
}
// leastSquares(async, m, n, A, k, B, tolerance)
Value leastFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [m = a.size(1), n = a.size(2), A = a.numbers(3), k = a.size(4), B = a.numbers(5), tolerance = a.has(6) ? a.number(6) : -1.0]() -> Build {
        return answer(la::leastSquares(columnsOf(A, m, n), columnsOf(B, m, k), tolerance), leastOut);
    });
}
// sparseLeast(async, rows, columns, p, i, x, k, B)
Value sparseLeastFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [A = a.sparse(1), k = a.size(6), B = a.numbers(7)]() -> Build {
        return answer(la::sparseLeastSquares(A.checked(), columnsOf(B, A.m, k)), leastOut);
    });
}

// boundedLeast(async, A, b, lower, upper, [damp, tolerance, most])
Value boundedLeastFn(Value, std::span<const Value> v) {
    const Args a(v);
    la::BoundedOptions o;
    o.damp = a.number(9);
    if (a.number(10) > 0) o.tolerance = a.number(10);
    o.most = a.size(11);
    return launch(a, [A = a.sparse(1), b = a.numbers(6), lo = a.numbers(7), hi = a.numbers(8), o]() -> Build {
        const Csc c = A.checked();
        fits(b, c.m, 1), fits(lo, c.n, 1), fits(hi, c.n, 1);
        return answer(la::boundedLeastSquares(c, b.d, lo.d, hi.d, o), [](la::BoundedLeastSquares& r) {
            ObjectBuilder s;
            s.set("x", numbersOut(std::move(r.x)));
            s.set("residual", r.residual), s.set("optimality", r.optimality);
            s.set("active", makeInt32Array(r.active));
            s.set("iterations", static_cast<double>(r.iterations));
            s.set("converged", r.converged), s.set("polished", r.polished);
            return s.get();
        });
    });
}

// eigSymmetric(async, n, A, vectors)
Value eigSymmetricFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [n = a.size(1), A = a.numbers(2), vectors = a.flag(3)]() -> Build {
        const Dense m = columnsOf(A, n, n);
        if (!symmetric(m)) throw Failure("input", "eigSymmetric: the matrix is not symmetric; 'eig' takes any");
        return answer(la::eigenSymmetric(m, vectors), [vectors](la::SymmetricEigen& e) {
            ObjectBuilder o;
            o.set("values", numbersOut(std::move(e.values)));
            o.set("vectors", vectors ? numbersOut(rowsOf(e.vectors)) : ev::null());
            o.set("residual", e.residual);
            return o.get();
        });
    });
}
// eig(async, n, A, vectors)
Value eigFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [n = a.size(1), A = a.numbers(2), vectors = a.flag(3)]() -> Build {
        return answer(la::eigenGeneral(columnsOf(A, n, n), vectors), [vectors, n](la::GeneralEigen& e) {
            ObjectBuilder o;
            if (vectors) {  // a pair's real and imaginary columns, as the two vectors they stand for
                Dense re(n, n), im(n, n);
                for (Index j = 0; j < n; ++j) {
                    const double turn = e.im[static_cast<size_t>(j)];
                    const Index r = turn < 0 ? j - 1 : j;
                    for (Index i = 0; i < n; ++i) re(i, j) = e.vectors(i, r), im(i, j) = turn == 0 ? 0 : turn > 0 ? e.vectors(i, r + 1) : -e.vectors(i, r + 1);
                }
                o.set("vectorsRe", numbersOut(rowsOf(re))), o.set("vectorsIm", numbersOut(rowsOf(im)));
            }
            o.set("re", numbersOut(std::move(e.re))), o.set("im", numbersOut(std::move(e.im)));
            o.set("residual", e.residual);
            return o.get();
        });
    });
}
// svd(async, m, n, A, vectors)
Value svdFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [m = a.size(1), n = a.size(2), A = a.numbers(3), vectors = a.flag(4)]() -> Build {
        return answer(la::svd(columnsOf(A, m, n), vectors), [vectors](la::SVD& e) {
            ObjectBuilder o;
            o.set("u", vectors ? numbersOut(rowsOf(e.u)) : ev::null());
            o.set("v", vectors ? numbersOut(rowsOf(e.v)) : ev::null());
            o.set("s", numbersOut(std::move(e.s)));
            o.set("residual", e.residual);
            return o.get();
        });
    });
}
Value expmFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [n = a.size(1), A = a.numbers(2)]() -> Build { return matrixAnswer(la::expm(columnsOf(A, n, n))); });
}

// ---- factors ------------------------------------------------------------------------------------------

struct Held {
    std::shared_mutex lock;  // refactoring alone, solving together
    std::unique_ptr<la::Factor> f;
    Sparse pattern;          // as it was given, for new values; no columns when dense
    bool broken = false;     // new values had no factor
    const la::Factor& good() const {
        if (broken) throw Failure("singular", "the last values given to this factor had none; refactor it with others");
        return *f;
    }
};
struct FactorHandle {
    std::shared_ptr<Held> h;
};
struct PreconditionerHandle {
    std::shared_ptr<la::Preconditioner> m;
};

std::shared_ptr<Held> heldAt(const Args& a, size_t i) {
    const Value v = a.value(i);
    auto* const p = ev::isObject(v) ? static_cast<FactorHandle*>(g_factorClass.unwrap(v)) : nullptr;
    if (!p) ev::throwTypeError("bro.linalg: not a factor");
    return p->h;
}
std::shared_ptr<la::Preconditioner> preconditionerAt(const Args& a, size_t i) {
    if (!a.has(i)) return nullptr;
    const Value v = a.value(i);
    auto* const p = ev::isObject(v) ? static_cast<PreconditionerHandle*>(g_preconditionerClass.unwrap(v)) : nullptr;
    if (!p) ev::throwTypeError("bro.linalg: not a preconditioner");
    return p->m;
}

Value describe(const Held& h) {
    ObjectBuilder o;
    o.set("n", static_cast<double>(h.f->n));
    o.set("method", h.f->method());
    double sign = 0, logSize = 0;
    bool known = false;
    if (const auto* lu = dynamic_cast<const la::DenseLU*>(h.f.get())) lu->determinant(sign, logSize), known = true;
    if (const auto* c = dynamic_cast<const la::DenseCholesky*>(h.f.get())) sign = 1, logSize = c->logDeterminant(), known = true;
    if (const auto* c = dynamic_cast<const la::SparseCholesky*>(h.f.get())) {
        sign = 1, logSize = c->logDeterminant(), known = true;
        o.set("entries", static_cast<double>(c->plan->entries));
    }
    if (const auto* lu = dynamic_cast<const la::SparseLU*>(h.f.get())) o.set("entries", static_cast<double>(lu->entries())), o.set("kept", lu->kept);
    if (known) o.set("sign", sign), o.set("logDeterminant", logSize);
    if (const auto* l = dynamic_cast<const la::DenseLDLT*>(h.f.get())) {
        Index above = 0, below = 0;
        l->inertia(above, below);
        o.set("positive", static_cast<double>(above)), o.set("negative", static_cast<double>(below));
    }
    return o.get();
}
Build factorAnswer(std::shared_ptr<Held> h) {
    return [h = std::move(h)] {
        ObjectBuilder o;
        o.set("info", describe(*h));
        auto handle = std::make_unique<FactorHandle>();
        handle->h = h;
        o.set("handle", g_factorClass.createInstance(std::move(handle)));
        return o.get();
    };
}

// factor(async, method, n, A): 'auto' takes Cholesky or LDL' for a symmetric matrix.
Value factorFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [method = a.text(1), n = a.size(2), A = a.numbers(3)]() -> Build {
        Dense m = columnsOf(A, n, n);
        auto h = std::make_shared<Held>();
        const bool any = method == "auto";
        const bool even = method != "lu" && symmetric(m);
        if (!any && method != "lu" && !even) throw Failure("input", method + ": the matrix is not symmetric");
        if (method == "cholesky" || (any && even)) {
            try {
                h->f = std::make_unique<la::DenseCholesky>(m);
            } catch (const Failure& e) {
                if (!any || std::string(e.kind) != "indefinite") throw;
            }
        }
        if (!h->f && (method == "ldlt" || (any && even))) h->f = std::make_unique<la::DenseLDLT>(std::move(m));
        else if (!h->f && (method == "lu" || any)) h->f = std::make_unique<la::DenseLU>(std::move(m));
        if (!h->f) throw Failure("input", "there is no factorisation '" + method + "': 'auto', 'lu', 'cholesky', 'ldlt'");
        return factorAnswer(std::move(h));
    });
}
// sparseFactor(async, method, threshold, rows, columns, p, i, x)
Value sparseFactorFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [method = a.text(1), threshold = a.number(2), A = a.sparse(3)]() -> Build {
        const Csc c = A.checked();
        auto h = std::make_shared<Held>();
        const bool any = method == "auto";
        if (method == "cholesky" || any) {
            try {
                // Only a matrix that is whole is taken for symmetric unasked: half of
                // one is a triangular matrix.
                if (any) {
                    const Sparse t = la::transpose(c);
                    if (c.m != c.n || t.p != std::vector<int32_t>(c.p, c.p + c.n + 1) || !std::equal(t.i.begin(), t.i.end(), c.i)) throw Failure("indefinite", "");
                    for (size_t q = 0; q < t.x.size(); ++q)
                        if (!(std::fabs(t.x[q] - c.x[q]) <= 1e-12 * std::fabs(c.x[q]))) throw Failure("indefinite", "");
                }
                h->f = std::make_unique<la::SparseCholesky>(la::wholeSymmetric(c, "cholesky"));
            } catch (const Failure& e) {
                if (!any || std::string(e.kind) != "indefinite") throw;
            }
        }
        if (!h->f && (method == "lu" || any)) h->f = std::make_unique<la::SparseLU>(la::copyOf(c), threshold > 0 ? threshold : 0.1);
        if (!h->f) throw Failure("input", "there is no sparse factorisation '" + method + "': 'auto', 'lu', 'cholesky'");
        h->pattern = la::copyOf(c);
        h->pattern.x = {};
        return factorAnswer(std::move(h));
    });
}
// refactor(async, factor, x): new values for the same places.
Value refactorFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [h = heldAt(a, 1), x = a.numbers(2)]() -> Build {
        const std::unique_lock alone(h->lock);
        if (h->pattern.p.size() < 2) throw Failure("input", "refactor: only a sparse factor has a pattern to keep");
        if (x.n != h->pattern.i.size()) throw Failure("input", "refactor: the matrix has " + std::to_string(h->pattern.i.size()) + " entries, and there are " + std::to_string(x.n) + " values");
        const Csc c{h->pattern.m, h->pattern.n, h->pattern.p.data(), h->pattern.i.data(), x.d};
        h->broken = true;
        if (auto* s = dynamic_cast<la::SparseCholesky*>(h->f.get())) s->refactor(la::wholeSymmetric(c, "cholesky"));
        else if (auto* lu = dynamic_cast<la::SparseLU*>(h->f.get())) lu->refactor(la::copyOf(c));
        h->broken = false;
        return [h] {
            const std::shared_lock some(h->lock);
            return describe(*h);
        };
    });
}
struct Solved {
    std::vector<double> x;
    la::Trust trust;
};
Value solvedOut(Solved& s) {
    ObjectBuilder o;
    o.set("x", numbersOut(std::move(s.x)));
    o.set("trust", trustOut(s.trust));
    return o.get();
}
// solve(async, factor, k, B, transposed)
Value solveFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [h = heldAt(a, 1), k = a.size(2), B = a.numbers(3), transposed = a.flag(4)]() -> Build {
        const std::shared_lock some(h->lock);
        const la::Factor& f = h->good();
        const Dense b = columnsOf(B, f.n, k);
        Dense x(f.n, k);
        la::Trust t = f.solve(b.a.data(), x.a.data(), k, transposed);
        return answer(Solved{rowsOf(x), std::move(t)}, solvedOut);
    });
}
Value conditionFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [h = heldAt(a, 1)]() -> Build {
        const std::shared_lock some(h->lock);
        return [c = h->good().condition()] { return ev::fromDouble(c); };
    });
}

// ---- sparse --------------------------------------------------------------------------------------------

Build sparseAnswer(Sparse s) { return answer(std::move(s), sparseOut); }

// triplets(async, m, n, rows, columns, values)
Value tripletsFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [m = a.size(1), n = a.size(2), i = a.integers(3), j = a.integers(4), x = a.numbers(5)]() -> Build {
        if (i.n != j.n || i.n != x.n) throw Failure("input", "sparse: rows, columns and values are of different lengths");
        return sparseAnswer(la::fromTriplets(m, n, i.d, j.d, x.d, static_cast<Index>(x.n)));
    });
}
Value transposeFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [A = a.sparse(1)]() -> Build { return sparseAnswer(la::transpose(A.checked())); });
}
// add(async, A, B, s)
Value addFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [A = a.sparse(1), B = a.sparse(6), s = a.number(11)]() -> Build { return sparseAnswer(la::add(A.checked(), B.checked(), s)); });
}
Value productFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [A = a.sparse(1), B = a.sparse(6)]() -> Build { return sparseAnswer(la::product(A.checked(), B.checked())); });
}
// apply(async, A, k, X, transposed): a sparse matrix times a dense one.
Value applyFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [A = a.sparse(1), k = a.size(6), X = a.numbers(7), transposed = a.flag(8)]() -> Build {
        const Csc c = A.checked();
        const Index in = transposed ? c.m : c.n, out = transposed ? c.n : c.m;
        fits(X, in, k), limited(out, k);
        const auto times = [&](const double* x, double* y) { transposed ? la::multiplyT(c, x, y) : la::multiply(c, x, y); };
        std::vector<double> y(static_cast<size_t>(out * k));
        if (k == 1) times(X.d, y.data());
        else {
            std::vector<double> from(static_cast<size_t>(in)), to(static_cast<size_t>(out));
            for (Index j = 0; j < k; ++j) {
                for (Index i = 0; i < in; ++i) from[static_cast<size_t>(i)] = X.d[i * k + j];
                times(from.data(), to.data());
                for (Index i = 0; i < out; ++i) y[static_cast<size_t>(i * k + j)] = to[static_cast<size_t>(i)];
            }
        }
        return answer(std::move(y), [](std::vector<double>& r) { return numbersOut(std::move(r)); });
    });
}

// ---- iterative --------------------------------------------------------------------------------------------

// preconditioner(async, kind, A)
Value preconditionerFn(Value, std::span<const Value> v) {
    const Args a(v);
    return launch(a, [kind = a.text(1), A = a.sparse(2)]() -> Build {
        return [m = la::makePreconditioner(kind, A.checked())] {
            auto handle = std::make_unique<PreconditionerHandle>();
            handle->m = m;
            return g_preconditionerClass.createInstance(std::move(handle));
        };
    });
}
// iterate(async, A, b, x0, preconditioner, method, tolerance, most, restart)
Value iterateFn(Value, std::span<const Value> v) {
    const Args a(v);
    la::IterativeOptions o;
    o.method = a.text(9);
    if (a.number(10) > 0) o.tolerance = a.number(10);
    o.most = a.size(11);
    if (a.number(12) > 0) o.restart = a.size(12);
    return launch(a, [A = a.sparse(1), b = a.numbers(6), x0 = a.numbers(7), m = preconditionerAt(a, 8), o]() -> Build {
        const Csc c = A.checked();
        fits(b, c.m, 1);
        if (x0.d) fits(x0, c.n, 1);
        return answer(la::iterate(c, b.d, x0.d, m.get(), o), [](la::IterativeResult& r) {
            ObjectBuilder s;
            s.set("x", numbersOut(std::move(r.x)));
            s.set("trust", trustOut(r.trust));
            s.set("iterations", static_cast<double>(r.iterations));
            s.set("converged", r.converged);
            s.set("history", numbersOut(std::move(r.history)));
            return s.get();
        });
    });
}
// eigs(async, A, B, preconditioner, method, which, [count, near, tolerance, most, seed])
Value eigsFn(Value, std::span<const Value> v) {
    const Args a(v);
    la::EigenOptions o;
    o.method = a.text(12), o.which = a.text(13);
    o.count = a.size(14), o.near = a.number(15);
    if (a.number(16) > 0) o.tolerance = a.number(16);
    if (a.number(17) > 0) o.most = a.size(17);
    o.seed = static_cast<uint64_t>(a.size(18));
    return launch(a, [A = a.sparse(1), B = a.sparse(6), m = preconditionerAt(a, 11), o]() -> Build {
        const Csc c = A.checked(), b = B.given ? B.checked() : Csc{};
        if (m && m->n != c.n) throw Failure("input", "eigs: the preconditioner is of another matrix");
        limited(c.n, o.count);
        return answer(la::eigenPairs(c, B.given ? &b : nullptr, m.get(), o), [](la::EigenPairs& e) {
            ObjectBuilder s;
            s.set("values", numbersOut(std::move(e.values)));
            s.set("vectors", numbersOut(rowsOf(e.vectors)));
            s.set("residuals", numbersOut(std::move(e.residuals)));
            s.set("iterations", static_cast<double>(e.iterations));
            s.set("converged", e.converged);
            return s.get();
        });
    });
}

}  // namespace

void installLinalgModule() {
    const auto noNew = [](Value, std::span<const Value>) -> Value { return ev::throwTypeError("bro.linalg: use bro.linalg.factor or bro.linalg.preconditioner"); };
    const auto bare = [](ObjectBuilder&) {};
    g_factorClass.install("LinalgFactorHandle", 0, noNew, bare, /*global=*/false);
    g_preconditionerClass.install("LinalgPreconditionerHandle", 0, noNew, bare, /*global=*/false);
    ObjectBuilder b;
    b.set("kernels", la::kernels().name);
    b.def("gemm", 9, gemmFn);
    b.def("qr", 5, qrFn);
    b.def("leastSquares", 7, leastFn);
    b.def("sparseLeast", 8, sparseLeastFn);
    b.def("boundedLeast", 12, boundedLeastFn);
    b.def("eigSymmetric", 4, eigSymmetricFn);
    b.def("eig", 4, eigFn);
    b.def("svd", 5, svdFn);
    b.def("expm", 3, expmFn);
    b.def("factor", 4, factorFn);
    b.def("sparseFactor", 8, sparseFactorFn);
    b.def("refactor", 3, refactorFn);
    b.def("solve", 5, solveFn);
    b.def("condition", 2, conditionFn);
    b.def("triplets", 6, tripletsFn);
    b.def("transpose", 6, transposeFn);
    b.def("add", 12, addFn);
    b.def("product", 11, productFn);
    b.def("apply", 9, applyFn);
    b.def("preconditioner", 7, preconditionerFn);
    b.def("iterate", 13, iterateFn);
    b.def("eigs", 19, eigsFn);
    ev::setProperty(ev::globalValue("globalThis").value, "__bro_linalg", b.get());
    ev::runEntry(bro_linalg_main);
}

}  // namespace bro::bronze_host
