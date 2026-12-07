// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * @typedef {Object} WhisperLoadOptions
 * @property {string} [device] `'cuda'` | `'vulkan'`
 *   (alias `'vk'`) | `'metal'` | `'cpu'`; defaults to the GPU (brotensor's default
 *   device: Vulkan, CUDA or Metal, whichever is present), else
 *   CPU. (Shared by loadParakeet / loadQwenAsr / loadParakeetTokenizer.)
 * @property {Function} [onReady] `onReady(model)`: when given, the load runs on
 *   a background thread and the loader returns an AsyncHandle instead of the model.
 * @property {Function} [onError] `onError(message)`, the async load's failure.
 *
 * Permissions: every bro.stt loader asks read access for its directory or
 * files before opening anything; refused, it throws (onReady form included)
 * an Error with code 'EACCES' and `path` (name 'PermissionRevoked' for a
 * revoked grant).
 */

/**
 * @typedef {Object} TokenizerLoadOptions
 * @property {string} vocabPath HF Whisper `vocab.json`.
 * @property {string} mergesPath HF Whisper `merges.txt`.
 * @property {string} [addedTokensPath] Upstream `added_tokens.json` carrying the
 *   `<|...|>` specials; unmodified openai/whisper-* checkouts need it, the converted
 *   (merged) layout does not.
 * @property {Function} [onReady] `onReady(tokenizer)`: async load, see WhisperLoadOptions.
 * @property {Function} [onError]
 */

/**
 * Whisper decode options. The decoder prefix is NOT an option: it is the
 * required positional `promptIds` argument of every Whisper transcribe, built
 * by `WhisperTokenizer.buildPrompt(language, task, withTimestamps)`.
 * @typedef {Object} WhisperTranscribeOptions
 * @property {number} [maxNewTokens] Cap on the autoregressive loop (0 = the
 *   model's maxTargetPositions); in long-form mode it caps EACH 30 s window.
 * @property {number} [timestampBeginId] `tokenizer.firstTimestampId`. When set
 *   (>= 0) and the audio is longer than 30 s, the input is windowed into 30 s
 *   segments (Whisper's sequential long-form decode) instead of truncated to the
 *   first window. Needs a timestamps prompt (`buildPrompt(lang, task, true)`).
 * @property {number} [noTimestampsId] `tokenizer.noTimestampsId`. When set
 *   (>= 0) the decoder can never pick `<|notimestamps|>`; pass it whenever you
 *   want timings, a timestamps prompt only omits the token from the prefix.
 * @property {Function} [onToken] `onToken(id)` once per decoded token, in order.
 * @property {Function} [onWindow] `onWindow(startSeconds)` as each long-form
 *   window opens (every window restarts at `<|0.00|>`).
 * @property {Function} [onDone] `onDone(ids, info)`: when given, the decode runs
 *   on a background thread and the call returns an AsyncHandle; without it every
 *   transcribe form blocks and returns the ids. `info = { cancelled, error?,
 *   windows? }`; `windows` (long-form only) is `[{ start, at }]`, where each
 *   30 s window began in seconds and the index into `ids` of its first token —
 *   every window restarts its timestamps at `<|0.00|>`, so this is what places
 *   them in absolute time when you did not stream `onWindow`.
 * @property {(Int32Array|Array<number>)} [prompt] The prompt ids, when the
 *   options object is passed in the `promptIds` position.
 */

/**
 * Without `onDone` the transcribe blocks and returns a ParakeetResult; with it
 * the decode runs in the background and `onDone(result|null, info)` receives it.
 * @typedef {Object} ParakeetTranscribeOptions
 * @property {number} [maxNewTokens]
 * @property {Function} [onToken] `onToken(id)` per emitted token.
 * @property {Function} [onDone] `onDone(result, { cancelled, error? })`.
 */

/**
 * @typedef {Object} ParakeetResult
 * @property {Int32Array} tokenIds
 * @property {Int32Array} tokenFrames Encoder frame each token was emitted at;
 *   times `model.frameSeconds` gives its start time.
 * @property {Int32Array} frameOffsets The same array as `tokenFrames`.
 */

/**
 * Without `onDone` the transcribe blocks and returns the ids (Int32Array).
 * @typedef {Object} QwenAsrTranscribeOptions
 * @property {number} [maxNewTokens]
 * @property {(Int32Array|Array<number>)} [contextIds] Context/bias prompt ids.
 * @property {Function} [onToken] `onToken(id)` per decoded token.
 * @property {Function} [onDone] `onDone(ids, { cancelled, error? })`.
 */

