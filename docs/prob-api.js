/**
 * @file docs/prob-api.js
 * @summary `bro.prob`: Differentiable Probabilistic Programming, Optimal Control (iLQR) & Auto-Tuning
 *
 * Built directly over `bro.ad` native JIT gradients and exact trajectory
 * linearizations for Bayesian inference (HMC, ADVI), model predictive control
 * (iLQR), and constrained real-time quality-per-millisecond runtime auto-tuning.
 */

/** Always true. @type {boolean} */
bro.prob.available;

/**
 * Hamiltonian Monte Carlo (HMC) with leapfrog integration and Metropolis-Hastings
 * accept/reject. `logProbFn` may be a plain JS numeric function (auto-JIT compiled
 * through `bro.ad.valueAndGrad`) or a callback returning `{ value, grad }`.
 *
 * @param {Function} logProbFn
 * @param {number[]|Float64Array} init
 * @param {{samples?: number, warmup?: number, stepSize?: number, leapfrogSteps?: number, seed?: number, useAd?: boolean}} [opts]
 * @returns {{samples: Float64Array[], mean: Float64Array, std: Float64Array, acceptRate: number}}
 */
bro.prob.hmc = function(logProbFn, init, opts) {};

/**
 * Automatic Differentiation Variational Inference (mean-field Gaussian ADVI)
 * maximizing the ELBO via the reparameterization trick and Adam.
 *
 * @param {Function} logProbFn
 * @param {number[]|Float64Array} initMean
 * @param {{steps?: number, lr?: number, mcSamples?: number, initLogStd?: number, seed?: number, useAd?: boolean}} [opts]
 * @returns {{mean: Float64Array, std: Float64Array, logStd: Float64Array, elboHistory: number[]}}
 */
bro.prob.vi = function(logProbFn, initMean, opts) {};

/**
 * Iterative Linear Quadratic Regulator (iLQR) / Model Predictive Control over
 * nonlinear discrete-time dynamics `stepFn(x, u) -> xNext`, stage cost
 * `stageCostFn(x, u, t) -> number`, and terminal cost `termCostFn(xT) -> number`.
 *
 * @param {(x: Float64Array, u: Float64Array) => number[]|Float64Array} stepFn
 * @param {(x: Float64Array, u: Float64Array, t: number) => number} stageCostFn
 * @param {(xT: Float64Array) => number} termCostFn
 * @param {number[]|Float64Array} x0
 * @param {Array<number[]|Float64Array>} uInit
 * @param {{maxIters?: number, fdEps?: number}} [opts]
 * @returns {{states: Float64Array[], controls: Float64Array[], initialCost: number, finalCost: number, iterations: number}}
 */
bro.prob.ilqr = function(stepFn, stageCostFn, termCostFn, x0, uInit, opts) {};

/**
 * Differentiable runtime auto-tuner maximizing `quality(knobs)` subject to
 * `costMs(knobs) <= budgetMs` and box bounds `[min, max]` via augmented-Lagrangian
 * projected Adam.
 *
 * @param {(knobs: Float64Array) => {quality: number, costMs: number, gradQuality: number[]|Float64Array, gradCostMs: number[]|Float64Array}} evalFn
 * @param {number[]|Float64Array} knobs0
 * @param {{budgetMs?: number, min?: number[], max?: number[], steps?: number, lr?: number, penalty?: number}} [opts]
 * @returns {{knobs: Float64Array, quality: number, costMs: number, budgetSatisfied: boolean}}
 */
bro.prob.autoTune = function(evalFn, knobs0, opts) {};
