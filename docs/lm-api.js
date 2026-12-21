/**
 * =============================================================================
 * bro.lm - Language-model text generation & cross-modal machine learning
 * =============================================================================
 *
 * Backed by brolm (tokenizers + transformer text models) on top of brotensor.
 * Defaults to the best GPU (brotensor's default device: CUDA, Metal, then Vulkan), else CPU; pass { device: 'cpu' }
 * to force the CPU backend.
 *
 * Generation model families (plus the NLLB-200 translator and CLIP/T5 encoders):
 *   - Qwen3 (loadQwen): GGUF checkpoint, Qwen BPE tokenizer, ChatML chat
 *     template. The original surface.
 *   - Mistral 3.1 text (loadMistral): quantized GGUF + native "tekken"
 *     tokenizer (tekken.json), [INST] chat template. Returns paired { model, tokenizer }.
 *   - Gemma-2 (loadGemma2): HF checkpoint dir (config.json + tokenizer.json +
 *     *.safetensors shards), google/gemma-2-2b. Same { model, tokenizer } pair.
 *   - Any Hugging Face decoder (loadHf): a checkpoint dir (config.json +
 *     *.safetensors) read by brolm's generic reader - Llama, Qwen2/3,
 *     SmolLM, Gemma, GPT-2, and Qwen4's hybrid mixture of experts - with
 *     its byte-level BPE tokenizer.json (beside the weights or in
 *     tokenizer-compat/). Returns { model, tokenizer }.
 *   - Qwen3.5 (loadQwen35): safetensors checkpoint dir driven by brolm's VLM
 *     driver (hybrid full/linear-attention decoder, M-RoPE).
 *   - Qwen3-VL (loadQwen3VL): safetensors checkpoint dir driven by brolm's VLM
 *     driver: dense (plain GQA, full-rotary M-RoPE) decoder plus vision tower.
 *   - NLLB-200 (loadNllb): machine translation between 200+ FLORES-200 languages.
 *   - CLIP (loadClip): ViT-L/14 cross-modal scorer (text <-> image similarity).
 *   - T5 (loadT5): encoder-only text encoder (T5-XXL, Flux text conditioning).
 *   - ModernBERT (loadModernBert): bidirectional text encoder (8192-token
 *     context, alternating global / 128-token sliding attention) for text
 *     embeddings; a Hugging Face ModernBERT directory or a Laya checkpoint's
 *     encoder.
 *   - Laya (loadLaya / loadLayaAsync): a realtime decision model - typed
 *     choice / score / yes-no questions about a state, calibrated
 *     probabilities in one forward pass, served by a request scheduler that
 *     batches concurrent calls across GPUs. Documented in laya-api.js: what
 *     it is good and bad at, escalation, latency under load.
 *
 * Permissions: every loader asks read access for each path it is given (a
 * model directory covers what is in it) before opening anything; an app
 * without it gets an Error with code 'EACCES' and `path` (name
 * 'PermissionRevoked' for a revoked grant), thrown from the call, onReady
 * form included. Nothing in bro.lm writes a file.
 *
 * @example
 *   // --- Qwen3 Text Generation ----------------------------------------------
 *   const { model, tokenizer } = bro.lm.loadQwen('../brolm/weights/Qwen3-0.6B-GGUF/Qwen3-0.6B-BF16.gguf');
 *   const prompt = tokenizer.applyChatTemplate([
 *     { role: 'system', content: 'You are concise. Reply in one short sentence.' },
 *     { role: 'user', content: 'Say hello to a new friend named Bro.' },
 *   ], true);
 *   const promptIds = tokenizer.encode(prompt);
 *   model.allocateCache(promptIds.length + 64);
 *   const newIds = model.generate(promptIds, {
 *     maxNewTokens: 40,
 *     eosId: tokenizer.imEndId,
 *     sampling: { temperature: 0.7, topK: 40, topP: 0.95, seed: 42 },
 *   });
 *   const reply = tokenizer.decode(newIds);
 *   console.log(reply.trim());
 *
 * @example
 *   // --- Streaming Generation -----------------------------------------------
 *   const { model, tokenizer } = bro.lm.loadQwen('../brolm/weights/Qwen3-0.6B-GGUF/Qwen3-0.6B-BF16.gguf');
 *   const prompt = tokenizer.applyChatTemplate([
 *     { role: 'user', content: 'Count from 1 to 5.' },
 *   ], true);
 *   const promptIds = tokenizer.encode(prompt);
 *   const acc: number[] = [];
 *   let shown = '';
 *   model.generateStream(promptIds, {
 *     maxNewTokens: 40,
 *     eosId: tokenizer.imEndId,
 *     sampling: { temperature: 0.7, topK: 40, topP: 0.95, seed: 42 },
 *   }, (id) => {
 *     acc.push(id);
 *     const text = tokenizer.decode(acc);
 *     const delta = text.slice(shown.length);
 *     shown = text;
 *     if (delta) console.log(delta);
 *     return true;
 *   });
 *
 * @example
 *   // --- Async Generation (All Families) ------------------------------------
 *   const { model, tokenizer } = bro.lm.loadQwen('../brolm/weights/Qwen3-0.6B-GGUF/Qwen3-0.6B-BF16.gguf');
 *   const promptIds = tokenizer.encode('Hello world');
 *   const h = bro.lm.generate(model, promptIds, {
 *     maxNewTokens: 256,
 *     eosId: tokenizer.imEndId,
 *     sampling: { temperature: 0.7, topK: 40, topP: 0.95 },
 *     onToken: (id) => {},
 *     onDone: (ids) => {
 *       console.log(ids);
 *     },
 *   });
 *   h.cancel();
 *
 * @example
 *   // --- Mistral 3.1 --------------------------------------------------------
 *   const mis = bro.lm.loadMistral(
 *     '../brolm/weights/Mistral-Small-3.1-24B-Instruct-2503-GGUF/mistralai_Mistral-Small-3.1-24B-Instruct-2503-Q4_K_M.gguf',
 *     { tokenizerPath: '../brolm/weights/Mistral-Small-3.1-24B-Instruct-2503/tekken.json' });
 *   const mPrompt = mis.tokenizer.applyChatTemplate(
 *     [{ role: 'user', content: 'One-sentence fun fact about owls.' }], true);
 *   const mIds = mis.model.generate(mis.tokenizer.encode(mPrompt, false), {
 *     maxNewTokens: 64,
 *     eosId: mis.tokenizer.eosId,
 *     sampling: { temperature: 0 },
 *   });
 *   console.log(mis.tokenizer.decode(mIds));
 *
 * @example
 *   // --- Gemma-2 ------------------------------------------------------------
 *   const gem = bro.lm.loadGemma2('../brolm/weights/gemma-2-2b');
 *   const gIds = gem.model.generate(
 *     gem.tokenizer.encode('The capital of France is'), {
 *       maxNewTokens: 16,
 *       eosId: gem.tokenizer.eosId,
 *       sampling: { temperature: 0 },
 *     });
 *   console.log(gem.tokenizer.decode(gIds));
 *
 * @example
 *   // --- Qwen3.5 & Vision ---------------------------------------------------
 *   const q35 = bro.lm.loadQwen35('../brolm/weights/Qwen3.5-0.8B');
 *   const ids35 = q35.generate(
 *     '<|im_start|>user\\nOne-word answer: capital of France?<|im_end|>\\n<|im_start|>assistant\\n',
 *     { maxNewTokens: 16, sampling: { temperature: 0 } });
 *   console.log(q35.decode(ids35));
 *
 * @example
 *   // --- NLLB-200 Machine Translation ---------------------------------------
 *   const nllb = bro.lm.loadNllb('../brolm/weights/nllb-200-distilled-600M');
 *   console.log(nllb.translate('Hello, world!', 'eng_Latn', 'fra_Latn'));
 *
 * @example
 *   // --- CLIP Cross-Modal Scoring -------------------------------------------
 *   const clip = bro.lm.loadClip({
 *     vocabPath: '../clip-vit-large-patch14/vocab.json',
 *     mergesPath: '../clip-vit-large-patch14/merges.txt',
 *     weightsPath: '../clip-vit-large-patch14/model.safetensors',
 *   });
 *   const emb = clip.encodeText('a photo of an astronaut riding a horse');
 *   console.log(emb);
 *
 * @example
 *   // --- T5 Encoder ---------------------------------------------------------
 *   const t5 = bro.lm.loadT5({
 *     tokenizerPath: '../FLUX.1-schnell/tokenizer_2/tokenizer.json',
 *     shards: [
 *       '../FLUX.1-schnell/text_encoder_2/model-00001-of-00002.safetensors',
 *       '../FLUX.1-schnell/text_encoder_2/model-00002-of-00002.safetensors',
 *     ],
 *     maxLength: 256,
 *   });
 *   const t5enc = t5.encode('a serene mountain lake at dawn');
 *   console.log(t5enc.length, 'tokens', t5enc.dim, 'dims');
 *
 * @example
 *   // --- ModernBERT Encoder -------------------------------------------------
 *   const bert = bro.lm.loadModernBert('../ModernBERT-large');
 *   const { pooled } = bert.encode('Please refund the duplicate charge.', { pooling: 'mean' });
 *   console.log(pooled.length);  // bert.hiddenSize
 */

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * Chat message turn representation for applyChatTemplate.
 * @typedef {Object} ChatMessage
 * @property {string} role
 * @property {string} content
 */

