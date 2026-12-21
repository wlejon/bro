/**
 * @file docs/ad-api.js
 * @summary `bro.ad`: Native JIT-compiled Differentiable JavaScript via Brass MIR AD
 *
 * Compiles numeric JavaScript functions (scalar `f64`, `Float64Array`/`Float32Array`
 * buffers, vector-valued array-literal returns `[e0, e1, ...]`, explicit `'out:f64[]'`
 * output buffers, conditionals, loops with online Revolve binomial checkpointing,
 * `Math.*`, and nested interprocedural helper functions) directly from Bronze AST into
 * Brass MIR, applies forward/reverse/second-order MIR automatic differentiation
 * (`build_jvp`, `build_vjp`, `build_hvp`), compiles to native machine code via
 * `KernelJit`, and optionally issues formal SMT adjoint duality & NaN-safety
 * certificates (`bro.ad.verify`).
 */

/** Always true when Brass MIR AD + KernelJit is built. @type {boolean} */
bro.ad.available;

/**
 * @typedef {Object} AdCompileOptions
 * @property {Array<'f64'|'f64[]'|'f32[]'|'i32'|'out:f64[]'>} [paramKinds] - Explicit parameter types (inferred from call arguments when omitted)
 * @property {number} [checkpointSlots] - Online Revolve binomial checkpoint buffer slots for dynamic loops (0 = flat tape)
 * @property {number} [checkpointSegLen] - Local replay segment length for Revolve checkpointing
 * @property {number} [maxLoopIters] - Maximum runtime loop iterations for flat VJP taping
 * @property {boolean} [nanSafe] - Guard singular derivative denominators (`sqrt`, `pow`, `abs`, `log`, `asin`, `acos`)
 * @property {boolean} [compileHvp] - Pre-compile second-order HVP/Hessian thunk
 * @property {boolean} [exportSmt2] - Export SMT-LIB2 duality query when verifying
 */

/**
 * @typedef {Object} CompiledAdHandle
 * @property {(...args: any[]) => number|Float64Array} eval - Evaluate primal function natively
 * @property {(...args: any[]) => { value: number, grad: number|Float64Array|Array }} valueAndGrad - Evaluate scalar primal and reverse-mode gradient
 * @property {(...args: any[]) => { value: number|Float64Array, jacobian: Float64Array, rows: number, cols: number }} jacobian - Evaluate exact dense Jacobian (auto forward/reverse)
 * @property {(...args: any[]) => { value: number, grad: Float64Array, hessian: Float64Array, dim: number }} hessian - Evaluate exact symmetric dense Hessian via forward-over-reverse HVP
 * @property {(flatF64: Float64Array|number[], batchSize: number, dim: number) => { values: Float64Array, grads: Float64Array }} batchValueAndGrad - Tight zero-marshaling batched evaluation for single `f64[]` scalar functions
 * @property {() => AdVerifyCertificate} verify - Run Brass formal SMT/algebraic AD verification
 */

/**
 * @typedef {Object} AdVerifyCertificate
 * @property {boolean} ok - Every applicable check was proven (at least one was) and none found a counterexample
 * @property {boolean} dualityProven - The JVP and VJP are transposes of each other
 * @property {boolean} nanSafe - No input in [-4, 4] gives a NaN or infinite gradient
 * @property {boolean} raceFree - Shared-memory accesses are race-free (false when there are none to check)
 * @property {number} queriesProven
 * @property {string} dualityMethod - How duality was decided, or `not checked: <why>`
 * @property {string} nanMethod - How NaN safety was decided, or `not checked: <why>`
 * @property {string} smt2
 * @property {string} diagnostic - The first counterexample, if any
 */

/**
 * Compile and evaluate a JavaScript function's reverse-mode gradient at the given arguments
 * (returns number for 1 scalar arg, Float64Array for 1 array arg, or Array of gradients).
 *
 * @param {Function|string} fn
 * @param {...any} args
 * @returns {number|Float64Array|Array}
 */
