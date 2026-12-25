/**
 * =============================================================================
 * bro.linalg - linear algebra in double precision
 * =============================================================================
 *
 * Systems of equations, least squares, eigenvalues, singular values and the matrix
 * exponential, for dense and sparse matrices, on the CPU with its vector
 * instructions and, for large ones, all cores. For small vectors and transforms see
 * bro.math; for single precision on the GPU, bro.kernel and bro.tensor.
 *
 * Matrices. Wherever one is taken it may be rows of numbers (`[[2, 1], [1, 3]]`), a
 * `Matrix` (a Float64Array by rows), or, where it says so, a `Sparse`. A vector is an
 * array of numbers or a typed array, and is a column. A right side that is a vector
 * gives a Float64Array back; one that is a matrix gives a Matrix, a column for each.
 *
 * Trust. Every solution comes with `trust`, measured on it afterwards: how far A x is
 * from b, and an estimate of how many figures of x are certain. `trust.ok` is false,
 * and `trust.why` says why, when the answer should not be relied on. A matrix that is
 * singular outright is an Error, with `kind` 'singular' and in `at` the row or
 * unknown. The other kinds are 'indefinite', 'diverged', 'input' and 'memory'.
 *
 * Off the main thread. `bro.linalg.async` has every call again, giving a promise. The
 * numbers are not copied for it, so leave them alone until it is settled. A factor
 * has `solveAsync`, `refactorAsync` and `conditionAsync`.
 *
 * Which to take:
 *  - `solve` for one system; `factor` where there are more right sides, or new values
 *    in a sparse matrix of the same pattern (a time step, Newton's method): `refactor`
 *    then keeps the order and structure.
 *  - Sparse matrices from two-dimensional problems: a factorisation. From large
 *    three-dimensional ones: 'cg' with 'amg' or 'ic' when it is symmetric with
 *    positive eigenvalues, 'gmres' or 'bicgstab' with 'ilu' when not.
 *  - 'amg' takes each unknown for one quantity at one place. For elasticity, with
 *    several at each, 'ic' may do better.
 *
 * @example
 *   const { x, trust } = bro.linalg.solve([[4, 1], [1, 3]], [1, 2]);
 *   if (!trust.ok) console.warn(trust.why);
 *
 *   // Heat on a rod, sparse, stepped with one factorisation.
 *   const n = 1000, i = [], j = [], v = [];
 *   for (let k = 0; k < n; k++) {
 *       i.push(k), j.push(k), v.push(3);
 *       if (k) i.push(k, k - 1), j.push(k - 1, k), v.push(-1, -1);
 *   }
 *   const step = bro.linalg.factor(bro.linalg.sparse(n, n, i, j, v));
 *   let u = new Float64Array(n).fill(1);
 *   for (let t = 0; t < 100; t++) u = step.solve(u).x;
 *
 *   // Large, and not in the way of the frame.
 *   const big = await bro.linalg.async.solve(A, b, { method: 'cg', preconditioner: 'amg' });
 *   console.log(big.iterations, big.trust.residual);
 */

/**
 * @typedef {Object} LinalgTrust
 * @property {boolean} ok
 * @property {number} residual - |b - A x| / |b|. Of least squares |A'(b - A x)| / (|A| |b - A x|), which is 0 at the true least
 * @property {number} backwardError - the least relative change of A and b that would make x exact
 * @property {(number|null)} condition - an estimate; null where none was made. Of 'cg' it is the preconditioned matrix's
 * @property {(number|null)} digits - figures of x that are certain, about; null where nothing is known of the condition
 * @property {string} why - when not ok
 */

/** A dense matrix, by rows. */
class LinalgMatrix {
  /** @type {number} */
  rows;
  /** @type {number} */
  cols;
  /** Element (i, j) is `data[i * cols + j]`. @type {Float64Array} */
  data;
  /** @param {number} i @param {number} j @returns {number} */
  at(i, j) {}
  /** @param {number} i @param {number} j @param {number} value @returns {LinalgMatrix} */
  set(i, j, value) {}
  /** A copy. @param {number} i @returns {Float64Array} */
  row(i) {}
  /** A copy. @param {number} j @returns {Float64Array} */
  col(j) {}
  /** @returns {Array<Array<number>>} */
  toRows() {}
  /** @returns {LinalgMatrix} */
  clone() {}
  /** @returns {LinalgMatrix} */
  transpose() {}
  /** @param {*} b - as `bro.linalg.multiply` @returns {(LinalgMatrix|Float64Array)} */
  multiply(b) {}
}