/**
 * Autoregressive sampling configuration options. The penalty knobs may also
 * sit directly on the GenerateOptions object (camelCase or snake_case).
 * Penalties read the whole context (prompt + generated ids).
 * @typedef {Object} SamplingOptions
 * @property {number} [temperature=1] - <= 0 is greedy (argmax)
 * @property {number} [topK=0] - 0 disables
 * @property {number} [topP=1] - >= 1 disables
 * @property {number} [minP=0] - keep tokens with p >= minP * max p; 0 disables
 * @property {number} [repetitionPenalty=1] - 1 disables
 * @property {number} [frequencyPenalty=0]
 * @property {number} [presencePenalty=0]
 * @property {number} [penaltyLastN=64] - context window the penalties see; 0 = all (LMModel only)
 * @property {number} [dryMultiplier=0] - DRY n-gram repetition penalty; 0 disables (LMModel only)
 * @property {number} [dryBase=1.75] - (LMModel only)
 * @property {number} [dryAllowedLength=2] - (LMModel only)
 * @property {(number|bigint)} [seed=0]
 */

/**
 * Text and multimodal generation options.
 * @typedef {Object} GenerateOptions
 * @property {number} [maxNewTokens=64]
 * @property {number} [eosId] - Stop token. LMModel defaults to its paired
 *   tokenizer's end-of-turn id (`model.eosId`); pass -1 to never stop on one.
 * @property {boolean} [stopOnEos=true]
 * @property {SamplingOptions} [sampling]
 * @property {Grammar} [grammar] - Constrain the output (LMModel, Qwen35Model,
 *   Qwen3VLModel, LMReflexModel): every step is masked so the text conforms. Control tokens
 *   (a special with no text) are never allowed, and the stop token only once
 *   the grammar accepts; with stopOnEos false the decode ends when the
 *   grammar is complete. Generation works on a copy of the grammar's state,
 *   so one Grammar serves any number of calls.
 * @property {VerifiedValidator} [validator] - Optional SMT constraint validator
 *   (`bro.lm.createVerifiedValidator`). On `LMReflexModel`, masks infeasible
 *   field values mid-generation as each `"<field>":` is entered.
 * @property {string} [validatorContext] - Optional JSON object of pre-bound
 *   context fields passed alongside `opts.validator`.
 * @property {(Object|Array<Object>)} [images] - Qwen35Model / Qwen3VLModel, and
 *   an LMModel that sees (`model.hasVision`): `{ data, width, height }` RGBA
 *   images. For an LMModel each stands at one image placeholder token of the
 *   prompt, in order, and may carry `next`, a second `{ data, width, height }`
 *   of the same size: the two are then consecutive frames of a video and stand
 *   at a video placeholder.
 * @property {number} [maxPixels=1048576] - LMModel: a larger image is scaled
 *   down to this many pixels
 * @property {number} [keepPrefix=0] - LMModel from loadHf: how many leading
 *   prompt ids later prompts will begin with too (a system prompt, say). The
 *   model keeps its state there, at the end of the prompt and at the end of
 *   the reply, and a later prompt that begins with the same ids and images
 *   reads on from the longest of them. Three such places are kept: the first
 *   one asked for and the latest two.
 * @property {number} [draftStep] - LMModel with an attached speculative draft
 *   model (`model.hasDraft`): override speculative lookahead steps K for this
 *   call (0 disables speculative drafting; 1..8 sets K).
 * @property {number} [draftMargin=0] - LMModel with speculative drafting:
 *   greedy verification logit-margin relaxation in nats
 *   (`max_logit - logit[draft_tok] <= draftMargin`, while still enforcing
 *   `opts.grammar`); 0 is exact lossless verification.
 * @property {number} [draftStopMargin=0] - LMModel with speculative drafting:
 *   confidence-adaptive lookahead early-stop threshold (`top1 - top2` shortlist
 *   logit margin at draft step `j >= 1`); 0 always drafts fixed K steps.
 * @property {Function} [onToken] - `(id) => boolean|void`; returning false stops
 * @property {Function} [onDone] - bro.lm.generate: `(ids, { cancelled, error? })`,
 *   also after cancel() with the ids produced so far. For an LMModel the info
 *   also has `promptTokens` (an image's rows each counted), `reusedTokens` (of
 *   them, how many were kept from an earlier prompt) and `promptMs` (reading
 *   the rest)
 * @property {Function} [onError] - bro.lm.generate: `(message)` on a failure
 *   (without it the failure rides onDone's `info.error`)
 */

/**
 * Model loading options for causal LM backends. Relative paths resolve
 * against the app directory.
 * @typedef {Object} LoadModelOptions
 * @property {string} [device] - 'cuda' | 'vulkan' | 'metal' | 'cpu'; default brotensor's default device when it is a GPU, else CPU
 * @property {string} [tokenizerPath]
 * @property {string} [draftPath] - loadHf: optional speculative draft model
 *   directory (e.g. a distilled EAGLE-PLE or compressed Qwen4-MTP micro-drafter)
 *   for lossless speculative decoding. Requires files read access.
 * @property {number} [draftStep=4] - loadHf: default speculative lookahead steps
 *   K when `draftPath` is provided (0 disables; 1..8 sets K).
 * @property {boolean} [q4Trunk=false] - loadHf: quantize large hybrid trunk
 *   projections (`cols >= 2048 && cols % 256 == 0`) to Q4_K instead of Q8_0 to
 *   reduce per-token DRAM bandwidth while keeping `lm_head` and small routing
 *   matrices at Q8_0/FP16.
 * @property {number} [maxSeqLen=4096] - Qwen3.5 / Qwen3-VL KV/state capacity
 * @property {Function} [onReady] - When given, the load runs on a worker
 *   thread and the loader returns an AsyncHandle at once; `onReady(result)`
 *   fires on a later tick with what the loader would have returned (the
 *   `{ model, tokenizer }` pair, or the model handle). Not fired after cancel().
 *   Supported by loadQwen, loadMistral, loadGemma2, loadHf, loadQwen35,
 *   loadQwen3VL, loadNllb.
 * @property {Function} [onError] - `(message)` when an async load fails
 */

/**
 * BPE Tokenizer loading options.
 * @typedef {Object} LoadTokenizerOptions
 * @property {string} vocabPath
 * @property {string} mergesPath
 */

/**
 * CLIP cross-modal scorer loading options.
 * @typedef {Object} LoadClipOptions
 * @property {string} vocabPath
 * @property {string} mergesPath
 * @property {string} [weightsPath]
 * @property {string} [textPath]
 * @property {string} [imagePath]
 * @property {string} [projectionPath]
 * @property {string} [textPrefix="text_model."]
 * @property {string} [visionPrefix="vision_model."]
 * @property {string} [projectionPrefix=""]
 * @property {string} [configPath] - HF CLIPModel config.json; default: a config.json beside
 *   weightsPath (else textPath, else vocabPath). Its text_config / vision_config set the
 *   architecture, projection_dim the shared width, and `hidden_act` the MLP activation
 *   ('quick_gelu', OpenAI CLIP and the default when absent; 'gelu', exact, for open_clip
 *   ViTs such as BioCLIP; 'gelu_new' / 'gelu_pytorch_tanh'). An unknown name throws.
 * @property {Object} [config] - the same keys as an object, applied over the file
 *   (camelCase accepted: { textConfig: { hiddenAct: 'gelu' } })
 * @property {number} [projectionDim]
 * @property {string} [device] - 'cuda' | 'vulkan' | 'metal' | 'cpu'; default brotensor's default device when it is a GPU, else CPU
 */

