/**
 * @file docs/prob-api.js
 * @summary `bro.prob`: Compiler-Accelerated Probabilistic Programming, Box-iLQR/MPC & Auto-Tuning
 *
 * Built directly over `bro.ad` native JIT machine-code gradients, Jacobians,
 * Hessians, and batched particle evaluation (`evalBatchF64Array`) for Bayesian
 * inference (HMC, NUTS, SVGD, diagonal & full-rank Cholesky ADVI),
 * box-constrained optimal control (Box-iLQR and warm-started receding-horizon MPC),
 * and constrained quality-per-millisecond runtime auto-tuning.
 */

/** Always true. @type {boolean} */
bro.prob.available;

/**
 * @typedef {Object} MpcHandle
 * @property {number} horizon - Planning horizon length `T`
 * @property {number} stateDim - State vector dimension
 * @property {number} controlDim - Control vector dimension
 * @property {boolean} usedJitAd - True when dynamics & cost functions compiled natively via `bro.ad`
 * @property {(xCur: number[]|Float64Array, opts?: {maxIters?: number, uMin?: number[], uMax?: number[]}) => {action: Float64Array, states: Float64Array[], controls: Float64Array[], initialCost: number, finalCost: number, iterations: number, usedJitAd: boolean}} solve - Solve receding-horizon Box-iLQR from `xCur` and advance warm-start buffer
 * @property {(uInit?: Array<number[]|Float64Array>) => void} reset - Reset internal warm-start control sequence
 */

/**
 * Hamiltonian Monte Carlo (HMC) with symplectic leapfrog integration and
 * Metropolis-Hastings accept/reject. Accepts either a pure numeric JS
 * `logProb(q) -> number` function (auto-compiled natively via `bro.ad` with zero
 * JS marshaling) or a callback returning `{ value, grad }`.
 *
 * @param {Function} logProbFn
 * @param {number[]|Float64Array} q0
 * @param {{numSamples?: number, warmup?: number, stepSize?: number, numLeapfrog?: number, seed?: number}} [opts]
 * @returns {{samples: Float64Array[], mean: Float64Array, std: Float64Array, acceptRate: number, stepSize: number, usedJitAd: boolean}}
 */
bro.prob.hmc = function(logProbFn, q0, opts) {};

/**
 * No-U-Turn Sampler (NUTS), as in Hoffman & Gelman (2014): slice sampling over
 * the trajectory, recursive binary leapfrog tree doubling, U-turn stopping,
 * dual-averaging step-size adaptation,
 * and Welford online diagonal mass-matrix warmup. Accepts a pure numeric JS
 * `logProb(q)` function (auto-JIT compiled natively) or a `{ value, grad }` callback.
 *
 * @param {Function} logProbFn
 * @param {number[]|Float64Array} q0
 * @param {{numSamples?: number, warmup?: number, maxTreeDepth?: number, stepSize?: number, targetAccept?: number, adaptMassMatrix?: boolean, seed?: number}} [opts]
 * @returns {{samples: Float64Array[], mean: Float64Array, std: Float64Array, invMass: Float64Array, stepSize: number, acceptRate: number, meanTreeDepth: number, divergences: number, usedJitAd: boolean}}
 */
bro.prob.nuts = function(logProbFn, q0, opts) {};

/**
 * Stein Variational Gradient Descent (SVGD) over interacting particles using an
 * RBF kernel with median-heuristic bandwidth and Adam updates. Automatically uses
 * zero-marshaling batched native JIT gradients (`evalBatchF64Array`) when given a
 * pure numeric JS `logProb(q)` function.
 *
 * @param {Function} logProbFn
 * @param {number} dim
 * @param {{numParticles?: number, steps?: number, lr?: number, bandwidth?: number, initStd?: number, initMean?: number[]|Float64Array, initParticles?: Array<number[]|Float64Array>, seed?: number}} [opts]
 * @returns {{particles: Float64Array[], mean: Float64Array, std: Float64Array, covariance: Float64Array, bandwidth: number, usedJitAd: boolean}}
 */