/** A sparse matrix, by compressed columns. */
class LinalgSparse {
  /** @type {number} */
  rows;
  /** @type {number} */
  cols;
  /** Column j's entries are `p[j]` to `p[j + 1] - 1`. @type {Int32Array} */
  p;
  /** Their rows, rising in each column. @type {Int32Array} */
  i;
  /** Their values. These may be changed in place. @type {Float64Array} */
  x;
  /** @readonly @type {number} */
  entries;
  /** @param {number} i @param {number} j @returns {number} */
  at(i, j) {}
  /** @returns {Float64Array} */
  diagonal() {}
  /** @returns {LinalgMatrix} */
  toDense() {}
  /** @param {*} b - as `bro.linalg.multiply` @returns {(LinalgMatrix|LinalgSparse|Float64Array)} */
  multiply(b) {}
  /** @returns {LinalgSparse} */
  transpose() {}
  /** This and `scale` times another. @param {LinalgSparse} b @param {number} [scale] @returns {LinalgSparse} */
  add(b, scale) {}
}

/**
 * Anything taken for a matrix. `{ rows, cols, p, i, x }` is sparse by columns, and with
 * `byRows: true` by rows.
 * @typedef {(LinalgMatrix|LinalgSparse|Array<Array<number>>|{rows: number, cols: number, data: Float64Array}|{rows: number, cols: number, p: Int32Array, i: Int32Array, x: Float64Array, byRows?: boolean})} LinalgInput
 */

/** A square matrix factored, from `bro.linalg.factor`. */
class LinalgFactor {
  /** @type {number} */
  n;
  /** 'cholesky', 'ldlt' or 'lu'. @type {string} */
  method;
  /** @type {boolean} */
  sparse;
  /** Of a sparse one's factors. @type {(number|undefined)} */
  entries;
  /** With `logDeterminant`: the determinant is `sign * Math.exp(logDeterminant)`. Not of 'ldlt', nor of a sparse 'lu'. @type {(number|undefined)} */
  sign;
  /** @type {(number|undefined)} */
  logDeterminant;
  /** Eigenvalues above zero, of 'ldlt'. @type {(number|undefined)} */
  positive;
  /** Eigenvalues below zero, of 'ldlt'. @type {(number|undefined)} */
  negative;
  /** Whether the last `refactor` of a sparse 'lu' could keep its pivots. @type {(boolean|undefined)} */
  kept;
  /** @param {(Array<number>|Float64Array|LinalgInput)} b @param {{transpose?: boolean}} [options] - `transpose`: with A' for A @returns {{x: (Float64Array|LinalgMatrix), trust: LinalgTrust}} */
  solve(b, options) {}
  /** @param {(Array<number>|Float64Array|LinalgInput)} b @param {{transpose?: boolean}} [options] @returns {Promise<{x: (Float64Array|LinalgMatrix), trust: LinalgTrust}>} */
  solveAsync(b, options) {}
  /** New values for a sparse matrix of the same pattern, as it or as its `x`. After an error the factor is of no use until a refactoring that succeeds. @param {(LinalgSparse|Float64Array)} values @returns {LinalgFactor} */
  refactor(values) {}
  /** @param {(LinalgSparse|Float64Array)} values @returns {Promise<LinalgFactor>} */
  refactorAsync(values) {}
  /** The condition number in the 1-norm, estimated: seldom under a third of the true one. @returns {number} */
  condition() {}
  /** @returns {Promise<number>} */
  conditionAsync() {}
}

/** A dense matrix from its size and numbers by rows (zeros when not given), or from any other. @param {(number|LinalgInput)} rows @param {number} [cols] @param {(Array<number>|Float64Array)} [data] - a Float64Array is kept, not copied @returns {LinalgMatrix} */
bro.linalg.matrix = function(rows, cols, data) {};

/** @param {number} n @returns {LinalgMatrix} */
bro.linalg.identity = function(n) {};