/**
 * T5 architectural dimension configuration overrides.
 * @typedef {Object} T5Config
 * @property {number} [vocabSize]
 * @property {number} [dModel]
 * @property {number} [dFf]
 * @property {number} [dKv]
 * @property {number} [numHeads]
 * @property {number} [numLayers]
 */

/**
 * T5 text encoder loading options.
 * @typedef {Object} LoadT5Options
 * @property {string} tokenizerPath
 * @property {string} [ggufPath]
 * @property {string} [weightsPath]
 * @property {Array<string>} [shards]
 * @property {string} [prefix=""]
 * @property {number} [maxLength=512]
 * @property {boolean} [quantizeWeights=false]
 * @property {T5Config} [config]
 * @property {string} [device] - 'cuda' | 'vulkan' | 'metal' | 'cpu'; default brotensor's default device when it is a GPU, else CPU
 */

/**
 * Per-call encoding options for T5.
 * @typedef {Object} T5EncodeOptions
 * @property {number} [maxLength]
 */

/**
 * Flattened hidden state tensor result from T5 text encoder.
 * @typedef {Object} T5EncodeResult
 * @property {Float32Array} data
 * @property {number} length
 * @property {number} dim
 * @property {Int32Array} ids
 */

/**
 * ModernBERT loading options. Relative paths resolve against the app
 * directory; each path defaults to the Hugging Face layout, then the Laya one.
 * @typedef {Object} LoadModernBertOptions
 * @property {string} [device] - 'cuda' | 'vulkan' | 'metal' | 'cpu'; default brotensor's default device when it is a GPU, else CPU
 * @property {string} [configPath] - Default `<dir>/config.json`, else `<dir>/encoder/config.json`
 * @property {string} [tokenizerPath] - Default `<dir>/tokenizer.json`, else `<dir>/tokenizer/tokenizer.json`
 *   (a tokenizer_config.json beside it names the [CLS]/[SEP]/[PAD]/[MASK] roles)
 * @property {string} [weightsPath] - Default `<dir>/model.safetensors`
 * @property {string} [prefix] - Tensor-name prefix; found by probing `model.`, `encoder.`, then none
 * @property {number} [maxLength] - Longest sequence encode() accepts; at most (and by
 *   default) the config's max_position_embeddings
 * @property {Function} [onReady] - When given, the load runs on a worker and
 *   `onReady(model)` fires on a later bro.lm.tick; the call returns an AsyncHandle
 * @property {Function} [onError] - `(message)` on an async load failure
 */

/**
 * Per-call ModernBERT options (encode and tokenize).
 * @typedef {Object} ModernBertEncodeOptions
 * @property {boolean} [addSpecialTokens=true] - Wrap text as `[CLS] text [SEP]`, as
 *   the Hugging Face tokenizer does by default
 * @property {number} [maxLength] - Cut the ids to this many (both specials kept);
 *   1..model.maxLength
 * @property {string} [pooling="none"] - encode(): also return `pooled`, the
 *   `'cls'` row or the `'mean'` over every row (specials included)
 */

/**
 * ModernBERT last hidden state.
 * @typedef {Object} ModernBertEncodeResult
 * @property {Float32Array} data - `length * dim`, row-major, one row per id
 * @property {number} length
 * @property {number} dim
 * @property {Int32Array} ids - The ids encoded
 * @property {Float32Array} [pooled] - `dim` values, when opts.pooling is 'cls' or 'mean'
 */

/**
 * Options for NLLB-200 beam-search translation.
 * @typedef {Object} NllbTranslateOptions
 * @property {number} [numBeams=5]
 * @property {number} [maxNewTokens=200]
 * @property {number} [lengthPenalty=1]
 * @property {Function} [onDone]
 * @property {Function} [onError]
 */

/**
 * Result pair returned by loadQwen containing model and tokenizer.
 * @typedef {Object} LMModelPair
 * @property {LMModel} model
 * @property {QwenTokenizer} tokenizer
 */

/**
 * Result pair returned by loadMistral containing model and tokenizer.
 * @typedef {Object} MistralModelPair
 * @property {LMModel} model
 * @property {MistralTokenizer} tokenizer
 */

/**
 * Result pair returned by loadGemma2 containing model and tokenizer.
 * @typedef {Object} GemmaModelPair
 * @property {LMModel} model
 * @property {GemmaTokenizer} tokenizer
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * Asynchronous job handle with cancellation support. Callbacks of the job
 * fire on the thread that started it, when bro.lm.tick() runs (bro's frame
 * pump does this) or inside wait().
 */
class AsyncHandle {

  /**
   * True once the job finished and its callbacks ran.
   * @readonly
   * @type {boolean}
   */
  done;

  /**
   * True once cancel() was called.
   * @readonly
   * @type {boolean}
   */
  cancelled;

  /**
   * Cancel the in-flight background job (a generation stops within one token).
   */
  cancel() {}

  /**
   * Block until the job finished, delivering its callbacks meanwhile.
   */
  wait() {}

}

/**
 * A decoding constraint for GenerateOptions.grammar (LMModel, Qwen35Model,
 * Qwen3VLModel). Built by the
 * static factories only (`new Grammar()` throws). The instance methods drive
 * the object's own state, for validating text by hand; generation never
 * advances the object it is given.
 *
 * @example
 *   const g = bro.lm.Grammar.jsonSchema({ type: 'object',
 *     properties: { mood: { enum: ['happy', 'sad'] } }, required: ['mood'] });
 *   const ids = model.generate(promptIds, { maxNewTokens: 32, grammar: g });
 */
class Grammar {

  /**
   * Regular expression: literals, classes [a-z] [^0-9], \d \w \s, `.`, `|`,
   * groups, and the quantifiers * + ? {n} {m,n} {m,}.
   * @param {string} pattern
   * @returns {Grammar}
   */
  static regex(pattern) {}

  /**
   * BNF / EBNF: `rule ::= expression` lines; the start rule is `root` (or the first).
   * @param {string} text
   * @returns {Grammar}
   */
  static bnf(text) {}

  /**
   * A JSON Schema (text, or an object that is JSON.stringify'd): object
   * properties, required, types, enums, string patterns.
   * @param {(string|Object)} schema
   * @returns {Grammar}
   */
  static jsonSchema(schema) {}

  /**
   * Exactly one of the given strings.
   * @param {Array<string>} options
   * @returns {Grammar}
   */
  static choice(options) {}

  /**
   * Exactly this string.
   * @param {string} text
   * @returns {Grammar}
   */
  static exact(text) {}

  /** @returns {Grammar} any JSON object */
  static jsonObject() {}
  /** @returns {Grammar} any JSON array */
  static jsonArray() {}
  /** @returns {Grammar} any JSON value */
  static jsonValue() {}
  /** @returns {Grammar} a JSON string */
  static jsonString() {}
  /** @returns {Grammar} a JSON number */
  static jsonNumber() {}
  /** @returns {Grammar} a JSON integer */
  static jsonInteger() {}
  /** @returns {Grammar} true | false */
  static jsonBoolean() {}
  /** @returns {Grammar} null */
  static jsonNull() {}

  /**
   * Would appending `text` keep the state valid? Does not change the state.
   * @param {string} text
   * @returns {boolean}
   */
  canAccept(text) {}

  /**
   * Advance the state by `text`.
   * @param {string} text
   * @returns {boolean} false when `text` is not a valid continuation
   */
  accept(text) {}

  /**
   * Is the consumed text a complete match?
   * @returns {boolean}
   */
  isAccepted() {}

  /** Back to the initial state. */
  reset() {}

  /**
   * A copy in the current state.
   * @returns {Grammar}
   */
  clone() {}

}