bro.prob.svgd = function(logProbFn, dim, opts) {};

/**
 * Automatic Differentiation Variational Inference (ADVI) maximizing the ELBO via
 * the reparameterization trick and Adam. Supports both mean-field diagonal
 * (`covariance: 'diag'`, default) and full-rank Cholesky (`covariance: 'full'`)
 * Gaussian variational families. Auto-compiles pure numeric `logProb(q)` natively.
 *
 * @param {Function} logProbFn
 * @param {number} dim
 * @param {{steps?: number, lr?: number, mcSamples?: number, initMean?: number[]|Float64Array, covariance?: 'diag'|'full', seed?: number}} [opts]
 * @returns {{mean: Float64Array, std: Float64Array, covariance?: Float64Array, choleskyL?: Float64Array, finalElbo: number, elboHistory: Float64Array, usedJitAd: boolean}}
 */
bro.prob.vi = function(logProbFn, dim, opts) {};

/**
 * Compiler-accelerated Box-constrained Iterative Linear Quadratic Regulator
 * (Box-iLQR) over nonlinear discrete-time dynamics `stepFn(x, u) -> xNext`,
 * stage cost `stageCostFn(x, u, t) -> number`, and terminal cost
 * `termCostFn(xT) -> number`. Automatically compiles pure numeric JS functions
 * via `bro.ad` for exact native JIT Jacobians and Hessians (falling back cleanly
 * to central finite differences for opaque closures).
 *
 * @param {(x: Float64Array, u: Float64Array) => number[]|Float64Array} stepFn
 * @param {(x: Float64Array, u: Float64Array, t: number) => number} stageCostFn
 * @param {(xT: Float64Array) => number} termCostFn
 * @param {number[]|Float64Array} x0
 * @param {Array<number[]|Float64Array>} uInit
 * @param {{maxIters?: number, eps?: number, uMin?: number[]|Float64Array, uMax?: number[]|Float64Array}} [opts]
 * @returns {{states: Float64Array[], controls: Float64Array[], initialCost: number, finalCost: number, iterations: number, usedJitAd: boolean}}
 */
bro.prob.ilqr = function(stepFn, stageCostFn, termCostFn, x0, uInit, opts) {};

/**
 * Create a pre-compiled, warm-started receding-horizon Box-iLQR Model Predictive
 * Control (MPC) handle for closed-loop real-time control.
 *
 * @param {(x: Float64Array, u: Float64Array) => number[]|Float64Array} stepFn
 * @param {(x: Float64Array, u: Float64Array, t: number) => number} stageCostFn
 * @param {(xT: Float64Array) => number} termCostFn
 * @param {{horizon?: number, stateDim?: number, controlDim?: number, maxIters?: number, uMin?: number[]|Float64Array, uMax?: number[]|Float64Array}} opts
 * @returns {MpcHandle}
 */
bro.prob.createMpc = function(stepFn, stageCostFn, termCostFn, opts) {};