/**
 * The audio encoder + projector output, row-major `(frames, latentDim)`.
 * @typedef {Object} QwenAsrEncodeResult
 * @property {Float32Array} latents
 * @property {number} frames
 * @property {number} latentDim
 * @property {number} latentHz
 */

/**
 * @typedef {Object} QwenAsrStreamOptions
 * @property {string} [device] As WhisperLoadOptions.
 * @property {number} [blockChunks=1] Block size in ~1 s conv chunks.
 * @property {Function} [onReady]
 * @property {Function} [onError]
 */

/**
 * @typedef {Object} SttAudioBuffer
 * @property {Float32Array} [samples]
 * @property {number} [sampleRate]
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * The HF Whisper byte-level BPE tokenizer plus the `<|...|>` specials.
 * `loadTokenizer` either returns a working tokenizer or throws, so `loaded` is
 * always true on one you hold.
 *
 * Well-known special-token ids, each -1 when the vocab lacks the token:
 * `eosId`, `sotId` (`<|startoftranscript|>`), `noSpeechId`, `noTimestampsId`,
 * `transcribeId`, `translateId`, `firstTimestampId` (`<|0.00|>`),
 * `lastTimestampId` (`<|30.00|>`); plus `vocabCount` and `mergeCount`.
 *
 * Language detection: there is NO auto-detect surface — no `detectLanguage()`,
 * no `'auto'` language — the caller names the language up front. Whisper's own
 * detection trick (decode one token after a bare `<|startoftranscript|>` and
 * read the `<|xx|>` it picks) is not exposed by these bindings.
 */
class WhisperTokenizer {

  /** @readonly @type {boolean} */ loaded;
  /** @readonly @type {number} */ eosId;
  /** @readonly @type {number} */ sotId;
  /** @readonly @type {number} */ noSpeechId;
  /** @readonly @type {number} */ noTimestampsId;
  /** @readonly @type {number} */ transcribeId;
  /** @readonly @type {number} */ translateId;
  /** @readonly @type {number} */ firstTimestampId;
  /** @readonly @type {number} */ lastTimestampId;
  /** @readonly @type {number} */ vocabCount;
  /** @readonly @type {number} */ mergeCount;

  /**
   * BPE-encode `text`; a substring that exactly matches a special token becomes
   * that token's single id. `addSpecial` appends a trailing `<|endoftext|>`
   * (independent of the decoder prompt — use buildPrompt for that).
   * @param {string} text
   * @param {boolean} [addSpecial=false]
   * @returns {Int32Array}
   */
  encode(text, addSpecial) {}

  /**
   * Inverse of encode. Special ids decode to their literal `<|...|>` form unless
   * `skipSpecial` drops them; unknown ids are skipped.
   * @param {(Int32Array|Array<number>)} tokenIds
   * @param {boolean} [skipSpecial=false]
   * @returns {string}
   */
  decode(tokenIds, skipSpecial) {}

  /**
   * The decoder prefix every Whisper transcribe takes as its `promptIds`:
   * `<|startoftranscript|> <|language|> <|task|> [<|notimestamps|>]`.
   * Positional, not an options object.
   * @param {string} [language='en'] ISO-639-1 code (`'en'`, `'zh'`, …); the
   *   matching `<|xx|>` token must exist in the vocab or the call throws.
   * @param {string} [task='transcribe'] `'transcribe'` or `'translate'` (to English).
   * @param {boolean} [withTimestamps=true] `true` omits `<|notimestamps|>` so the
   *   decoder may emit timestamp tokens (needed for long-form windowing);
   *   `false` appends it for plain text.
   * @returns {Int32Array}
   * @example
   *   const plain = tok.buildPrompt('en', 'transcribe', false);   // text only
   *   const timed = tok.buildPrompt('de');                         // timestamps on
   */
  buildPrompt(language, task, withTimestamps) {}

  /**
   * @param {number} id
   * @returns {boolean} true iff `id` is in [firstTimestampId, lastTimestampId].
   */
  isTimestamp(id) {}

  /**
   * @param {number} id A timestamp token id.
   * @returns {number} Seconds, `0.02 * (id - firstTimestampId)`.
   */
  timestampSeconds(id) {}

}

/**
 * Config getters: `loaded`, `device` (`'CUDA'` | `'Vulkan'` | `'Metal'` | `'CPU'`),
 * `sampleRate`, `numMelBins`, `dModel`, `maxSourcePositions`,
 * `maxTargetPositions`, `vocabSize`, `eosTokenId`, `decoderStartTokenId`.
 */