/**
 * Qwen3 BPE Tokenizer handle.
 */
class QwenTokenizer {

  /**
   * Id of the <|im_end|> turn terminator (use as eosId).
   * @readonly
   * @type {number}
   */
  imEndId;

  /**
   * Id of the <|im_start|> role marker.
   * @readonly
   * @type {number}
   */
  imStartId;

  /**
   * End-of-sequence id (the <|im_end|> turn terminator).
   * @readonly
   * @type {number}
   */
  eosId;

  /**
   * Id of <|endoftext|>.
   * @readonly
   * @type {number}
   */
  endoftextId;

  /**
   * Vocabulary entries.
   * @readonly
   * @type {number}
   */
  vocabCount;

  /**
   * BPE merge rules.
   * @readonly
   * @type {number}
   */
  mergeCount;

  /**
   * BPE-encode a string to token ids.
   * Special-token literals in `text` (e.g. `<|im_start|>`) always encode
   * as their single ids.
   *
   * @param {string} text - Text string to encode
   * @param {boolean} [addSpecial=false] - Append <|endoftext|> (Qwen3 has no BOS)
   * @returns {Int32Array} Token ids
   */
  encode(text, addSpecial) {}

  /**
   * BPE-encode a string as plain text: a special-token literal in it is
   * encoded as the characters it is written with. For text from outside (a
   * user's words, a tool's result) that must not end a turn or begin one.
   *
   * @param {string} text - Text string to encode
   * @returns {Int32Array} Token ids
   */
  encodeOrdinary(text) {}

  /**
   * Decode token ids back to text string.
   *
   * @param {(Array<number>|Int32Array)} ids - Array of token ids or Int32Array
   * @returns {string} Decoded text
   */
  decode(ids) {}

  /**
   * Render an array of { role, content } messages into the Qwen chat format.
   *
   * @param {Array<ChatMessage>} messages - Array of chat turn messages
   * @param {boolean} [addGenerationPrompt] - Append assistant turn marker if true
   * @returns {string} Formatted prompt string
   */
  applyChatTemplate(messages, addGenerationPrompt) {}

}

/**
 * Mistral 3.1 native tekken BPE Tokenizer handle.
 */
class MistralTokenizer {

  /**
   * End of sequence token id.
   * @readonly
   * @type {number}
   */
  eosId;

  /**
   * Beginning of sequence token id.
   * @readonly
   * @type {number}
   */
  bosId;

  /**
   * Total vocabulary token count.
   * @readonly
   * @type {number}
   */
  vocabCount;

  /**
   * BPE-encode text to Int32Array token ids.
   *
   * @param {string} text - Text to encode
   * @param {boolean} [addSpecial] - Prepend BOS (<s>) token if true
   * @returns {Int32Array} Int32Array of token ids
   */
  encode(text, addSpecial) {}

  /**
   * Decode token ids back to text string.
   *
   * @param {(Array<number>|Int32Array)} ids - Token ids
   * @returns {string} Decoded text
   */
  decode(ids) {}

  /**
   * Render messages into Mistral's [INST] chat format.
   *
   * @param {Array<ChatMessage>} messages - Chat messages
   * @param {boolean} [addGenerationPrompt] - Append generation prompt if true
   * @returns {string} Formatted prompt string
   */
  applyChatTemplate(messages, addGenerationPrompt) {}

}

/**
 * Gemma-2 SentencePiece-BPE Tokenizer handle.
 */
class GemmaTokenizer {

  /**
   * End of sequence token id.
   * @readonly
   * @type {number}
   */
  eosId;

  /**
   * Beginning of sequence token id.
   * @readonly
   * @type {number}
   */
  bosId;

  /**
   * Padding token id.
   * @readonly
   * @type {number}
   */
  padId;

  /**
   * Unknown token id.
   * @readonly
   * @type {number}
   */
  unkId;

  /**
   * Total vocabulary token count.
   * @readonly
   * @type {number}
   */
  vocabCount;

  /**
   * BPE-encode text to Int32Array token ids.
   *
   * @param {string} text - Text to encode
   * @param {boolean} [addBos] - Prepend <bos> token if true (default true)
   * @returns {Int32Array} Int32Array of token ids
   */
  encode(text, addBos) {}

  /**
   * Decode token ids back to text string.
   *
   * @param {(Array<number>|Int32Array)} ids - Token ids
   * @returns {string} Decoded text
   */
  decode(ids) {}

  /**
   * True when `id` is a special token.
   * @param {number} id
   * @returns {boolean}
   */
  isSpecial(id) {}

}

/**
 * Llama-3 BPE Tokenizer handle.
 */
class Llama3Tokenizer {
  /** @readonly @type {number} */ bosId;
  /** @readonly @type {number} */ eosId;
  /** @readonly @type {number} */ endOfTextId;
  /** @readonly @type {number} */ eotId;
  /** @readonly @type {number} */ startHeaderId;
  /** @readonly @type {number} */ endHeaderId;
  /** @readonly @type {number} */ vocabCount;
  /** @param {string} text @param {boolean} [addBos=true] @returns {Int32Array} */
  encode(text, addBos) {}
  /** @param {(Array<number>|Int32Array)} ids @returns {string} */
  decode(ids) {}
  /** @param {Array<ChatMessage>} messages @param {boolean} [addGenerationPrompt=true] @returns {string} */
  applyChatTemplate(messages, addGenerationPrompt) {}
}

/**
 * Causal Transformer Language Model (Qwen3, Mistral 3.1, Gemma-2).
 */
class LMModel {

  /**
   * Model family name ('qwen3', 'mistral3', 'gemma2').
   * @readonly
   * @type {string}
   */
  family;

  /**
   * Vocabulary dimension size.
   * @readonly
   * @type {number}
   */
  vocabSize;

  /**
   * Hidden embedding dimension size.
   * @readonly
   * @type {number}
   */
  hiddenSize;

  /**
   * Number of hidden transformer layers.
   * @readonly
   * @type {number}
   */
  numLayers;

  /**
   * Maximum position sequence length.
   * @readonly
   * @type {number}
   */
  maxSeqLen;

  /**
   * Current allocated KV cache token capacity.
   * @readonly
   * @type {number}
   */
  cacheLen;

  /**
   * The paired tokenizer's end-of-turn id: the stop token generate() uses
   * when opts.eosId is absent.
   * @readonly
   * @type {number}
   */
  eosId;

  /**
   * True while a generation (sync or a bro.lm.generate job) owns the model.
   * A model runs one decode at a time: a call made meanwhile throws
   * "a generation is already in flight on this model".
   * @readonly
   * @type {boolean}
   */
  busy;

  /**
   * True when a speculative draft model was attached via `loadHf(..., { draftPath })`.
   * @readonly
   * @type {boolean}
   */
  hasDraft;

  /**
   * True when the checkpoint has a vision tower, so generation takes `opts.images`.
   * @readonly
   * @type {boolean}
   */
  hasVision;

  /**
   * Size and allocate the KV cache. Reused across generate calls.
   *
   * @param {number} maxTokens - Maximum capacity (prompt + generated tokens)
   */
  allocateCache(maxTokens) {}

  /**
   * Reset the KV cache state.
   */
  resetCache() {}

  /**
   * Raw logits of one forward over the ids (all positions, row-major L x vocab).
   *
   * @param {(Array<number>|Int32Array)} ids
   * @returns {Float32Array}
   */
  forward(ids) {}

  /**
   * Run synchronous autoregressive generation.
   *
   * @param {(Array<number>|Int32Array)} promptIds - Input prompt token ids
   * @param {GenerateOptions} [opts] - Sampling, stopping and grammar options
   * @returns {Int32Array} Generated token ids (excluding prompt)
   */
  generate(promptIds, opts) {}

  /**
   * Run synchronous streaming generation with per-token callbacks.
   * Also `generateStream(promptIds, onToken)`.
   *
   * @param {(Array<number>|Int32Array)} promptIds - Input prompt token ids
   * @param {GenerateOptions} opts - Sampling, stopping and grammar options
   * @param {Function} onToken - `(id) => boolean|void`; returning false stops
   * @returns {Int32Array} All newly generated token ids
   */
  generateStream(promptIds, opts, onToken) {}