/**
 * Analytical contact-aware receding-horizon Box-iLQR MPC over a live
 * `bro.dynamics` Box3D world. Linearizes each horizon step directly via Box3D's
 * substep-unrolled `b3DiffStepJacobian` (handling contacts, sliding Coulomb
 * friction, gyroscopic torque, and rigid joints) and JIT-compiles `stageCostFn`
 * / `termCostFn` via `bro.ad`. `mpc.solve(opts?)` steps the whole world for its
 * rollouts, starting each from, and returning the world to, every body's state as
 * it was: pose, velocities, the forces and torques applied for the next step, and
 * sleep. Contact warm-starting is not saved, so the next real step of a body
 * resting on another can differ by solver round-off (hundredths of a millimetre).
 * `converged` is true when the last step improved the cost by under 1e-6 (relative).
 *
 * State layout per controlled body (13 scalars): `[px, py, pz, qx, qy, qz, qw,
 * vx, vy, vz, wx, wy, wz]`. Control layout per body: 3 scalars (`force` or
 * `torque`) or 6 scalars (`wrench`). Like `tape.stepDynamics`, Box3D's static
 * sticking regime has zero local force sensitivity (`B = 0`) until sliding, and
 * soft-constraint positional compliance is held fixed at the step start.
 *
 * @param {Object} world - live `bro.dynamics` World handle
 * @param {number[]} bodyIds - controlled dynamic body IDs
 * @param {(x: Float64Array, u: Float64Array, t: number) => number} stageCostFn
 * @param {(xT: Float64Array) => number} termCostFn
 * @param {{horizon?: number, dt?: number, substeps?: number, controlMode?: 'force'|'torque'|'wrench', maxIters?: number, uMin?: number[]|Float64Array, uMax?: number[]|Float64Array}} [opts]
 * @returns {{solve(solveOpts?: {maxIters?: number, eps?: number, uMin?: number[]|Float64Array, uMax?: number[]|Float64Array}): {action: Float64Array, states: Float64Array[], controls: Float64Array[], initialCost: number, finalCost: number, converged: boolean, iterations: number, usedJitAd: boolean, usedAnalyticalBox3d: boolean, activeContacts: number, activeJoints: number}, reset(): void, usedAnalyticalBox3d: boolean, usedJitCosts: boolean, stateDim: number, controlDim: number, horizon: number}}
 */
bro.prob.createMpcFromWorld = function(world, bodyIds, stageCostFn, termCostFn, opts) {};

/**
 * Differentiable runtime auto-tuner maximizing `quality(knobs)` subject to
 * `costMs(knobs) <= budgetMs` and box bounds `[min, max]` via augmented-Lagrangian
 * projected Adam. Accepts either a callback returning `{ quality, costMs,
 * gradQuality, gradCostMs }` or `{ qualityFn, costFn }` pure numeric JS functions
 * (auto-JIT compiled via `bro.ad`), with an optional `onUpdate(knobs)` live hook.
 * Returns the highest-quality iterate whose cost was within the budget, with
 * `budgetSatisfied: true`; if no iterate met the budget, the last one, with `false`.
 *
 * @param {Function|{qualityFn: Function, costFn: Function}} evalFnOrSpec
 * @param {number[]|Float64Array} knobs0
 * @param {{budgetMs?: number, min?: number[], max?: number[], steps?: number, lr?: number, penalty?: number, onUpdate?: (knobs: Float64Array) => void}} [opts]
 * @returns {{knobs: Float64Array, quality: number, costMs: number, budgetSatisfied: boolean, usedJitAd: boolean}}
 */
bro.prob.autoTune = function(evalFnOrSpec, knobs0, opts) {};

