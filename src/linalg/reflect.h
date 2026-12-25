#pragma once

// Householder's reflections, which QR, the eigenvalues and the singular values
// are made with. Reflection i is I - tau[i] v v', with v zero above row i, one at
// row i, and below it what is stored in column i.

#include "linalg/dense.h"

namespace bro::linalg {

/// The reflection that takes x (n long) onto its first axis. Leaves the rest of v in
/// x[1..], returns tau, and puts what x[0] becomes in x[0].
double reflection(Index n, double* x);
/// C (m by k) := (I - tau v v') C, v[0] taken as one.
void reflectOne(Index m, Index k, const double* v, double tau, double* c, Index ldc);
/// B (m by k) := H0 H1 ... B, or with `transposed` ... H1 H0 B; in blocks.
void reflectAll(Index m, Index count, const double* v, Index ldv, const double* tau, bool transposed, double* b, Index ldb, Index k);

}  // namespace bro::linalg