/** A sparse matrix of entries in any order, those of one place added up; or of a dense one's that are not zero. @param {(number|LinalgInput)} rows @param {number} [cols] @param {(Array<number>|Int32Array)} [i] - each entry's row @param {(Array<number>|Int32Array)} [j] - its column @param {(Array<number>|Float64Array)} [x] @returns {LinalgSparse} */
bro.linalg.sparse = function(rows, cols, i, j, x) {};

/** A B. Sparse when both are; a Float64Array when b is a vector. @param {LinalgInput} a @param {(LinalgInput|Array<number>|Float64Array)} b @param {{transposeA?: boolean, transposeB?: boolean}} [options] @returns {(LinalgMatrix|LinalgSparse|Float64Array)} */
bro.linalg.multiply = function(a, b, options) {};

/** @param {LinalgInput} a @returns {(LinalgMatrix|LinalgSparse)} */
bro.linalg.transpose = function(a) {};

/** A + scale B. @param {LinalgInput} a @param {LinalgInput} b @param {number} [scale] @returns {(LinalgMatrix|LinalgSparse)} */
bro.linalg.add = function(a, b, scale) {};

/**
 * Factors a square matrix, to solve with it many times. 'auto' takes Cholesky for a
 * symmetric matrix with positive eigenvalues, else 'ldlt' for a dense symmetric one,
 * else 'lu'. For 'cholesky' a sparse matrix may be given as one half.
 * @param {LinalgInput} a
 * @param {{method?: ('auto'|'lu'|'cholesky'|'ldlt'), threshold?: number}} [options] - `threshold` of a sparse 'lu' (0.1): nearer 1 is more exact, lower is sparser
 * @returns {LinalgFactor}
 */
bro.linalg.factor = function(a, options) {};

/**
 * Solves A x = b, by a factorisation or by iteration. An iteration that does not get
 * there gives what it has, with `converged` and `trust.ok` false.
 * @param {(LinalgInput|LinalgFactor)} a
 * @param {(Array<number>|Float64Array|LinalgInput)} b - of an iteration, one vector
 * @param {{method?: ('auto'|'lu'|'cholesky'|'ldlt'|'cg'|'minres'|'gmres'|'bicgstab'), transpose?: boolean, threshold?: number, preconditioner?: (('jacobi'|'ilu'|'ic'|'amg')|LinalgPreconditioner), tolerance?: number, iterations?: number, restart?: number, x0?: Float64Array}} [options] -
 *   of iterations: `tolerance` is of |b - A x| / |b| (1e-10), `iterations` the most, `restart` of gmres (50), `x0` where to begin. 'cg' is for symmetric matrices with positive eigenvalues, 'minres' for symmetric ones; 'ic' and 'amg' are for the matrices 'cg' is for
 * @returns {{x: (Float64Array|LinalgMatrix), trust: LinalgTrust, method: string, iterations?: number, converged?: boolean, history?: Float64Array}}
 */
bro.linalg.solve = function(a, b, options) {};

/** What makes an iteration quick, to be used again. @param {('jacobi'|'ilu'|'ic'|'amg')} kind @param {LinalgInput} a @returns {LinalgPreconditioner} */
bro.linalg.preconditioner = function(kind, a) {};

/**
 * @typedef {Object} LinalgPreconditioner
 * @property {string} kind
 */

/**
 * The x for which |A x - b| is least. A dense matrix may have any shape and rank: of
 * several such x it is the shortest. A sparse one needs full rank and no fewer rows than
 * columns.
 *
 * With `lower`, `upper` or `damp` it is the x within those bounds for which
 * |A x - b|^2 + |damp x|^2 is least, for one right side, and the answer is a
 * LinalgBounded. The matrix may then be sparse and of any shape and rank; where several
 * x are as good one of them is given, and a little `damp` settles which. A'A is formed, so
 * a row that is nearly full makes it slow.
 * @param {LinalgInput} a
 * @param {(Array<number>|Float64Array|LinalgInput)} b
 * @param {{tolerance?: number, lower?: (number|Array<number>|Float64Array), upper?: (number|Array<number>|Float64Array), damp?: number, iterations?: number}} [options] -
 *   `tolerance` is of the rank (what is under this part of the largest counts as nothing); with bounds, of `optimality` (1e-9). `lower`, `upper`: one number for all, or one for each; -Infinity and Infinity are none
 * @returns {({x: (Float64Array|LinalgMatrix), residuals: Float64Array, rank: number, trust: LinalgTrust}|LinalgBounded)} `residuals`: |A x - b| for each column
 */