class WhisperModel {

  /** @readonly @type {boolean} */ loaded;
  /** @readonly @type {string} */ device;
  /** @readonly @type {number} */ sampleRate;
  /** @readonly @type {number} */ numMelBins;
  /** @readonly @type {number} */ dModel;
  /** @readonly @type {number} */ maxSourcePositions;
  /** @readonly @type {number} */ maxTargetPositions;
  /** @readonly @type {number} */ vocabSize;
  /** @readonly @type {number} */ eosTokenId;
  /** @readonly @type {number} */ decoderStartTokenId;

  /**
   * Decode 16 kHz mono PCM -> token ids, the prompt included. `promptIds` is
   * required and must be non-empty (or pass an options object carrying
   * `prompt` in its place). Blocks and returns the ids; with `opts.onDone` the
   * decode runs in the background and the call returns an AsyncHandle.
   * @param {(Float32Array|SttAudioBuffer)} audio 16 kHz Float32Array, or
   *   `{ samples, sampleRate }` (resampled for you).
   * @param {(Int32Array|Array<number>|WhisperTranscribeOptions)} promptIds From `tokenizer.buildPrompt(...)`.
   * @param {WhisperTranscribeOptions} [opts]
   * @returns {(Int32Array|AsyncHandle)}
   */
  transcribe(audio, promptIds, opts) {}

  /**
   * A decode session over the shared weights with its own KV cache. Sessions of
   * one model still serialize on the model's single in-flight gate.
   * @returns {WhisperSession}
   */
  createSession() {}

}

class WhisperSession {

  /**
   * @readonly
   * @type {boolean}
   */
  loaded;

  /**
   * As `WhisperModel.transcribe`, on this session's KV cache: blocking without
   * `opts.onDone`; with it a background decode whose `onDone(ids, info)` gets
   * the ids (prompt included). `.cancel()` on the handle stops within about one
   * token.
   * @param {(Float32Array|SttAudioBuffer)} audio
   * @param {(Int32Array|Array<number>|WhisperTranscribeOptions)} promptIds Required, non-empty.
   * @param {WhisperTranscribeOptions} [opts]
   * @returns {(Int32Array|AsyncHandle)}
   */
  transcribe(audio, promptIds, opts) {}

  reset() {}

}

/** The Parakeet (SentencePiece unigram) tokenizer. */
class ParakeetTokenizer {

  /** @readonly @type {boolean} */ loaded;
  /** @readonly @type {number} */ vocabCount;
  /** @readonly @type {number} */ padId;
  /** @readonly @type {number} */ eosId;
  /** @readonly @type {number} */ unkId;

  /**
   * Unigram pieces, no eos/pad. `tokenize(text)` is the same call.
   * @param {string} text
   * @returns {Int32Array}
   */
  encode(text) {}

  /**
   * Ids outside the vocab (blank / pad) are skipped, so the raw Parakeet id
   * stream decodes directly.
   * @param {(Int32Array|Array<number>)} tokenIds
   * @returns {string}
   */
  decode(tokenIds) {}

}

class ParakeetModel {

  /** @readonly @type {boolean} */ loaded;
  /** @readonly @type {string} */ device;
  /** @readonly @type {number} */ sampleRate;
  /** @readonly @type {number} */ vocabSize;
  /** @readonly @type {number} */ blankTokenId;
  /** Seconds per encoder frame (multiply `tokenFrames` by it). @readonly @type {number} */ frameSeconds;
  /**
   * The tokenizer read from `tokenizer.json` in the model directory, or null
   * when there is none (then pass one to `align`).
   * @readonly @type {?ParakeetTokenizer}
   */
  tokenizer;

  /**
   * Blocks and returns a ParakeetResult; with `opts.onDone`, a background
   * decode returning an AsyncHandle. Audio at any rate is accepted: anything
   * other than `sampleRate` (16 kHz) is resampled first with a windowed-sinc
   * filter (Hann², six zero crossings, cutoff at 0.99 of the lower Nyquist),
   * so a 24 kHz TTS take or a 44.1 / 48 kHz file goes in as it is. A bare
   * Float32Array is taken to be 16 kHz.
   * @param {(Float32Array|SttAudioBuffer)} audio
   * @param {ParakeetTranscribeOptions} [opts]
   * @returns {(ParakeetResult|AsyncHandle)}
   */
  transcribe(audio, opts) {}