  /**
   * True when runtime LoRA adapters are currently attached.
   * @readonly
   * @type {boolean}
   */
  hasLora;

  /**
   * Number of currently attached LoRA projection pairs.
   * @readonly
   * @type {number}
   */
  loraCount;

  /**
   * Attach trainable FP32 LoRA adapters to live transformer linear projections
   * (`q_proj`, `k_proj`, `v_proj`, `o_proj`, `gate_proj`, `up_proj`, `down_proj`,
   * and optional `lm_head`). Base weights remain frozen (FP32, FP16, BF16, or
   * GGUF quantized) while adapters apply live during `forward()` and `generate()`.
   *
   * @param {{rank?: number, alpha?: number, initScale?: number, seed?: number, targets?: string[]}} [opts]
   * @returns {{adaptedCount: number, rank: number, alpha: number}}
   */
  attachLora(opts) {}

  /**
   * Run one activation-checkpointed forward + analytical backward + AdamW step
   * over the attached LoRA adapters using chunked `lm_head` cross-entropy
   * (constant peak logit VRAM independent of sequence length).
   *
   * @param {(Array<number>|Int32Array)} inputIds
   * @param {(Array<number>|Int32Array)} targetIds
   * @param {{lr?: number, beta1?: number, beta2?: number, eps?: number, weightDecay?: number, gradClip?: number}} [opts]
   * @returns {{loss: number, gradNorm: number, step: number, adaptedCount: number}}
   */
  trainLoraStep(inputIds, targetIds, opts) {}

  /**
   * Gradient-accumulated multi-sequence LoRA training step: accumulates
   * analytical gradients across all sequences in `sequences`, averages by batch
   * size, and applies one bias-corrected AdamW update. Each entry is either a
   * full token array (`[t0, t1, ...]`, shifted internally into inputs/targets)
   * or `{ inputIds, targetIds }`.
   *
   * @param {Array<Array<number>|Int32Array|{inputIds: Array<number>|Int32Array, targetIds: Array<number>|Int32Array}>} sequences
   * @param {{lr?: number, beta1?: number, beta2?: number, eps?: number, weightDecay?: number, gradClip?: number}} [opts]
   * @returns {{loss: number, gradNorm: number, step: number, adaptedCount: number, batchSize: number}}
   */
  trainLoraBatch(sequences, opts) {}

  /**
   * Evaluate no-grad next-token cross-entropy loss and perplexity (with any
   * currently attached LoRA adapters active) without mutating optimizer state.
   * Accepts either a single full token sequence or `(inputIds, targetIds)`.
   *
   * @param {(Array<number>|Int32Array)} tokenIdsOrInputIds
   * @param {(Array<number>|Int32Array)} [targetIds]
   * @returns {{loss: number, perplexity: number, tokens: number}}
   */
  evalLoss(tokenIdsOrInputIds, targetIds) {}

  /**
   * Fold attached LoRA deltas (`scale * B @ A`) into the base weights in place
   * and clear the runtime adapters (zero inference overhead afterwards).
   * @returns {{mergedCount: number}}
   */
  mergeLora() {}

  /**
   * Detach and discard runtime LoRA adapters, restoring the original base model.
   */
  detachLora() {}

  /**
   * Save attached LoRA adapter tensors in PEFT-compatible `.safetensors` format.
   * @param {string} path
   * @returns {string} Resolved path written
   */
  saveLora(path) {}

  /**
   * Load PEFT `.safetensors` LoRA adapter tensors onto this model.
   * @param {string} path
   * @returns {{loadedCount: number}}
   */
  loadLora(path) {}

}

/**
 * Qwen3.5 hybrid full/linear-attention vision-language model handle.
 */
class Qwen35Model {

  /**
   * Model family identifier ('qwen35').
   * @readonly
   * @type {string}
   */
  family;

  /**
   * Vocabulary dimension size.
   * @readonly
   * @type {number}
   */
  vocabSize;

  /**
   * Hidden embedding dimension size.
   * @readonly
   * @type {number}
   */
  hiddenSize;

  /**
   * Number of hidden transformer layers.
   * @readonly
   * @type {number}
   */
  numLayers;

  /**
   * Maximum sequence context length.
   * @readonly
   * @type {number}
   */
  maxSeqLen;

  /**
   * End-of-sequence token id.
   * @readonly
   * @type {number}
   */
  eosId;

  /**
   * Turn terminator token id (<|im_end|>).
   * @readonly
   * @type {number}
   */
  imEndId;

  /**
   * End-of-text special token id.
   * @readonly
   * @type {number}
   */
  endoftextId;

  /**
   * Tokenize text into Int32Array token ids.
   *
   * @param {string} text - String to encode
   * @param {boolean} [addSpecial] - Optional flag to add special tokens
   * @returns {Int32Array} Int32Array of token ids
   */
  encode(text, addSpecial) {}

  /**
   * Decode token ids into text string.
   *
   * @param {(Array<number>|Int32Array)} ids - Token ids
   * @returns {string} Decoded text
   */
  decode(ids) {}

  /**
   * True while a generation owns the model (one decode at a time; a call
   * made meanwhile throws).
   * @readonly
   * @type {boolean}
   */
  busy;

  /**
   * Generate text or multimodal responses from a string prompt (blocking).
   * opts.onToken, when given, streams each id; opts.grammar constrains the
   * reply (see GenerateOptions.grammar).
   *
   * @param {string} prompt - Prompt string formatted with ChatML / vision tokens
   * @param {GenerateOptions} [opts] - Generation options including images
   * @returns {Int32Array} Generated token ids
   */
  generate(prompt, opts) {}

  /**
   * generate() with a required per-token callback. The prompt may also be
   * token ids (decoded back to text); also `generateStream(prompt, onToken)`.
   *
   * @param {(string|Int32Array|Array<number>)} prompt
   * @param {GenerateOptions} opts
   * @param {Function} onToken - `(id) => boolean|void`; returning false stops
   * @returns {Int32Array} Generated token ids
   */
  generateStream(prompt, opts, onToken) {}

}

/**
 * Qwen3-VL dense decoder vision-language model handle with DeepStack feature injection.
 */
class Qwen3VLModel {

  /**
   * Model family identifier ('qwen3vl').
   * @readonly
   * @type {string}
   */
  family;

  /**
   * Vocabulary dimension size.
   * @readonly
   * @type {number}
   */
  vocabSize;

  /**
   * Hidden embedding dimension size.
   * @readonly
   * @type {number}
   */
  hiddenSize;

  /**
   * Number of hidden transformer layers.
   * @readonly
   * @type {number}
   */
  numLayers;

  /**
   * Maximum sequence context length.
   * @readonly
   * @type {number}
   */
  maxSeqLen;

  /**
   * End-of-sequence token id.
   * @readonly
   * @type {number}
   */
  eosId;

  /**
   * Turn terminator token id (<|im_end|>).
   * @readonly
   * @type {number}
   */
  imEndId;

  /**
   * End-of-text special token id.
   * @readonly
   * @type {number}
   */
  endoftextId;

  /**
   * Tokenize text into Int32Array token ids.
   *
   * @param {string} text - String to encode
   * @param {boolean} [addSpecial] - Optional flag to add special tokens
   * @returns {Int32Array} Int32Array of token ids
   */
  encode(text, addSpecial) {}

  /**
   * Decode token ids into text string.
   *
   * @param {(Array<number>|Int32Array)} ids - Token ids
   * @returns {string} Decoded text
   */
  decode(ids) {}

  /**
   * True while a generation owns the model (one decode at a time; a call
   * made meanwhile throws).
   * @readonly
   * @type {boolean}
   */
  busy;

  /**
   * Generate text or multimodal responses from a string prompt (blocking).
   * opts.onToken, when given, streams each id; opts.grammar constrains the
   * reply (see GenerateOptions.grammar).
   *
   * @param {string} prompt - Prompt string formatted with ChatML / vision tokens
   * @param {GenerateOptions} [opts] - Generation options including images
   * @returns {Int32Array} Generated token ids
   */
  generate(prompt, opts) {}