bro.ad.grad = function(fn, ...args) {};

/**
 * Evaluate a scalar JavaScript function's primal value and exact reverse-mode gradient
 * returning `{ value, grad }`.
 *
 * @param {Function|string} fn
 * @param {...any} args
 * @returns {{ value: number, grad: number|Float64Array|Array }}
 */
bro.ad.valueAndGrad = function(fn, ...args) {};

/**
 * Forward-mode Jacobian-vector product evaluator supporting both scalar and vector-valued
 * functions: `bro.ad.jvp(fn, primals, tangents, opts?) -> { value, tangent }`.
 *
 * @param {Function|string} fn
 * @param {Array} primals
 * @param {Array} tangents
 * @param {AdCompileOptions} [opts]
 * @returns {{ value: number|Float64Array, tangent: number|Float64Array }}
 */
bro.ad.jvp = function(fn, primals, tangents, opts) {};

/**
 * Reverse-mode vector-Jacobian product evaluator supporting both scalar and vector-valued
 * functions: `bro.ad.vjp(fn, primals, cotangent?, opts?) -> { value, grad }`.
 *
 * @param {Function|string} fn
 * @param {Array} primals
 * @param {number|number[]|Float64Array} [cotangent]
 * @param {AdCompileOptions} [opts]
 * @returns {{ value: number|Float64Array, grad: number|Float64Array|Array }}
 */
bro.ad.vjp = function(fn, primals, cotangent, opts) {};

/**
 * Exact second-order Hessian-vector product evaluator (forward-over-reverse MIR `build_hvp`):
 * `bro.ad.hvp(fn, primals, tangents, opts?) -> { value, grad, hvp }`.
 *
 * @param {Function|string} fn
 * @param {Array} primals
 * @param {Array} tangents
 * @param {AdCompileOptions} [opts]
 * @returns {{ value: number, grad: any, hvp: any }}
 */
bro.ad.hvp = function(fn, primals, tangents, opts) {};

/**
 * Compute exact dense row-major Jacobian for scalar or vector-valued JS functions
 * (`return [e0, e1, ...]` or `'out:f64[]'`), automatically selecting forward-mode JVP
 * when `cols <= rows` and reverse-mode VJP when `rows < cols`.
 *
 * @param {Function|string} fn
 * @param {...any} args
 * @returns {{ value: number|Float64Array, jacobian: Float64Array, rows: number, cols: number }}
 */
bro.ad.jacobian = function(fn, ...args) {};

/**
 * Compute exact scalar value, gradient, and symmetric dense `dim x dim` Hessian
 * via compiled forward-over-reverse `build_hvp`.
 *
 * @param {Function|string} fn
 * @param {...any} args
 * @returns {{ value: number, grad: Float64Array, hessian: Float64Array, dim: number }}
 */
bro.ad.hessian = function(fn, ...args) {};

/**
 * Pre-compile a numeric JavaScript function into a reusable native JIT handle with
 * zero-recompilation `.eval`, `.valueAndGrad`, `.jacobian`, `.hessian`,
 * `.batchValueAndGrad`, and `.verify` methods.
 *
 * @param {Function|string} fn
 * @param {AdCompileOptions} [opts]
 * @returns {CompiledAdHandle}
 */
bro.ad.compile = function(fn, opts) {};

/**
 * Run Brass's formal SMT/algebraic AD verifier on a JavaScript function, checking
 * forward/reverse adjoint duality (`<Jv, u> == <v, J^T u>`), NaN/domain safety,
 * and emitting an optional SMT-LIB2 certificate. Duality shows the forward and
 * reverse derivatives agree with each other, not that either matches the function,
 * so an error both share passes. The checks model functions returning one number,
 * with loops of at most 4 iterations; anything else is reported `not checked` and
 * leaves `ok` false.
 *
 * @param {Function|string} fn
 * @param {AdCompileOptions} [opts]
 * @returns {AdVerifyCertificate}
 */
bro.ad.verify = function(fn, opts) {};