  /**
   * Forced alignment: when each word of a known `text` is spoken in `audio`.
   * The text is split on whitespace, every word tokenized on its own, and the
   * pieces aligned by a Viterbi pass over the TDT lattice restricted to that
   * sequence (the joint network's own token and duration probabilities, frame
   * by frame). A word starts at its first piece's frame and ends when its last
   * piece's predicted duration runs out; both are then refined on the
   * waveform at 10 ms (a word after a pause starts at the energy onset within
   * 120 ms, an end follows the voiced audio up to the next word). Words never
   * overlap and stay inside the clip. Resamples like `transcribe`. This is
   * what the `align` option of `bro.tts` synthesis runs.
   *
   * Without `opts.onDone` it blocks; with it the alignment runs in the
   * background and `onDone({ words, logProb }, { cancelled, error? })`.
   *
   * @example
   * const pk = bro.stt.loadParakeet('weights/parakeet/0.6b-v3');
   * const { words } = pk.align({ samples, sampleRate: 48000 }, 'Every street on the map.');
   * // [{ text: 'Every', start: 2.56, end: 3.04 }, { text: 'street', ... }, ...]
   *
   * @param {(Float32Array|SttAudioBuffer)} audio
   * @param {string} text The words expected, as they should come back.
   * @param {{tokenizer?: ParakeetTokenizer, onDone?: Function}} [opts]
   * @returns {({words: Array<WordTiming>, logProb: number}|AsyncHandle)}
   *   `logProb` is the aligned path's log-probability: very low values mean
   *   the audio does not say the text.
   */
  align(audio, text, opts) {}

  /**
   * @returns {ParakeetSession}
   */
  createSession() {}

}

class ParakeetSession {

  /**
   * @readonly
   * @type {boolean}
   */
  loaded;

  /**
   * @param {(Float32Array|SttAudioBuffer)} audio
   * @param {ParakeetTranscribeOptions} [opts]
   * @returns {(ParakeetResult|AsyncHandle)}
   */
  transcribe(audio, opts) {}

  reset() {}

}

class QwenAsrModel {

  /** @readonly @type {boolean} */ loaded;
  /** @readonly @type {string} */ device;
  /** @readonly @type {number} */ sampleRate;
  /** @readonly @type {number} */ latentDim;
  /** @readonly @type {number} */ latentHz;
  /** @readonly @type {number} */ vocabSize;
  /** @readonly @type {number} */ asrTextId;

  /**
   * Blocks and returns the ids; with `opts.onDone`, a background decode
   * returning an AsyncHandle. Audio at any rate is accepted and resampled to
   * 16 kHz as Parakeet's is (so is `encode`'s); a bare Float32Array is taken
   * to be 16 kHz.
   * @param {(Float32Array|SttAudioBuffer)} audio
   * @param {QwenAsrTranscribeOptions} [opts]
   * @returns {(Int32Array|AsyncHandle)}
   */
  transcribe(audio, opts) {}

  /**
   * The audio encoder + projector alone, synchronously (one encoder pass).
   * With `layer`, the encoder's residual stream after that many of its
   * transformer layers instead (0 to its layer count, 18 for 0.6B): no final
   * norm and no projector, `latentDim` the encoder's width. The projector is
   * shaped toward the decoder's text; a layer inside the stack still carries
   * how a thing was said.
   * @param {(Float32Array|SttAudioBuffer)} audio
   * @param {{layer?: number}} [opts]
   * @returns {QwenAsrEncodeResult}
   */
  encode(audio, opts) {}

  /**
   * @returns {QwenAsrSession}
   */
  createSession() {}

}

class QwenAsrSession {

  /**
   * @readonly
   * @type {boolean}
   */
  loaded;

  /**
   * @param {(Float32Array|SttAudioBuffer)} audio
   * @param {QwenAsrTranscribeOptions} [opts]
   * @returns {(Int32Array|AsyncHandle)}
   */
  transcribe(audio, opts) {}

  reset() {}

}

/**
 * The Qwen3-ASR streaming audio encoder: feed 16 kHz PCM as it arrives; each
 * completed block finalizes latent rows, read back with `latents()`.
 */
class QwenAsrStream {

  /** @readonly @type {boolean} */ loaded;
  /** @readonly @type {number} */ sampleRate;
  /** @readonly @type {number} */ latentDim;
  /** @readonly @type {number} */ latentHz;
  /** Latent rows finalized so far. @readonly @type {number} */ frames;
  /** @readonly @type {number} */ blockChunks;
  /** @readonly @type {number} */ blockFrames;