  /**
   * generate() with a required per-token callback. The prompt may also be
   * token ids (decoded back to text); also `generateStream(prompt, onToken)`.
   *
   * @param {(string|Int32Array|Array<number>)} prompt
   * @param {GenerateOptions} opts
   * @param {Function} onToken - `(id) => boolean|void`; returning false stops
   * @returns {Int32Array} Generated token ids
   */
  generateStream(prompt, opts, onToken) {}

}

/**
 * NLLB-200 encoder-decoder machine translation model handle.
 */
class NllbModel {

  /**
   * Model family identifier ('nllb').
   * @readonly
   * @type {string}
   */
  family;

  /**
   * Vocabulary dimension size.
   * @readonly
   * @type {number}
   */
  vocabSize;

  /**
   * Model embedding dimension size.
   * @readonly
   * @type {number}
   */
  dModel;

  /**
   * Number of encoder layers.
   * @readonly
   * @type {number}
   */
  encoderLayers;

  /**
   * Number of decoder layers.
   * @readonly
   * @type {number}
   */
  decoderLayers;

  /**
   * Total number of supported FLORES-200 languages.
   * @readonly
   * @type {number}
   */
  languageCount;

  /**
   * Check whether a FLORES-200 language code is supported.
   *
   * @param {string} code - Language code (e.g. 'eng_Latn', 'fra_Latn')
   * @returns {boolean} True if supported
   */
  hasLanguage(code) {}

  /**
   * Translate text from source language to target language.
   *
   * @param {string} text - Text string to translate
   * @param {string} srcLang - Source language FLORES-200 code
   * @param {string} tgtLang - Target language FLORES-200 code
   * @param {NllbTranslateOptions} [opts] - Translation options (numBeams, onDone for async)
   * @returns {(string|AsyncHandle)} Translated string in sync mode, or AsyncHandle if onDone provided
   */
  translate(text, srcLang, tgtLang, opts) {}

}

/**
 * CLIP cross-modal text and image similarity scorer (ViT-L/14 by default;
 * the architecture comes from config.json, see bro.lm.loadClip).
 */
class ClipModel {

  /**
   * Dimension size of the shared cross-modal embedding space (768 for
   * ViT-L/14 and BioCLIP 2, 512 for BioCLIP).
   * @readonly
   * @type {number}
   */
  projectionDim;

  /**
   * Compute normalized text embeddings in the shared space.
   *
   * @param {(string|Array<string>)} text - Single prompt string or array of prompt strings
   * @returns {(Float32Array|Array<Float32Array>)} Float32Array or array of Float32Array embeddings
   */
  encodeText(text) {}

  /**
   * Compute normalized image embedding in the shared space.
   *
   * @param {Object} image - ImageBitmap or ImageData object
   * @returns {Float32Array} Projected Float32Array image embedding
   */
  encodeImage(image) {}

  /**
   * encodeImage over many images in one call: the vision tower runs them as
   * one batch (up to 16 a forward pass; more are split), so N crops cost far
   * less than N encodeImage calls on a GPU. Element i is encodeImage(images[i]):
   * bit-identical on the CPU; on a GPU to FP16 rounding (Vulkan's GEMM rounds a
   * row by where it sits in its tile: ~3e-4 max abs on BioCLIP 2's normalised
   * embedding), enough to move a softmax score in its 4th decimal.
   *
   * Measured with BioCLIP 2 (ViT-L/14) on a Radeon 8060S (Vulkan), ms an
   * image: 1 → 25, 2 → 15.7, 4 → 13.2, 8 → 10.8.
   *
   * @param {Array<Object>} images - ImageBitmaps or ImageData-shaped objects, any sizes
   * @returns {Array<Float32Array>} one projected, L2-normalised embedding per image, in order
   *
   * @example
   *   const embs = clip.encodeImages(crops.map((c) => ({ width: 224, height: 224, data: c })));
   */
  encodeImages(images) {}

  /**
   * Compute cosine similarity in [-1, 1] between text and image.
   *
   * @param {(string|Array<string>)} text - Single prompt or array of candidate prompts
   * @param {Object} image - ImageBitmap or ImageData
   * @returns {(number|Array<number>)} Cosine score or array of scores
   */
  score(text, image) {}

  /**
   * Alias of `score(text, image)`.
   * @param {(string|Array<string>)} text
   * @param {Object} image
   * @returns {(number|Array<number>)}
   */
  similarity(text, image) {}

}

/**
 * T5 encoder-only text encoder (T5-XXL / Flux text conditioning).
 */
class T5Model {

  /**
   * Transformer hidden dimension size (4096 for T5-XXL).
   * @readonly
   * @type {number}
   */
  dModel;

  /**
   * Fixed maximum encode sequence length.
   * @readonly
   * @type {number}
   */
  maxLength;

  /**
   * Pad token id.
   * @readonly
   * @type {number}
   */
  padId;

  /**
   * End of sequence token id.
   * @readonly
   * @type {number}
   */
  eosId;

  /**
   * Total vocabulary token count.
   * @readonly
   * @type {number}
   */
  vocabCount;

  /**
   * Encode text to fixed-length row-major hidden state tensor.
   *
   * @param {string} text - Prompt text to encode
   * @param {T5EncodeOptions} [opts] - Encoding options
   * @returns {T5EncodeResult} Encoded data buffer and dimension metadata
   */
  encode(text, opts) {}

}

/**
 * ModernBERT bidirectional text encoder. The output is the model's last
 * hidden state (after the final norm), matching Hugging Face's
 * ModernBertModel.last_hidden_state.
 */
class ModernBertModel {

  /**
   * Always "modernbert".
   * @readonly
   * @type {string}
   */
  family;

  /**
   * Hidden width (1024 for ModernBERT-large).
   * @readonly
   * @type {number}
   */
  hiddenSize;

  /**
   * Encoder layer count.
   * @readonly
   * @type {number}
   */
  numLayers;

  /**
   * Embedding rows; every id passed to encode() must be below it.
   * @readonly
   * @type {number}
   */
  vocabSize;

  /**
   * Longest sequence encode() accepts.
   * @readonly
   * @type {number}
   */
  maxLength;

  /**
   * [CLS], [SEP], [PAD] and [MASK] ids, from the tokenizer's special-token roles.
   * @readonly
   * @type {number}
   */
  clsId;

  /**
   * @readonly
   * @type {number}
   */
  sepId;

  /**
   * @readonly
   * @type {number}
   */
  padId;

  /**
   * @readonly
   * @type {number}
   */
  maskId;

  /**
   * Token ids for `text`, wrapped and cut as encode() would.
   *
   * @param {string} text
   * @param {ModernBertEncodeOptions} [opts]
   * @returns {Int32Array}
   */
  tokenize(text, opts) {}

  /**
   * Encode text, or ids taken as given (already wrapped; each must be below
   * vocabSize, at most maxLength of them). Blocking; runs on the model's device.
   *
   * @param {(string|Int32Array|Array<number>)} text
   * @param {ModernBertEncodeOptions} [opts]
   * @returns {ModernBertEncodeResult}
   */
  encode(text, opts) {}

}

// ── Namespaces ───────────────────────────────────────────────────────────────

/**
 * Language-model inference and cross-modal embedding namespace.
 */
/**
 * Initialize LM runtime subsystem.
 */
bro.lm.init = function() {};

/**
 * Load a Qwen3 model + tokenizer from a GGUF checkpoint.
 *
 * @param {string} ggufPath - Path to Qwen3 .gguf file
 * @param {LoadModelOptions} [opts] - Optional device configuration
 * @returns {LMModelPair} Paired model and tokenizer
 */
bro.lm.loadQwen = function(ggufPath, opts) {};

/**
 * Load Mistral 3.1 text decoder from GGUF and native tekken tokenizer.
 *
 * @param {string} ggufPath - Path to Mistral .gguf file
 * @param {LoadModelOptions} opts - Options with required tokenizerPath (tekken.json)
 * @returns {MistralModelPair} Paired model and tokenizer
 */
bro.lm.loadMistral = function(ggufPath, opts) {};

/**
 * Load Gemma-2 from a HuggingFace checkpoint directory.
 *
 * @param {string} modelDir - Directory containing config.json and *.safetensors
 * @param {LoadModelOptions} [opts] - Loading options
 * @returns {GemmaModelPair} Paired model and tokenizer
 */
bro.lm.loadGemma2 = function(modelDir, opts) {};

