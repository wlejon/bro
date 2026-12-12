/**
 * bro.lm.loadReflex & bro.lm.loadReflexTrainer: standalone cache-resident
 * sub-millisecond Qwen4-distilled micro-reflex decoders, batched shared-prefix
 * candidate scoring, multi-slot LRU prefix caching, live SMT validator masking,
 * and in-process online DAgger micro-fine-tuning.
 *
 * Companion to `docs/lm-api.js` (same `bro.lm` namespace).
 */

/**
 * Result pair returned by `bro.lm.loadReflex`.
 * @typedef {Object} LMReflexPair
 * @property {LMReflexModel} model
 * @property {QwenTokenizer} tokenizer
 */

/**
 * Result pair returned by `bro.lm.loadReflexTrainer`.
 * @typedef {Object} LMReflexTrainerPair
 * @property {LMReflexTrainer} trainer
 * @property {QwenTokenizer} tokenizer
 */

/**
 * Result returned by `LMReflexModel.scoreCandidates`.
 * @typedef {Object} CandidateScoreResult
 * @property {number} bestIndex            Index of the highest-scoring valid candidate (`-1` if none valid)
 * @property {number} validCount           Number of candidates passing `validMask` (or `N` if unmasked)
 * @property {Float32Array} scores         Combined fused score (or sigmoid probability when unmasked/no rollout); `-Infinity` for invalid entries
 * @property {Float32Array} policyScores   Raw policy sigmoid probability `sigmoid(logit[pos] - logit[neg])` per candidate
 * @property {Float32Array} [policyMargins] Raw policy log-odds before rollout fusion
 * @property {Float32Array} margins        Fused log-odds (`policyMargin + rolloutWeight * rolloutScore`, `-Infinity` if masked out)
 */

/**
 * Options for `LMReflexModel.scoreCandidates`.
 * @typedef {Object} ScoreCandidatesOptions
 * @property {(number|string)} [posToken=' yes']                     Positive class token id or single-token string
 * @property {(number|string)} [negToken=' no']                      Negative class token id or single-token string
 * @property {(Uint8Array|Int32Array|Array<boolean|number>)} [validMask] Per-candidate SMT feasibility mask (`0`/false = disallowed)
 * @property {(Float32Array|Array<number>|GpuTensor)} [rolloutScores] Per-candidate GPU physics/raycast rollout value bonus
 * @property {number} [rolloutWeight=1.0]                            Weight applied to `rolloutScores` when fusing with policy margins
 */

/**
 * Options for `bro.lm.loadReflexTrainer`.
 * @typedef {Object} ReflexTrainerOptions
 * @property {string} [device]           Target device (`'auto'`, `'vulkan'`, `'cuda'`, `'cpu'`)
 * @property {string} [tokenizerPath]    Override path to `tokenizer.json`
 * @property {number} [lr=5e-4]          AdamW learning rate
 * @property {number} [weightDecay=0.01] Weight decay factor
 * @property {number} [labelSmoothing=0.02] Label smoothing (non-copy models)
 */

/**
 * Metrics returned by `LMReflexTrainer.trainStep`.
 * @typedef {Object} ReflexTrainMetrics
 * @property {number} loss          Mean cross-entropy loss across active target tokens
 * @property {number} activeTokens  Number of supervised target tokens in the batch
 * @property {number} step          Cumulative optimizer step count
 */

/**
 * Standalone cache-resident Qwen4-distilled sub-millisecond reflex decoder
 * (`bro.lm.loadReflex`). Runs completely independently with zero 35B teacher
 * weights resident, supports multi-slot LRU KV/copy-key prefix caching,
 * open-vocabulary pointer-generator copy heads (including optional `copy_wk_next`),
 * hard `Grammar` constraints, live mid-generation `VerifiedValidator` SMT masking,
 * and batched shared-prefix candidate scoring (`scoreCandidates`).
 */
class LMReflexModel {

  /** Full tokenizer vocabulary size. @readonly @type {number} */
  vocabSize;

  /** Shortlist output head vocabulary size. @readonly @type {number} */
  shortlistSize;

  /** Hidden dimension size. @readonly @type {number} */
  hiddenSize;

  /** Number of transformer layers. @readonly @type {number} */
  numLayers;

  /** Default stop token id. @readonly @type {number} */
  eosId;

  /** Mean top1-top2 logit margin (nats) across multi-option choice steps of the last `generate()`. @readonly @type {number} */
  lastMargin;

  /** Minimum top1-top2 logit margin (nats) across multi-option choice steps of the last `generate()`. @readonly @type {number} */
  lastMinMargin;

  /** Number of leading prompt tokens reused from the LRU prefix cache on the last `generate()`. @readonly @type {number} */
  lastPrefixHit;

  /** Current multi-slot LRU prefix cache capacity (`1..16`, default `6`). @readonly @type {number} */
  cacheSlots;

  /**
   * Configure the multi-slot LRU prefix cache capacity (clamped to `1..16`).
   * @param {number} n - Number of persistent prefix cache slots
   * @returns {number} Effective slot count
   */
  setCacheSlots(n) {}

  /**
   * Clear all LRU prefix cache slots while preserving allocated GPU buffers and captured decode graphs.
   * @returns {void}
   */
  resetCache() {}