  /**
   * @param {(Float32Array|SttAudioBuffer)} audio Must be `sampleRate` (16 kHz);
   *   another rate throws a RangeError.
   * @returns {number} Latent rows finalized by this call.
   */
  feed(audio) {}

  /**
   * Flush the trailing partial block.
   * @returns {number} Rows finalized by the flush.
   */
  finish() {}

  /**
   * A copy of rows `[start, start + count)`, row-major `(count, latentDim)`.
   * @param {number} [start=0]
   * @param {number} [count=frames-start]
   * @returns {Float32Array}
   */
  latents(start, count) {}

}

// ── Namespaces ───────────────────────────────────────────────────────────────

bro.stt.init = function() {};

/**
 * Load an HF Whisper checkpoint (`config.json` + `model.safetensors` in `dir`).
 * Returns the model, or an AsyncHandle when `opts.onReady` is given.
 * @param {string} dir
 * @param {WhisperLoadOptions} [opts]
 * @returns {(WhisperModel|AsyncHandle)}
 * @example
 *   const whisper = bro.stt.loadWhisper(dir);
 *   const tok = bro.stt.loadTokenizer({ vocabPath: dir + '/vocab.json', mergesPath: dir + '/merges.txt' });
 *   const prompt = tok.buildPrompt('en', 'transcribe', false);
 *   const ids = whisper.transcribe({ samples, sampleRate: 16000 }, prompt, { maxNewTokens: 224 });
 *   const text = tok.decode(ids, true).trim();
 */
bro.stt.loadWhisper = function(dir, opts) {};

/**
 * Build the Whisper tokenizer from `vocab.json` + `merges.txt` (+ an optional
 * `added_tokens.json`). Returns the tokenizer, or an AsyncHandle with `onReady`.
 * @param {TokenizerLoadOptions} opts
 * @returns {(WhisperTokenizer|AsyncHandle)}
 */
bro.stt.loadTokenizer = function(opts) {};

/**
 * Loads `config.json` + `model.safetensors`, and `tokenizer.json` too when
 * the directory has one (exposed as `model.tokenizer`, used by `align`).
 * @param {string} dir
 * @param {WhisperLoadOptions} [opts]
 * @returns {(ParakeetModel|AsyncHandle)}
 */
bro.stt.loadParakeet = function(dir, opts) {};

/**
 * @param {string} path
 * @param {WhisperLoadOptions} [opts]
 * @returns {(ParakeetTokenizer|AsyncHandle)}
 */
bro.stt.loadParakeetTokenizer = function(path, opts) {};

/**
 * @param {string} dir
 * @param {WhisperLoadOptions} [opts]
 * @returns {(QwenAsrModel|AsyncHandle)}
 */
bro.stt.loadQwenAsr = function(dir, opts) {};

/**
 * @param {string} dir
 * @param {QwenAsrStreamOptions} [opts]
 * @returns {(QwenAsrStream|AsyncHandle)}
 */
bro.stt.loadQwenAsrStream = function(dir, opts) {};

/**
 * Decode with any of the three models or their sessions. With `opts.onDone`
 * the decode runs on a background thread and returns an AsyncHandle with a
 * real `.cancel()`; without it the call blocks and returns the result (as the
 * model's own transcribe). The argument list depends on the model:
 *   `transcribe(whisper, audio, promptIds, opts?)` — `promptIds` required
 *     (`tokenizer.buildPrompt(...)`); `opts.onDone(ids, info)`.
 *   `transcribe(parakeet, audio, opts?)` — no prompt; `opts.onDone(result, info)`
 *     with `result = { tokenIds, tokenFrames, frameOffsets }`.
 *   `transcribe(qwenAsr, audio, opts?)` — no prompt; `opts.onDone(ids, info)`.
 * `info = { cancelled, error? }` (Whisper adds `windows`, see
 * WhisperTranscribeOptions). One decode is in flight per model at a time
 * (sessions included); a second call throws.
 * @param {(WhisperModel|WhisperSession|ParakeetModel|ParakeetSession|QwenAsrModel|QwenAsrSession)} model
 * @param {(Float32Array|SttAudioBuffer)} audio
 * @param {(Int32Array|Array<number>|ParakeetTranscribeOptions|QwenAsrTranscribeOptions)} [promptIdsOrOpts]
 * @param {WhisperTranscribeOptions} [opts] Whisper only.
 * @returns {(Int32Array|ParakeetResult|AsyncHandle)}
 */
bro.stt.transcribe = function(model, audio, promptIdsOrOpts, opts) {};