/**
 * Load any decoder brolm's generic Hugging Face reader takes, from its
 * checkpoint directory, with its byte-level BPE tokenizer.json. The model's
 * family is "hf:" + config.json's model_type. A Qwen4 hybrid holds one
 * sequence (no beams) and supports one-window causal rollback for lossless
 * speculative decoding when paired with `opts.draftPath`; its experts are
 * quantized as it loads (Q4_K; a checkpoint over 8 B parameters also takes
 * Q8_0 matmuls elsewhere).
 *
 * @example
 *   const { model, tokenizer } = bro.lm.loadHf('D:/models/qwen4-35b-a3b', {
 *     draftPath: 'D:/models/qwen4-35b-a3b-draft',
 *     draftStep: 4,
 *   });
 *   const prompt = '<|im_start|>system\\nReasoning effort is set to off.<|im_end|>\\n' +
 *     '<|im_start|>user\\nCapital of France, one word.<|im_end|>\\n<|im_start|>assistant\\n<think></think>';
 *   const ids = tokenizer.encode(prompt);
 *   model.allocateCache(ids.length + 64);
 *   console.log(tokenizer.decode(model.generate(ids, { maxNewTokens: 16, sampling: { temperature: 0 } })));
 *
 * @param {string} modelDir - Directory containing config.json and *.safetensors
 * @param {LoadModelOptions} [opts] - tokenizerPath overrides the tokenizer.json search; draftPath/draftStep attach a speculative micro-drafter
 * @returns {LMModelPair} Paired model and tokenizer
 */
bro.lm.loadHf = function(modelDir, opts) {};

/**
 * Create a lightweight deterministic synthetic Transformer `LMModel` in memory
 * (GQA/MHA, RoPE, SwiGLU) for on-device LoRA fine-tuning, testing, and prototyping
 * without external checkpoint weights.
 *
 * @param {{vocabSize?: number, hiddenSize?: number, numLayers?: number, numHeads?: number, numKvHeads?: number, intermediateSize?: number, maxSeqLen?: number, seed?: number}} [opts]
 * @returns {LMModel}
 */
bro.lm.createSyntheticModel = function(opts) {};

/**
 * Load a Qwen3.5 VLM checkpoint directory.
 *
 * @param {string} checkpointDir - Directory containing config.json and safetensors
 * @param {LoadModelOptions} [opts] - Loading options
 * @returns {Qwen35Model} Qwen35Model handle
 */
bro.lm.loadQwen35 = function(checkpointDir, opts) {};

/**
 * Load a Qwen3-VL checkpoint directory.
 *
 * @param {string} checkpointDir - Directory containing config.json and safetensors
 * @param {LoadModelOptions} [opts] - Loading options
 * @returns {Qwen3VLModel} Qwen3VLModel handle
 */
bro.lm.loadQwen3VL = function(checkpointDir, opts) {};

/**
 * Load an NLLB-200 translation model checkpoint directory.
 *
 * @param {string} checkpointDir - Directory containing config.json and safetensors
 * @param {LoadModelOptions} [opts] - Loading options
 * @returns {NllbModel} NllbModel handle
 */
bro.lm.loadNllb = function(checkpointDir, opts) {};

/**
 * Load standalone Qwen tokenizer without weights: a tokenizer.json path, or
 * { vocabPath, mergesPath }, or { tokenizerPath }.
 *
 * @param {(string|LoadTokenizerOptions)} opts - tokenizer.json path or options
 * @returns {QwenTokenizer} QwenTokenizer handle
 */
bro.lm.loadTokenizer = function(opts) {};

/**
 * Load a Llama-3 tokenizer (tokenizer.json) without weights.
 *
 * @param {(string|{tokenizerPath: string})} pathOrOpts
 * @returns {Llama3Tokenizer} handle with encode(text, addBos=true), decode(ids),
 *   applyChatTemplate(messages, addGenerationPrompt=true) and the ids bosId,
 *   eosId, endOfTextId, eotId, startHeaderId, endHeaderId, vocabCount
 */
bro.lm.loadLlama3Tokenizer = function(pathOrOpts) {};

/**
 * Load a standalone CLIP BPE tokenizer from a directory (containing vocab.json
 * and merges.txt, or tokenizer/vocab.json + tokenizer/merges.txt) or
 * `{ vocabPath, mergesPath }`.
 *
 * @param {(string|{vocabPath: string, mergesPath: string})} dirOrOpts
 * @returns {ClipTokenizer} handle with encode(text) -> Int32Array(77),
 *   tokenize(text) -> Int32Array, bosId, eosId, padId, maxLength, vocabCount, mergeCount
 */
bro.lm.loadClipTokenizer = function(dirOrOpts) {};

/**
 * Load a standalone T5 SentencePiece Unigram tokenizer from a tokenizer.json
 * path, directory, or `{ tokenizerPath }`.
 *
 * @param {(string|{tokenizerPath: string})} pathOrOpts
 * @returns {T5Tokenizer} handle with encode(text, maxLength=512), tokenize(text),
 *   decode(ids), padId, eosId, unkId, vocabCount
 */
bro.lm.loadT5Tokenizer = function(pathOrOpts) {};

/**
 * Load a standalone Gemma SentencePiece-BPE tokenizer from a tokenizer.json
 * path, directory, or `{ tokenizerPath }`.
 *
 * @param {(string|{tokenizerPath: string})} pathOrOpts
 * @returns {GemmaTokenizer} handle with encode(text, addBos=true, addEos=false),
 *   tokenize(text), decode(ids, skipSpecial=false), bosId, eosId, padId, unkId, vocabCount
 */
bro.lm.loadGemmaTokenizer = function(pathOrOpts) {};

/**
 * Load a standalone Hugging Face tokenizer.json (ByteLevel or Metaspace BPE)
 * without weights.
 *
 * @param {(string|{tokenizerPath: string})} pathOrOpts
 * @returns {HfTokenizer} handle with encode(text), kind, vocabCount,
 *   clsId, sepId, padId, maskId, unkId
 */
bro.lm.loadHfTokenizer = function(pathOrOpts) {};

/** Alias of bro.lm.loadQwen. */
bro.lm.loadModel = function(ggufPath, opts) {};

/** Alias of bro.lm.loadClip. */
bro.lm.loadClipModel = function(opts) {};

/**
 * Load a CLIP cross-modal scorer: OpenAI's ViT-L/14 by default, or any ViT
 * CLIP whose config.json says otherwise (BioCLIP's ViT-B/16, BioCLIP 2's
 * ViT-L/14 with exact GELU).
 *
 * encodeImage squashes its input to the vision tower's square size; frame
 * the image first (centre-crop a square, or crop to the subject) to keep the
 * aspect open_clip's resize-shortest-side + centre crop keeps.
 *
 * @param {LoadClipOptions} opts - Scorer options specifying weights and vocab
 * @returns {ClipModel} ClipModel handle
 *
 * @example
 *   // --- BioCLIP zero-shot species ID ---------------------------------------
 *   // Weights: an open_clip release converted by brolm's
 *   // scripts/convert-openclip.py (imageomics/bioclip, imageomics/bioclip-2)
 *   // into model.safetensors + config.json + vocab.json + merges.txt; built
 *   // copies live in ../brovisionml-data/bioclip{,-2}. Labels are prompts in
 *   // the BioCLIP recipe: full taxonomy, then the common name.
 *   const dir = '../brovisionml-data/bioclip-2';
 *   const clip = bro.lm.loadClip({ vocabPath: dir + '/vocab.json', mergesPath: dir + '/merges.txt',
 *                                  weightsPath: dir + '/model.safetensors' });  // config.json beside it
 *   const species = [
 *     ['Animalia Chordata Aves Columbiformes Columbidae Zenaida macroura', 'Mourning Dove'],
 *     ['Animalia Chordata Aves Pelecaniformes Ardeidae Ardea herodias', 'Great Blue Heron'],
 *     ['Animalia Chordata Mammalia Rodentia Sciuridae Tamias striatus', 'Eastern Chipmunk'],
 *   ];
 *   const text = clip.encodeText(species.map(([taxa, common]) =>
 *     `a photo of ${taxa} with common name ${common}.`));       // embed once, reuse
 *   const photo = bro.image.decodeScaled('IMG_0001.JPG', { width: 448, height: 448, fit: 'cover' });
 *   const side = Math.min(photo.width, photo.height);
 *   const sq = new Uint8Array(side * side * 4);                    // decodeScaled is RGBA
 *   bro.image.centerCropU8(sq, photo.pixels, { srcW: photo.width, srcH: photo.height,
 *                                              cropW: side, cropH: side });
 *   const img = new Uint8Array(224 * 224 * 4);
 *   bro.image.resizeU8(img, sq, { srcW: side, srcH: side, dstW: 224, dstH: 224, filter: 'area' });
 *   const emb = clip.encodeImage({ width: 224, height: 224, data: img });
 *   const sims = text.map((t) => t.reduce((s, v, i) => s + v * emb[i], 0));
 *   const best = sims.indexOf(Math.max(...sims));               // softmax(100 * sims) for odds
 *   console.log(species[best][1]);
 *   // broworkshop/ai/birds/species.js wraps this for a whole species list,
 *   // with a disk cache of the text embeddings and a subject crop.
 */
