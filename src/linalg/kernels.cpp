#include "linalg/kernels.h"

#if defined(__x86_64__) || defined(_M_X64)
#define BRO_LINALG_X64 1
#include <immintrin.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define BRO_AVX2  // cl takes the intrinsics in any function
#else
#define BRO_AVX2 __attribute__((target("avx2,fma")))
#endif
#elif defined(__aarch64__) || defined(_M_ARM64)
#define BRO_LINALG_NEON 1
#include <arm_neon.h>
#endif

namespace bro::linalg {

namespace {

// ---- plain -------------------------------------------------------------------------

void tilePlain(Index k, const double* a, const double* b, double* c, Index ldc) {
    double t[16] = {};
    for (Index p = 0; p < k; ++p, a += 4, b += 4)
        for (Index j = 0; j < 4; ++j)
            for (Index i = 0; i < 4; ++i) t[j * 4 + i] += a[i] * b[j];
    for (Index j = 0; j < 4; ++j)
        for (Index i = 0; i < 4; ++i) c[j * ldc + i] += t[j * 4 + i];
}
double dotPlain(Index n, const double* x, const double* y) {
    double s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    Index i = 0;
    for (; i + 4 <= n; i += 4) s0 += x[i] * y[i], s1 += x[i + 1] * y[i + 1], s2 += x[i + 2] * y[i + 2], s3 += x[i + 3] * y[i + 3];
    for (; i < n; ++i) s0 += x[i] * y[i];
    return (s0 + s1) + (s2 + s3);
}
void axpyPlain(Index n, double a, const double* x, double* y) {
    for (Index i = 0; i < n; ++i) y[i] += a * x[i];
}
void rotatePlain(Index n, double c, double s, double* x, double* y) {
    for (Index i = 0; i < n; ++i) {
        const double u = x[i], v = y[i];
        x[i] = c * u + s * v;
        y[i] = c * v - s * u;
    }
}
constexpr Kernels kPlain{"plain", 4, 4, tilePlain, dotPlain, axpyPlain, rotatePlain};

// ---- AVX2 --------------------------------------------------------------------------

#ifdef BRO_LINALG_X64

BRO_AVX2 void tileAvx2(Index k, const double* a, const double* b, double* c, Index ldc) {
    __m256d c00 = _mm256_setzero_pd(), c10 = c00, c20 = c00, c01 = c00, c11 = c00, c21 = c00;
    __m256d c02 = c00, c12 = c00, c22 = c00, c03 = c00, c13 = c00, c23 = c00;
    for (Index p = 0; p < k; ++p, a += 12, b += 4) {
        const __m256d a0 = _mm256_loadu_pd(a), a1 = _mm256_loadu_pd(a + 4), a2 = _mm256_loadu_pd(a + 8);
        __m256d v = _mm256_broadcast_sd(b);
        c00 = _mm256_fmadd_pd(a0, v, c00), c10 = _mm256_fmadd_pd(a1, v, c10), c20 = _mm256_fmadd_pd(a2, v, c20);
        v = _mm256_broadcast_sd(b + 1);
        c01 = _mm256_fmadd_pd(a0, v, c01), c11 = _mm256_fmadd_pd(a1, v, c11), c21 = _mm256_fmadd_pd(a2, v, c21);
        v = _mm256_broadcast_sd(b + 2);
        c02 = _mm256_fmadd_pd(a0, v, c02), c12 = _mm256_fmadd_pd(a1, v, c12), c22 = _mm256_fmadd_pd(a2, v, c22);
        v = _mm256_broadcast_sd(b + 3);
        c03 = _mm256_fmadd_pd(a0, v, c03), c13 = _mm256_fmadd_pd(a1, v, c13), c23 = _mm256_fmadd_pd(a2, v, c23);
    }
    const __m256d t[4][3] = {{c00, c10, c20}, {c01, c11, c21}, {c02, c12, c22}, {c03, c13, c23}};
    for (Index j = 0; j < 4; ++j, c += ldc)
        for (Index i = 0; i < 3; ++i) _mm256_storeu_pd(c + 4 * i, _mm256_add_pd(_mm256_loadu_pd(c + 4 * i), t[j][i]));
}
BRO_AVX2 double dotAvx2(Index n, const double* x, const double* y) {
    __m256d s0 = _mm256_setzero_pd(), s1 = s0, s2 = s0, s3 = s0;
    Index i = 0;
    for (; i + 16 <= n; i += 16) {
        s0 = _mm256_fmadd_pd(_mm256_loadu_pd(x + i), _mm256_loadu_pd(y + i), s0);
        s1 = _mm256_fmadd_pd(_mm256_loadu_pd(x + i + 4), _mm256_loadu_pd(y + i + 4), s1);
        s2 = _mm256_fmadd_pd(_mm256_loadu_pd(x + i + 8), _mm256_loadu_pd(y + i + 8), s2);
        s3 = _mm256_fmadd_pd(_mm256_loadu_pd(x + i + 12), _mm256_loadu_pd(y + i + 12), s3);
    }
    for (; i + 4 <= n; i += 4) s0 = _mm256_fmadd_pd(_mm256_loadu_pd(x + i), _mm256_loadu_pd(y + i), s0);
    double t[4];
    _mm256_storeu_pd(t, _mm256_add_pd(_mm256_add_pd(s0, s1), _mm256_add_pd(s2, s3)));
    double s = (t[0] + t[1]) + (t[2] + t[3]);
    for (; i < n; ++i) s += x[i] * y[i];
    return s;
}
BRO_AVX2 void axpyAvx2(Index n, double a, const double* x, double* y) {
    const __m256d v = _mm256_set1_pd(a);
    Index i = 0;
    for (; i + 8 <= n; i += 8) {
        _mm256_storeu_pd(y + i, _mm256_fmadd_pd(v, _mm256_loadu_pd(x + i), _mm256_loadu_pd(y + i)));
        _mm256_storeu_pd(y + i + 4, _mm256_fmadd_pd(v, _mm256_loadu_pd(x + i + 4), _mm256_loadu_pd(y + i + 4)));
    }
    for (; i + 4 <= n; i += 4) _mm256_storeu_pd(y + i, _mm256_fmadd_pd(v, _mm256_loadu_pd(x + i), _mm256_loadu_pd(y + i)));
    for (; i < n; ++i) y[i] += a * x[i];
}
BRO_AVX2 void rotateAvx2(Index n, double c, double s, double* x, double* y) {
    const __m256d cv = _mm256_set1_pd(c), sv = _mm256_set1_pd(s);
    Index i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m256d u = _mm256_loadu_pd(x + i), v = _mm256_loadu_pd(y + i);
        _mm256_storeu_pd(x + i, _mm256_fmadd_pd(cv, u, _mm256_mul_pd(sv, v)));
        _mm256_storeu_pd(y + i, _mm256_fmsub_pd(cv, v, _mm256_mul_pd(sv, u)));
    }
    for (; i < n; ++i) {
        const double u = x[i], v = y[i];
        x[i] = c * u + s * v;
        y[i] = c * v - s * u;
    }
}
constexpr Kernels kAvx2{"avx2", 12, 4, tileAvx2, dotAvx2, axpyAvx2, rotateAvx2};

bool hasAvx2() {
#if defined(_MSC_VER) && !defined(__clang__)
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return false;
    __cpuid(r, 1);
    const bool fma = r[2] >> 12 & 1, saves = r[2] >> 27 & 1;
    if (!fma || !saves || (_xgetbv(0) & 6) != 6) return false;  // the system keeps the wide registers
    __cpuidex(r, 7, 0);
    return r[1] >> 5 & 1;
#else
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
#endif
}

#endif

// ---- NEON --------------------------------------------------------------------------

#ifdef BRO_LINALG_NEON

void tileNeon(Index k, const double* a, const double* b, double* c, Index ldc) {
    float64x2_t t[4][4];
    for (auto& column : t)
        for (auto& v : column) v = vdupq_n_f64(0);
    for (Index p = 0; p < k; ++p, a += 8, b += 4) {
        const float64x2_t a0 = vld1q_f64(a), a1 = vld1q_f64(a + 2), a2 = vld1q_f64(a + 4), a3 = vld1q_f64(a + 6);
        for (int j = 0; j < 4; ++j) {
            const float64x2_t v = vdupq_n_f64(b[j]);
            t[j][0] = vfmaq_f64(t[j][0], a0, v), t[j][1] = vfmaq_f64(t[j][1], a1, v);
            t[j][2] = vfmaq_f64(t[j][2], a2, v), t[j][3] = vfmaq_f64(t[j][3], a3, v);
        }
    }
    for (int j = 0; j < 4; ++j, c += ldc)
        for (int i = 0; i < 4; ++i) vst1q_f64(c + 2 * i, vaddq_f64(vld1q_f64(c + 2 * i), t[j][i]));
}
double dotNeon(Index n, const double* x, const double* y) {
    float64x2_t s0 = vdupq_n_f64(0), s1 = s0, s2 = s0, s3 = s0;
    Index i = 0;
    for (; i + 8 <= n; i += 8) {
        s0 = vfmaq_f64(s0, vld1q_f64(x + i), vld1q_f64(y + i)), s1 = vfmaq_f64(s1, vld1q_f64(x + i + 2), vld1q_f64(y + i + 2));
        s2 = vfmaq_f64(s2, vld1q_f64(x + i + 4), vld1q_f64(y + i + 4)), s3 = vfmaq_f64(s3, vld1q_f64(x + i + 6), vld1q_f64(y + i + 6));
    }
    double s = vaddvq_f64(vaddq_f64(vaddq_f64(s0, s1), vaddq_f64(s2, s3)));
    for (; i < n; ++i) s += x[i] * y[i];
    return s;
}
void axpyNeon(Index n, double a, const double* x, double* y) {
    const float64x2_t v = vdupq_n_f64(a);
    Index i = 0;
    for (; i + 4 <= n; i += 4) {
        vst1q_f64(y + i, vfmaq_f64(vld1q_f64(y + i), v, vld1q_f64(x + i)));
        vst1q_f64(y + i + 2, vfmaq_f64(vld1q_f64(y + i + 2), v, vld1q_f64(x + i + 2)));
    }
    for (; i < n; ++i) y[i] += a * x[i];
}
void rotateNeon(Index n, double c, double s, double* x, double* y) {
    const float64x2_t cv = vdupq_n_f64(c), sv = vdupq_n_f64(s);
    Index i = 0;
    for (; i + 2 <= n; i += 2) {
        const float64x2_t u = vld1q_f64(x + i), v = vld1q_f64(y + i);
        vst1q_f64(x + i, vfmaq_f64(vmulq_f64(cv, u), sv, v));
        vst1q_f64(y + i, vfmsq_f64(vmulq_f64(cv, v), sv, u));
    }
    for (; i < n; ++i) {
        const double u = x[i], v = y[i];
        x[i] = c * u + s * v;
        y[i] = c * v - s * u;
    }
}
constexpr Kernels kNeon{"neon", 8, 4, tileNeon, dotNeon, axpyNeon, rotateNeon};

#endif

}  // namespace

const Kernels& plainKernels() { return kPlain; }

const Kernels& kernels() {
#if defined(BRO_LINALG_X64)
    static const Kernels& best = hasAvx2() ? kAvx2 : kPlain;
    return best;
#elif defined(BRO_LINALG_NEON)
    return kNeon;
#else
    return kPlain;
#endif
}

}  // namespace bro::linalg