/**
 * Short-Horizon Actor-Critic (SHAC) trainer over a live `bro.dynamics` world.
 * The actor (a one-hidden-layer tanh MLP, outputs scaled by `actionScale`)
 * acts on the controlled bodies for `horizon` steps through Box3D's
 * differentiable step; the policy gradient flows back through the steps and
 * the reward, bootstrapped at the end by a target critic (`gamma^horizon *
 * V(x_H)`), and the actor ascends it by Adam. The critic (same shape, linear
 * output) is fitted `criticIters` times to TD(`tdLambda`) returns, and its
 * target follows it by `polyak`. Each update's window starts where the last
 * one ended, so the windows run along one trajectory: an episode starts from
 * the live world and ends after `episodeLength` steps or at a non-finite
 * state. Every call (`trainStep`, `train`, `evalRollout`) saves and restores a
 * full bit-exact Box3D world snapshot (bodies, joints, contact warm-start
 * impulses, broadphase) via an RAII guard, so the live world is left untouched
 * even if `rewardFn` throws or returns a non-finite value.
 *
 * The default learning rates are careful ones. Pushing a box to a mark and holding
 * it there takes some 200 updates with them, and some 50 with `actorLr` 0.02 and
 * `criticLr` 0.01: when `history` still climbs slowly, raise them.
 *
 * `rewardFn(state, action, step)` returns the reward to maximize: `state` has
 * 13 numbers a body (`[pos.xyz, quat.xyzw, linVel.xyz, angVel.xyz]`), `action`
 * 3 a body (`'force'` or `'torque'`) or 6 (`'wrench'`: force then torque), and
 * `step` counts from the episode's start. It is compiled for its gradient when
 * `bro.ad` can (`usedJitReward`), otherwise differenced.
 *
 * @param {Object} world - live `bro.dynamics.World`
 * @param {number|number[]} bodyIds - controlled body handle(s)
 * @param {(state: Float64Array, action: Float64Array, step: number) => number} rewardFn
 * @param {{horizon?: number, episodeLength?: number, dt?: number, substeps?: number, controlMode?: 'force'|'torque'|'wrench', actionScale?: number, hiddenSize?: number, gamma?: number, tdLambda?: number, actorLr?: number, criticLr?: number, polyak?: number, criticIters?: number, gradClip?: number, reg?: number, seed?: number}} [opts] - defaults horizon 16, episodeLength 4 horizons, dt 1/60, substeps 2, 'force', actionScale 15, hiddenSize 32, gamma 0.99, tdLambda 0.95, actorLr 3e-3, criticLr 5e-3, polyak 0.05, criticIters 4, gradClip 5, reg 1e-5, seed 42
 * @returns {ShacTrainer}
 */
bro.prob.createShacTrainer = function(world, bodyIds, rewardFn, opts) {};

/** What `bro.prob.createShacTrainer` returns. */
class ShacTrainer {
    /** @readonly @type {number} */ horizon;
    /** @readonly @type {number} 13 per body */ stateDim;
    /** @readonly @type {number} */ controlDim;
    /** @readonly @type {boolean} whether the reward's gradient is compiled */ usedJitReward;

    /** One update (one window). @returns {{episodeReward: number, actorGradNorm: number, criticLoss: number, terminalValue: number}} `episodeReward` is the window's undiscounted reward */
    trainStep() {}

    /** `updates` updates (default 50, at most 5000), and the actor that did best is kept: every fifth update a whole episode (`episodeLength` steps) is run from the live world. @param {number} [updates] @returns {{initialReward: number, finalReward: number, updates: number, history: number[]}} what a whole episode came to before and by the actor kept; `history`: each update's window's reward */
    train(updates) {}

    /** The actor's action for `state`, or for the live world's state when left out. @param {ArrayLike<number>} [state] @returns {Float64Array} */
    act(state) {}

    /** The critic's value of `state`, or of the live world's state. @param {ArrayLike<number>} [state] @returns {number} */
    value(state) {}

    /** Run the actor from the live world's state for `steps` steps (default `horizon`, at most 2000), then restore the full world snapshot. Throws if `rewardFn` fails or returns non-finite. @param {number} [steps] @returns {{totalReward: number, steps: number, finalState: Float64Array}} */
    evalRollout(steps) {}

    /** Export actor, critic, and target-critic weights plus metadata as a plain JSON-serializable object. @returns {{stateDim: number, controlDim: number, hiddenSize: number, actionScale: number, actor: {inDim: number, hidDim: number, outDim: number, W1: number[], b1: number[], W2: number[], b2: number[]}, critic: {inDim: number, hidDim: number, outDim: number, W1: number[], b1: number[], W2: number[], b2: number[]}, targetCritic: {inDim: number, hidDim: number, outDim: number, W1: number[], b1: number[], W2: number[], b2: number[]}}} */
    exportPolicy() {}

    /** Atomically validate and load weights exported by `exportPolicy()` (resets Adam moments and carried episode state; throws RangeError without mutating weights on dimension mismatch or non-finite values). @param {Object} policy @returns {boolean} */
    loadPolicy(policy) {}
}