bro.linalg.leastSquares = function(a, b, options) {};

/**
 * Least squares within bounds.
 * @typedef {Object} LinalgBounded
 * @property {Float64Array} x
 * @property {number} residual - |A x - b|
 * @property {number} optimality - how far a step down the slope would still move x, beside |b|; 0 at the least
 * @property {Int32Array} active - for each unknown -1 at its lower bound, 1 at the upper, 0 between
 * @property {number} iterations
 * @property {boolean} converged
 * @property {boolean} polished - the unknowns between their bounds were solved for by themselves at the end
 */

/** A P = Q R. Q has min(rows, cols) columns; column k of A P is column `order[k]` of A. @param {LinalgInput} a - dense @param {{pivot?: boolean}} [options] - `pivot`: largest first, which shows the rank @returns {{q: LinalgMatrix, r: LinalgMatrix, order: Int32Array, rank: number}} */
bro.linalg.qr = function(a, options) {};

/** Eigenvalues of a dense symmetric matrix, rising, and orthonormal eigenvectors as columns. @param {LinalgInput} a @param {{vectors?: boolean}} [options] @returns {{values: Float64Array, vectors: (LinalgMatrix|null), residual: number}} `residual`: the largest |A v - w v| / |A| */
bro.linalg.eigSymmetric = function(a, options) {};

/** Eigenvalues of any dense square matrix, as real and imaginary parts, and eigenvectors of length 1 as columns. @param {LinalgInput} a @param {{vectors?: boolean}} [options] @returns {{re: Float64Array, im: Float64Array, vectors: ({re: LinalgMatrix, im: LinalgMatrix}|null), residual: number}} */
bro.linalg.eig = function(a, options) {};

/**
 * A few eigenpairs of a large sparse symmetric matrix: A v = w v, or A v = w B v
 * (vibration: stiffness and mass).
 * @param {LinalgInput} a
 * @param {{count?: number, which?: ('smallest'|'largest'), near?: number, b?: LinalgInput, method?: ('lanczos'|'lobpcg'), preconditioner?: (string|LinalgPreconditioner), tolerance?: number, iterations?: number, seed?: number}} [options] -
 *   `count` (6); `near`: those next to a number, instead of `which`; `b`: symmetric with positive eigenvalues; for lanczos's 'smallest' and `near` some may be zero (parts without mass), and there may then be fewer pairs than `count`. 'lanczos' factors the matrix, but for the largest; 'lobpcg' does not, and wants a `preconditioner`
 * @returns {{values: Float64Array, vectors: LinalgMatrix, residuals: Float64Array, iterations: number, converged: boolean}} values rising, vectors as columns with v' B v = 1
 */
bro.linalg.eigs = function(a, options) {};

/** A = U S V', with the singular values falling. @param {LinalgInput} a - dense @param {{vectors?: boolean}} [options] @returns {{u: (LinalgMatrix|null), s: Float64Array, v: (LinalgMatrix|null), residual: number}} */
bro.linalg.svd = function(a, options) {};

/** e to the power of a dense square matrix. @param {LinalgInput} a @returns {LinalgMatrix} */
bro.linalg.expm = function(a) {};

/** The inverse, dense. To solve with it, `solve` and `factor` are quicker and more exact. @param {LinalgInput} a @returns {{x: LinalgMatrix, trust: LinalgTrust}} */
bro.linalg.inverse = function(a) {};

/** The condition number in the 1-norm, estimated. @param {LinalgInput} a @returns {number} */
bro.linalg.condition = function(a) {};

/** `sign` and `log` hold it where `value` would overflow. @param {LinalgInput} a @returns {{value: number, sign: number, log: number}} */
bro.linalg.determinant = function(a) {};

/** The same calls, each giving a promise, with the work off the calling thread: multiply, transpose, add, sparse, factor, solve, preconditioner, leastSquares, qr, eigSymmetric, eig, eigs, svd, expm, inverse, condition, determinant. @type {Object} */
bro.linalg.async = {};

/** The vector instructions in use. @type {string} */
bro.linalg.kernels = '';