  /**
   * Run synchronous sub-millisecond autoregressive generation with optional
   * `opts.grammar` and live mid-generation `opts.validator` / `opts.validatorContext`.
   *
   * @param {(Array<number>|Int32Array)} promptIds - Input prompt token ids
   * @param {GenerateOptions} [opts] - Sampling, stopping, grammar, and validator options
   * @returns {Int32Array} Generated token ids (excluding prompt)
   */
  generate(promptIds, opts) {}

  /**
   * Score `N` candidate continuations sharing a common prefix in one packed
   * varlen GPU forward pass (`sharedPrefix + candidates[i]`), optionally fused
   * with an SMT `validMask` and GPU physics/raycast `rolloutScores`.
   *
   * @param {(string|Array<number>|Int32Array)} sharedPrefix - Shared prefix string or token ids
   * @param {Array<(string|Array<number>|Int32Array)>} candidates - Per-candidate suffix strings or token id lists
   * @param {ScoreCandidatesOptions} [opts] - Scoring tokens, SMT `validMask`, and `rolloutScores`
   * @returns {CandidateScoreResult} Batched scores, raw/fused margins, valid count, and best candidate index
   */
  scoreCandidates(sharedPrefix, candidates, opts) {}

  /**
   * Measure isolated single-token VulkanGraph decode latency in ms/token.
   *
   * @param {number} [steps=128] - Number of benchmark decode steps
   * @returns {number} Mean latency in milliseconds per token
   */
  benchStepMs(steps) {}

}

/**
 * In-library online DAgger / micro-fine-tuning trainer for `LMReflexModel` checkpoints
 * (`bro.lm.loadReflexTrainer`). Keeps FP32 trainable GPU tensors and AdamW state
 * in-process and exports updated checkpoints directly to `LMReflexModel`.
 */
class LMReflexTrainer {

  /** Cumulative AdamW optimizer step count. @readonly @type {number} */
  step;

  /** True if the loaded checkpoint includes a pointer-generator copy head. @readonly @type {boolean} */
  hasCopyHead;

  /** Current AdamW learning rate (readable and writable). @type {number} */
  lr;

  /**
   * Run one varlen GPU forward/backward + AdamW update over a batch of examples.
   * Each example is `{ prompt, target }` (strings encoded via the paired tokenizer)
   * or `{ promptIds, targetIds }` (token id arrays / `Int32Array`).
   *
   * @param {Array<{prompt?: string, target?: string, promptIds?: (Array<number>|Int32Array), targetIds?: (Array<number>|Int32Array)}>} examples
   * @param {{lr?: number}} [opts] - Optional per-step learning rate override
   * @returns {ReflexTrainMetrics}
   */
  trainStep(examples, opts) {}

  /**
   * Write the current updated checkpoint (`config.json`, `model.safetensors`,
   * and `tokenizer.json`) to `outDir` (requires write access).
   *
   * @param {string} outDir - Destination checkpoint directory
   * @returns {void}
   */
  save(outDir) {}

  /**
   * Snapshot the trainer's current weights into a live `LMReflexModel` handle
   * ready for VulkanGraph-accelerated inference.
   *
   * @returns {LMReflexModel}
   */
  loadModel() {}

  /**
   * Synchronize live FP32 trained weights directly on-GPU (D2D cast + copy) into
   * an existing `LMReflexModel` instance and flush its KV prefix cache with zero disk I/O.
   *
   * @param {LMReflexModel} model - Existing target model with matching architecture and device
   * @returns {boolean}
   */
  syncToModel(model) {}

}

/**
 * Initialize a fresh standalone byte-level BPE `LMReflexModel` checkpoint directory
 * (`config.json`, `tokenizer.json`, `model.safetensors`) ready for `loadReflex` and
 * `loadReflexTrainer`.
 *
 * @param {string} outDir - Destination checkpoint directory
 * @param {{hidden?: number, intermediate?: number, layers?: number, heads?: number,
 *          pleBuckets?: number, seed?: number, withCopyHead?: boolean, withCopyNext?: boolean,
 *          copyDim?: number}} [opts]
 * @returns {string} Resolved checkpoint directory path
 */
bro.lm.initReflexCheckpoint = function(outDir, opts) {};

/**
 * Load a standalone cache-resident Qwen4-distilled micro-reflex decoder
 * (`brolm_qwen4_reflex_micro` checkpoint directory with `config.json`,
 * `model.safetensors`, and `tokenizer.json`). Runs at >2,000 tok/s with zero
 * 35B teacher weights loaded.
 *
 * @param {string} reflexDir - Directory containing reflex `config.json`, `model.safetensors`, and `tokenizer.json`
 * @param {LoadModelOptions} [opts] - Optional `device` and `tokenizerPath` overrides
 * @returns {LMReflexPair} Paired standalone reflex model and Qwen tokenizer
 */
bro.lm.loadReflex = function(reflexDir, opts) {};

/**
 * Load a `brolm_qwen4_reflex_micro` checkpoint into an in-library `LMReflexTrainer`
 * for online DAgger micro-updates directly from JavaScript.
 *
 * @param {string} reflexDir - Source checkpoint directory
 * @param {ReflexTrainerOptions} [opts] - Optimizer and device options
 * @returns {LMReflexTrainerPair} Paired trainer and Qwen tokenizer
 */
bro.lm.loadReflexTrainer = function(reflexDir, opts) {};