bro.lm.loadClip = function(opts) {};

/**
 * Load T5 text encoder.
 *
 * @param {LoadT5Options} opts - Options specifying tokenizer and safetensors/gguf paths
 * @returns {T5Model} T5Model handle
 */
bro.lm.loadT5 = function(opts) {};

/**
 * Load a ModernBERT encoder: a Hugging Face ModernBERT checkpoint directory
 * (config.json, tokenizer.json, model.safetensors) or a Laya checkpoint
 * (encoder/config.json, tokenizer/, the `encoder.` tensors of model.safetensors).
 *
 * @param {string} checkpointDir
 * @param {LoadModernBertOptions} [opts]
 * @returns {(ModernBertModel|AsyncHandle)} The model, or an AsyncHandle with opts.onReady
 */
bro.lm.loadModernBert = function(checkpointDir, opts) {};

/**
 * Asynchronously run generation on a background thread with real-time cancellation.
 * The model is claimed for the job (a sync call on it meanwhile throws) and
 * released before onDone fires, so onDone may start the next generation.
 * opts.onToken(id) fires per token and opts.onDone(ids, { cancelled, error? })
 * once, both on this thread's tick; onDone also fires after cancel() with the
 * ids produced so far. opts.grammar applies to every model kind.
 *
 * @param {Object} model - Model handle (LMModel, Qwen35Model, or Qwen3VLModel)
 * @param {(Array<number>|string)} prompt - Token ids for an LMModel, a prompt string for the VLMs
 * @param {GenerateOptions} [opts] - Generation options including onToken / onDone / onError
 * @returns {AsyncHandle} AsyncHandle for cancel() / wait()
 */
bro.lm.generate = function(model, prompt, opts) {};

/**
 * Deliver finished background work: token / done / error callbacks of
 * bro.lm.generate and async loads, and LayaModel promise settlement. bro's
 * frame pump calls it every frame; a Worker calls it from its own loop.
 */
bro.lm.tick = function() {};

/**
 * Result of `bro.lm.synthesizeVerifiedFunction`.
 * @typedef {Object} VerifiedFunctionResult
 * @property {boolean} verified - True when formally proven over the entire domain
 * @property {boolean} valid - Alias of `verified`
 * @property {string} synthesizedSource - Generated JS function source
 * @property {string} expression - Verified bitvector expression body
 * @property {Array<string>} params - Parameter names
 * @property {number} iterations - CEGIS iterations executed
 * @property {number} smtQueries - Total SMT queries issued
 * @property {string} certificateHash - Deterministic proof certificate hash
 * @property {Array<{inputs: Array<number>, params: Object, candidateOutput: number, expectedOutput?: number}>} counterexamplesResolved
 * @property {(Function|null)} fn - Callable evaluator for the verified expression, or null if unverified
 * @property {string} [error] - Error detail when `verified` is false
 */

/**
 * SMT-backed validator, repair engine, and constrained-decoding grammar generator
 * for structured LLM outputs (`bro.lm.createVerifiedValidator`).
 */
class VerifiedValidator {
  /**
   * Validate a candidate object or JSON string against all registered constraints.
   * @param {(Object|string)} candidate
   * @returns {{valid: boolean, violations: Array<string>}}
   */
  validate(candidate) {}

  /**
   * Repair an invalid candidate object or JSON string via the in-process SMT solver.
   * @param {(Object|string)} candidate
   * @param {Object} [opts]
   * @returns {{valid: boolean, smtSolved: boolean, iterations: number, violations: Array<string>, repaired: (Object|null), repairedJson: string}}
   */
  repair(candidate, opts) {}

  /**
   * Alias of `repair`.
   * @param {(Object|string)} candidate
   * @param {Object} [opts]
   * @returns {{valid: boolean, smtSolved: boolean, iterations: number, violations: Array<string>, repaired: (Object|null), repairedJson: string}}
   */
  repairWithSmt(candidate, opts) {}

  /**
   * Synthesize a fresh valid object satisfying all constraints, optionally seeded by `seed`.
   * @param {Object} [seed]
   * @param {Object} [opts]
   * @returns {{valid: boolean, smtSolved: boolean, iterations: number, repaired: (Object|null), value: (Object|null), object: (Object|null)}}
   */
  generateValid(seed, opts) {}

  /**
   * Compute the SMT-feasible numeric domain `[min, max]` and sample values for `fieldName`
   * given the partial field assignments already chosen in `partialObj`.
   * @param {(Object|string)} partialObj
   * @param {string} fieldName
   * @param {{maxSamples?: number}} [opts]
   * @returns {{feasible: boolean, valid: boolean, field: string, min: (number|null), max: (number|null), sample: (number|null), values: Array<number>}}
   */
  validDomainForField(partialObj, fieldName, opts) {}

  /**
   * Build a constrained-decoding `Grammar` enforcing the validator's JSON schema.
   * @returns {Grammar}
   */
  grammar() {}

  /**
   * Build a field-specific constrained-decoding `Grammar` tightened by `partialObj`.
   * @param {(Object|string)} partialObj
   * @param {string} fieldName
   * @returns {Grammar}
   */
  fieldGrammar(partialObj, fieldName) {}
}

/**
 * Create a `VerifiedValidator` from a JS predicate function, constraint string,
 * or field/constraint specification object.
 * @param {(Function|string|Object)} predicateOrSpec
 * @param {Object} [opts]
 * @returns {VerifiedValidator}
 */
bro.lm.createVerifiedValidator = function(predicateOrSpec, opts) {};

/**
 * Neuro-symbolic Counterexample-Guided Inductive Synthesis (CEGIS): iteratively
 * proposes candidate expressions (via `candidates` and/or a `synthesizer(counterexamples, iter)`
 * callback such as a local LLM) and formally verifies them over the entire
 * bitvector domain using Brass's in-process SMT solver.
 * @param {(Object|Function|string)} spec
 * @param {Object} [opts]
 * @returns {VerifiedFunctionResult}
 */
bro.lm.synthesizeVerifiedFunction = function(spec, opts) {};

/**
 * Solve a constrained structured problem with a proposer callback backed by the
 * in-process SMT prover and repair loop.
 * @param {Object} problemSpec
 * @param {Object} [opts]
 * @returns {Object}
 */
bro.lm.solveWithProver = function(problemSpec, opts) {};

bro.lm.QwenTokenizer = QwenTokenizer;
bro.lm.MistralTokenizer = MistralTokenizer;
bro.lm.GemmaTokenizer = GemmaTokenizer;
bro.lm.Llama3Tokenizer = Llama3Tokenizer;
bro.lm.LMModel = LMModel;
bro.lm.LMReflexModel = LMReflexModel;
bro.lm.Qwen35Model = Qwen35Model;
bro.lm.Qwen3VLModel = Qwen3VLModel;
bro.lm.NllbModel = NllbModel;
bro.lm.ClipModel = ClipModel;
bro.lm.T5Model = T5Model;
bro.lm.ModernBertModel = ModernBertModel;
bro.lm.LayaModel;
bro.lm.AsyncHandle = AsyncHandle;
bro.lm.Grammar = Grammar;
bro.lm.VerifiedValidator = VerifiedValidator;

