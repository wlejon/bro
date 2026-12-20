/**
 * @file docs/ad-api.js
 * @summary `bro.ad`: Native JIT-compiled Differentiable JavaScript via Brass MIR AD
 *
 * Compiles numeric JavaScript functions (scalar `f64`, `Float64Array` buffers,
 * conditionals, loops with online Revolve binomial checkpointing, `Math.*`,
 * and nested interprocedural helper functions) directly from Bronze AST into
 * Brass MIR, applies forward/reverse/second-order MIR automatic differentiation
 * (`build_jvp`, `build_vjp`, `build_hvp`), compiles to native machine code via
 * `KernelJit`, and optionally issues formal SMT adjoint duality & NaN-safety
 * certificates (`bro.ad.verify`).
 */

/** Always true when Brass MIR AD + KernelJit is built. @type {boolean} */
bro.ad.available;

/**
 * @typedef {Object} AdCompileOptions
 * @property {Array<'f64'|'f64[]'|'i32'>} [paramKinds] - Explicit parameter types (defaults to all `'f64'`)
 * @property {number} [revolveSlots] - Binomial checkpoint buffer slots for long loops (0 = auto)
 * @property {number} [maxLoopIters] - Loop checkpoint hint
 * @property {Object<string, Function>} [helpers] - Helper JS functions in scope for interprocedural AD
 */

/**
 * Compile a JavaScript function to a native reverse-mode gradient function
 * returning the gradient (number for 1 scalar arg, Float64Array for 1 array
 * arg, or Array of gradients for multiple args).
 *
 * @param {Function|string} fn
 * @param {AdCompileOptions} [opts]
 * @returns {Function}
 */
bro.ad.grad = function(fn, opts) {};

/**
 * Compile a JavaScript function to a native function returning `{ value, grad }`.
 *
 * @param {Function|string} fn
 * @param {AdCompileOptions} [opts]
 * @returns {(...args: any[]) => { value: number, grad: number|Float64Array|Array }}
 */
bro.ad.valueAndGrad = function(fn, opts) {};

/**
 * Compile a JavaScript function to a forward-mode Jacobian-vector product evaluator
 * `fn(primals, tangents) -> { value, tangent }`.
 *
 * @param {Function|string} fn
 * @param {AdCompileOptions} [opts]
 * @returns {(primals: Array, tangents: Array) => { value: number, tangent: number }}
 */
bro.ad.jvp = function(fn, opts) {};

/**
 * Compile a JavaScript function to a reverse-mode vector-Jacobian product evaluator
 * `fn(...primals) -> { value, pullback(cotangent) }`.
 *
 * @param {Function|string} fn
 * @param {AdCompileOptions} [opts]
 * @returns {(...primals: any[]) => { value: number, pullback: (cotangent?: number) => any }}
 */
bro.ad.vjp = function(fn, opts) {};

/**
 * Compile a JavaScript function to an exact second-order Hessian-vector product
 * evaluator `fn(primals, tangents) -> { value, grad, hvp }` (forward-over-reverse
 * MIR `build_hvp`).
 *
 * @param {Function|string} fn
 * @param {AdCompileOptions} [opts]
 * @returns {(primals: Array, tangents: Array) => { value: number, grad: any, hvp: any }}
 */
bro.ad.hvp = function(fn, opts) {};

/**
 * Run Brass's formal SMT/algebraic AD verifier on a JavaScript function, checking
 * forward/reverse adjoint duality (`<Jv, u> == <v, J^T u>`), NaN/domain safety,
 * and emitting an optional SMT-LIB2 certificate.
 *
 * @param {Function|string} fn
 * @param {AdCompileOptions & {domainMin?: number, domainMax?: number, emitSmt2?: boolean}} [opts]
 * @returns {{
 *   ok: boolean,
 *   adjointDualityProven: boolean,
 *   nanSafeProven: boolean,
 *   raceFreeProven: boolean,
 *   dualityStatus: string,
 *   nanStatus: string,
 *   smt2: string,
 *   diagnostic: string
 * }}
 */
bro.ad.verify = function(fn, opts) {};
