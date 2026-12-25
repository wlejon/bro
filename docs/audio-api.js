/**
 * =============================================================================
 * AudioContext & friends - Web-Audio-shaped front end over broaudio
 * =============================================================================
 *
 * The binding lives in broaudio (`../broaudio/src/api`) and is installed once
 * per realm on the main thread. It is NOT available inside a Worker.
 *
 * broaudio is not a node-graph renderer. It is a synth-voice + clip-player
 * engine with a fixed set of mix buses, each carrying a fixed effect chain
 * (4 filter slots, delay, compressor, chorus, reverb, 7-band EQ, distortion),
 * a master limiter and a 3D spatializer. The Web Audio classes are a thin
 * translation layer onto that engine, so read these rules before relying on
 * Web Audio semantics:
 *
 * - ONE ENGINE. Every AudioContext drives the same process-wide engine.
 *   `currentTime` never restarts, `suspend()` on one context pauses all of
 *   them, and constructing a context un-pauses the engine.
 * - SOURCES PLAY WITHOUT BEING CONNECTED. An OscillatorNode is an engine
 *   voice and an AudioBufferSourceNode is a clip playback; both go straight
 *   to the master bus on `start()`, connected to `destination` or not.
 * - THE GRAPH'S SHAPE IS READ AT start(); ITS PARAMS STAY LIVE. `start()`
 *   walks the nodes downstream of the source once and records which
 *   GainNodes, StereoPannerNode and PannerNode lie on its path. Connecting or
 *   disconnecting nodes afterwards does not re-route a playing source. The
 *   params of the nodes it found do stay live: the source's gain is its own
 *   gain times every GainNode's gain on the path, its pan follows the
 *   StereoPannerNode, its 3D position follows the PannerNode's
 *   positionX/Y/Z, and its pitch follows its frequency (or playbackRate) and
 *   detune. A `.value` write or a scheduling call on any of those params
 *   reaches a source that is already playing. The PannerNode's distance
 *   settings (refDistance, maxDistance, rolloffFactor, distanceModel) are
 *   copied at `start()` only.
 * - LEVELS ARE WEB AUDIO'S. A source plays at the product of its gains: a
 *   sine at gain 1 reaches full scale, in both channels if it is mono. With a
 *   StereoPannerNode or PannerNode on its path a mono source is panned with
 *   equal power, so 3 dB lower in each channel at the centre. The engine's own
 *   voices and clips (`createVoice`, `playClip`) are always panned that way.
 *   Several full-scale sounds at once meet the limiter: leave them room.
 * - EFFECT NODES ARE MASTER-BUS EFFECTS. BiquadFilterNode owns one of the
 *   master bus's 4 filter slots, which is switched on only while the filter
 *   node itself is connected (`filter.connect(...)`). Connecting anything to
 *   or from a DelayNode, DynamicsCompressorNode, WaveShaperNode or
 *   ConvolverNode switches on the master bus's delay, compressor, distortion
 *   (soft clip) or algorithmic reverb at 100% wet, and `disconnect()`
 *   switches it off again. They filter the whole mix, not only their input.
 *   For an AudioBufferSourceNode the same nodes are ALSO applied offline to
 *   the buffer at `start()` (biquad, delay shift, the real WaveShaper curve,
 *   the real Convolver impulse, compressor), so a buffer source routed
 *   through them is processed twice.
 * - AUTOMATION RUNS ON THE CONTROL TICK, NOT PER SAMPLE. AudioParam keeps a
 *   Web Audio timeline (set / linear / exponential / target / curve). The
 *   binding evaluates it at `currentTime` and pushes the result to the
 *   engine when a param is set or scheduled, on every bro frame tick, and
 *   on each 128-frame quantum of `ctx.renderBlock()`. Between those points
 *   the engine holds the last value, so a ramp moves in steps at frame rate
 *   (in headless rendering, at the 128-frame quantum). A param reaches the
 *   engine only through something that uses it: a playing source whose path
 *   it lies on (see above), a BiquadFilterNode's slot, an oscillator's own
 *   envelope / pitch-bend params, or a DelayNode / DynamicsCompressorNode
 *   bound to the master bus (see those classes). Reading `.value` evaluates
 *   the timeline but pushes nothing. Automation never overwrites `.value`'s
 *   stored base, which is what a first ramp starts from.
 * - EVENTS ARRIVE ON THE FRAME TICK. The events are an
 *   AudioBufferSourceNode's or OscillatorNode's `ended` (the `onended` property and any
 *   `addEventListener('ended', ...)` listeners) and an AudioContext's
 *   `statechange` (`onstatechange`, listeners), queued when suspend(),
 *   resume() or close() changes `state`. They, and the automation
 *   above, are delivered on bro's frame tick: bro's engine frame pump runs
 *   the audio binding's tick (the same one that settles
 *   `createClipFromFileAsync` and delivers `bro.mic` chunks) once per frame,
 *   including while `bro.time` is paused. They are also delivered at the end
 *   of each `ctx.renderBlock()`. So `ended` fires on the first frame after
 *   the source stopped, not at the exact sample. Nodes and contexts carry
 *   addEventListener / removeEventListener / dispatchEvent of their own; their
 *   prototypes do not chain to EventTarget.prototype. There is no
 *   ScriptProcessorNode; see AudioWorkletNode below.
 * - OFFLINEAUDIOCONTEXT IS A REAL GRAPH. None of the rules above apply to
 *   an OfflineAudioContext (below): its nodes take nothing from the engine,
 *   and it renders exactly what its connect() edges describe, in 128-frame
 *   quanta, as Web Audio defines it (channel up/down-mixing, a-rate and
 *   k-rate params with per-sample automation, audio connected to params,
 *   feedback through a DelayNode, Chromium's band-limited oscillator
 *   tables), so a render matches Chromium's to float precision. It also
 *   makes ConstantSourceNode and IIRFilterNode, which a live AudioContext
 *   does not.
 * - A PLAYING SOURCE IS KEPT. A started OscillatorNode, or
 *   AudioBufferSourceNode with a buffer, is held with the nodes after it, as
 *   Web Audio holds it, until the tick that sees it end and fires `onended`:
 *   a sound can be started and forgotten. After that, or if it was never
 *   started, it is collected as any object is, and a collected
 *   BiquadFilterNode releases its slot.
 * - UNDERSCORE PROPERTIES ARE INTERNAL. The binding keeps graph edges and
 *   callbacks as plain properties on the JS objects so the collector sees
 *   them: `_targets` (connect() destinations), `_listeners`
 *   (addEventListener), `_buffer` (a buffer source's or convolver's
 *   AudioBuffer), `_pan`, and on the synth helpers `_laneCbs` (Sequence lane
 *   callbacks), `_voiceSetup`, `_cc_<n>`, `_rawCb`, `_pitchBendCb`,
 *   `_connectedAllocator` and `_allocator`. They are not API: do not read,
 *   write or rely on them. Overwriting one does not reach the binding's
 *   memory safety: a `_targets` or `_listeners` array whose length is past
 *   2^20 is read as empty rather than walked. (getChannelData's views are no
 *   longer `_ch<n>` properties; they live on the buffer's native side.)
 * - NUMBERS ARE CLAMPED, NOT WRAPPED. An integer argument or option
 *   (frame counts, channel counts, sample rates, ring sizes, preset ints,
 *   MIDI bytes, bus effect order) is truncated and saturated into the
 *   32-bit range: NaN reads as 0, Infinity and anything past the range as
 *   the nearest end, and a negative value where only a non-negative one
 *   makes sense as 0. Each parameter's own clamp (channels 1..32, gains,
 *   rates) then applies. A size that would allocate is capped instead of
 *   trusted: an AudioBuffer over 2^28 samples (channels x length), or one
 *   that cannot be allocated, is a RangeError, and a plain array (or
 *   array-like) of more than 2^26 numbers is refused where a Float32Array
 *   could be passed.
 * - Node constructors (`new GainNode()`, `new DelayNode(maxTime)`, ...) ignore
 *   a context argument and option dictionaries; the `ctx.create*` factories
 *   are the normal path. `new PeriodicWave(ctx, {real, imag})` and
 *   `new AudioBuffer({...})` are the exceptions that read their options.
 *   `AudioNode`, `AudioParam` and `AudioDestinationNode` exist for
 *   `instanceof` and throw TypeError when constructed.
 * - TYPED ARRAYS ARE CHECKED. A parameter documented as Float32Array (or
 *   Uint8Array) throws TypeError for any other element type, and for a view
 *   whose buffer has been detached (transferred). It never reinterprets
 *   another array's bytes. Where a plain array of numbers is also accepted,
 *   the parameter says so.
 *
 * Next to the Web Audio subset, AudioContext carries broaudio's engine API
 * directly, addressed by integer ids: voices (`createVoice`), clips
 * (`createClip*`, `playClip`), playbacks, streams, buses and their effects,
 * wavetables, presets and offline rendering, plus the synth helpers
 * VoiceAllocator, ModMatrix, MidiInput and Sequence. Anything the Web Audio
 * layer cannot express (live gain changes, moving a sound in 3D, per-bus
 * effects) is done there. That half is documented in `audio-engine-api.js`.
 *
 * File paths (`decodeAudioFile`, `saveWav`, `exportRecordingToWav`) resolve
 * the way `fs.*` does: relative to the app directory, mount paths honoured.
 * A path being written resolves through its parent directory, which must
 * exist. `decodeAudioFile` asks to read its path, `saveWav` and
 * `exportRecordingToWav` to write theirs (docs/apps.md "Permissions"); one the
 * app may not touch throws an Error with code 'EACCES' and `path` (named
 * PermissionRevoked for a grant taken back), and nothing is read or written.
 *
 * Live microphone chunks for speech/ML consumers are `bro.mic`, documented in
 * `mic-api.js`; see also the "Microphone" section at the end of this file.
 *
 * @example
 *   // Web Audio style: a synth voice through a gain and a stereo panner
 *   const ctx = new AudioContext();
 *   const osc = ctx.createOscillator();
 *   const g = ctx.createGain();
 *   const pan = ctx.createStereoPanner();
 *   osc.type = 'sawtooth';
 *   osc.frequency.value = 220;
 *   g.gain.value = 0.3;
 *   pan.pan.value = -0.5;
 *   osc.connect(g).connect(pan).connect(ctx.destination);
 *   osc.start();
 *   osc.stop(ctx.currentTime + 1);
 *   // Live: the voice plays at osc.gain * g.gain, so this fades it to 0.03
 *   // over half a second, stepped on the frame tick.
 *   g.gain.linearRampToValueAtTime(0.1, ctx.currentTime + 0.5);
 *
 * @example
 *   // A buffer source with a loop window and an ended handler
 *   const src = ctx.createBufferSource();
 *   src.buffer = buf;                          // plays at buf.sampleRate
 *   src.loop = true;
 *   src.loopStart = 0.5;
 *   src.loopEnd = 1.5;                         // seconds into the buffer
 *   src.onended = (e) => console.log('done', e.target === src);
 *   src.connect(ctx.destination);
 *   src.start(0, 0.25, 4);                     // from 0.25 s, 4 s of content
 */

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * The fields `decodeAudioFile` returns, and that `decodeAudioData` also sets
 * on the AudioBuffer it resolves with (and on the returned promise itself).
 * Audio is always resampled to the engine rate.
 * @typedef {Object} AudioDecodedBuffer
 * @property {Float32Array} samples -  Interleaved samples, `numFrames * channels` long.
 * @property {number} channels -  Channel count of the file.
 * @property {number} sampleRate -  The ENGINE sample rate (not the file's).
 * @property {number} numFrames -  Frames after resampling.
 */

/**
 * The third argument of `createPeriodicWave` / `new PeriodicWave(real, imag,
 * options)`. `new PeriodicWave(ctx, options)` takes `real` and `imag` in the
 * same object.
 * @typedef {Object} PeriodicWaveOptions
 * @property {Float32Array|Array<number>} [real] -  `new PeriodicWave(ctx, options)` only.
 * @property {Float32Array|Array<number>} [imag] -  `new PeriodicWave(ctx, options)` only.
 * @property {boolean} [disableNormalization=false] -  Keep the summed table's
 *   amplitude instead of scaling its peak to 1.
 */

/**
 * The option object of `new AudioBuffer(options)`.
 * @typedef {Object} AudioBufferOptions
 * @property {number} length -  Frames; must be positive (TypeError otherwise,
 *   NaN included). numberOfChannels x length over 2^28 samples is a
 *   RangeError (Infinity and 1e10 included: they saturate to 2^31 - 1).
 * @property {number} [numberOfChannels=1] -  Clamped to 1..32.
 * @property {number} [sampleRate] -  Default: the context (engine) rate. The
 *   rate the frames are at; see AudioBuffer.
 */

/**
 * `getUserMedia` constraints. Ignored: the call always opens the default
 * capture device.
 * @typedef {Object} MediaStreamConstraints
 * @property {boolean} [audio]
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * An automatable value. Every node param is one of these.
 *
 * Differences from Web Audio: the timeline reaches the engine when it is set
 * or scheduled and then on each control tick, not per sample (see the file
 * header); there is no `automationRate`; setting `.value` clears the whole
 * timeline; every value is clamped into [minValue, maxValue]. A ramp with no
 * earlier event starts from `.value`'s stored base at the call's
 * `currentTime`.
 */
class AudioParam {

  /**
   * Reading returns the timeline evaluated at `currentTime` (the stored base
   * when nothing is scheduled). It pushes nothing to the engine and does not
   * write the evaluated value back, so the base a later ramp starts from is
   * unchanged. Writing clears the timeline, sets the base and applies it to
   * the engine at once.
   * @type {number}
   */
  value;

  /** @readonly @type {number} */
  defaultValue;

  /** @readonly @type {number} */
  minValue;

  /** @readonly @type {number} */
  maxValue;

  /**
   * @param {number} value
   * @param {number} [startTime=0]
   * @returns {AudioParam} this
   */
  setValueAtTime(value, startTime) {}

  /**
   * @param {number} value
   * @param {number} [endTime=0]
   * @returns {AudioParam} this
   */
  linearRampToValueAtTime(value, endTime) {}

  /**
   * Falls back to a linear ramp when either end is not positive.
   * @param {number} value
   * @param {number} [endTime=0]
   * @returns {AudioParam} this
   */
  exponentialRampToValueAtTime(value, endTime) {}

  /**
   * A time constant of 0 jumps straight to `target`.
   * @param {number} target
   * @param {number} [startTime=0]
   * @param {number} [timeConstant=0]
   * @returns {AudioParam} this
   */
  setTargetAtTime(target, startTime, timeConstant) {}

  /**
   * `values` may be a Float32Array or a plain array of numbers.
   * @param {Float32Array|Array<number>} values
   * @param {number} [startTime=0]
   * @param {number} [duration=0]
   * @returns {AudioParam} this
   */
  setValueCurveAtTime(values, startTime, duration) {}

  /**
   * Drops every event at or after `cancelTime`.
   * @param {number} cancelTime
   * @returns {AudioParam} this
   */
  cancelScheduledValues(cancelTime) {}

  /**
   * @param {number} cancelTime
   * @returns {AudioParam} this
   */
  cancelAndHoldAtTime(cancelTime) {}

  /**
   * Not in Web Audio: the timeline's value at engine time `time`, without
   * applying it.
   * @param {number} [time=0]
   * @returns {number}
   */
  getValueAtTime(time) {}

}

/**
 * Base of every node class below. `connect`/`disconnect` record the graph
 * (read by a source's `start()`) and switch master-bus effects on and off as
 * the file header describes. Output/input indices are ignored.
 */
class AudioNode {

  /**
   * Records `destination` and returns it, so calls chain. TypeError when
   * `destination` is missing, undefined, or not an AudioNode or AudioParam.
   * An AudioParam destination is recorded but has no effect (there is no
   * audio-rate modulation). Side effects: a BiquadFilterNode's own connect()
   * enables its filter slot (connecting something INTO the filter does not);
   * a DelayNode / DynamicsCompressorNode / WaveShaperNode / ConvolverNode on
   * either end enables the master delay (time = delayTime at `currentTime`,
   * mix 1) / compressor (the node's params, converted as described under
   * DynamicsCompressorNode) / distortion (soft clip, mix 1) / reverb (mix 1);
   * a MediaStreamAudioSourceNode connected to an AnalyserNode sets its
   * `source` to 1 (microphone).
   * @param {AudioNode|AudioParam} destination
   * @returns {AudioNode|AudioParam} destination
   */
  connect(destination) {}

  /**
   * With no argument, forgets every destination; with one, forgets that
   * destination. Either way a BiquadFilterNode disables its slot and a
   * Delay / Compressor / WaveShaper / Convolver node disables the matching
   * master-bus effect (even if another such node is still connected).
   * @param {AudioNode|AudioParam} [destination]
   */
  disconnect(destination) {}

  /**
   * An EventTarget subset. Adds a function listener for `type`; the same
   * (type, listener) pair is added only once, and `options.once` removes it
   * before its first call. It is called with `this` = the node and the event
   * `{ type, target, currentTarget }`, after the `on<type>` property handler
   * and in the order listeners were added (the list is snapshotted when the
   * event fires). The only event any node fires is an
   * AudioBufferSourceNode's 'ended'. A non-string type or a non-function
   * listener (including an object with `handleEvent`) is ignored; the
   * capture option means nothing here. There is no `dispatchEvent`.
   * @param {string} type
   * @param {function(Object): void} listener
   * @param {{once: boolean}|boolean} [options]
   */
  addEventListener(type, listener, options) {}

  /**
   * Removes the listener added for (type, listener), if any.
   * @param {string} type
   * @param {function(Object): void} listener
   */
  removeEventListener(type, listener) {}

  /** 0 for sources, the input count for a ChannelMergerNode or AudioWorkletNode, else 1. @readonly @type {number} */
  numberOfInputs;

  /** 0 for the destination, the output count for a ChannelSplitterNode or AudioWorkletNode, else 1. @readonly @type {number} */
  numberOfOutputs;

  /** 2 by default (a splitter its output count, a merger 1, an offline destination the context's channels).
   *  1..32, else NotSupportedError. Mixing uses it in an OfflineAudioContext; live, it is informational. @type {number} */
  channelCount;

  /** 'max', 'clamped-max' or 'explicit' (Web Audio's default per node kind). Mixing uses it offline. @type {string} */
  channelCountMode;

  /** 'speakers' or 'discrete' ('discrete' on a splitter). Mixing uses it offline. @type {string} */
  channelInterpretation;

}

/** `ctx.destination`: the master output. Not constructible. */
class AudioDestinationNode extends AudioNode {

  /** Always 2. @readonly @type {number} */
  maxChannelCount;

}

/**
 * A synth voice. Created voices are engine voices (`voiceId`), so the voice
 * API on AudioContext (`setVoiceBus`, `setVoiceSpatialPosition`, ... in
 * `audio-engine-api.js`) works on them too. Plays on `start()` whether or
 * not it is connected.
 */
class OscillatorNode extends AudioNode {

  /**
   * 'sine' | 'square' | 'sawtooth' | 'triangle' | 'custom' (a PeriodicWave;
   * also 'wavetable') | 'whitenoise' | 'pinknoise' | 'brownnoise'. Applied to
   * the voice immediately. An unknown name plays as sine but reads back as
   * written.
   * @type {string}
   */
  type;

  /** Hz, default 440, range 0..24000. Live. @readonly @type {AudioParam} */
  frequency;

  /**
   * Cents, default 0. Live: the voice plays at
   * frequency * 2^(detune / 1200).
   * @readonly @type {AudioParam}
   */
  detune;

  /**
   * Not in Web Audio. Voice pan, -1..1, default 0. Live. Added to a
   * StereoPannerNode's pan on the path, the sum clamped to -1..1.
   * @readonly @type {AudioParam}
   */
  pan;

  /** Not in Web Audio. Envelope attack, seconds (0..60, default 0.01). Live. @readonly @type {AudioParam} */
  attack;

  /** Not in Web Audio. Envelope decay, seconds (0..60, default 0.1). Live. @readonly @type {AudioParam} */
  decay;

  /** Not in Web Audio. Envelope sustain level (0..1, default 1). Live. @readonly @type {AudioParam} */
  sustain;

  /** Not in Web Audio. Envelope release, seconds (0..60, default 0.04). Live. @readonly @type {AudioParam} */
  release;

  /** Not in Web Audio. Semitones, -24..24, default 0. Live. @readonly @type {AudioParam} */
  pitchBend;

  /**
   * Not in Web Audio. The voice's own gain, 0..10, default 1. Live. The
   * voice plays at this gain multiplied by every GainNode's gain on its path
   * (all of them, each live).
   * @readonly @type {AudioParam}
   */
  gain;

  /** Not in Web Audio. The engine voice id (-1 without an engine). @readonly @type {number} */
  voiceId;

  /**
   * Called once the voice has sounded to its end, which is its `release` after
   * `stop()`'s time; as AudioBufferSourceNode's `onended` otherwise.
   * @type {function({type: string, target: OscillatorNode, currentTarget: OscillatorNode}): void|null}
   */
  onended;

  /**
   * Starts the voice at `when` (engine seconds; default now). First walks the
   * connected graph once: every GainNode's gain joins the voice's gain
   * product, a StereoPannerNode's pan joins its pan, a PannerNode turns on
   * spatialization (its position stays live; refDistance / maxDistance /
   * rolloffFactor / distanceModel are copied now), and Delay / Compressor /
   * WaveShaper / Convolver nodes enable their master-bus effect. A DelayNode
   * or DynamicsCompressorNode reached this way is bound to the master bus,
   * so its params stay live from then on. Throws Error on a second call and
   * RangeError for a negative or NaN `when` (a rejected call does not count
   * as the start).
   * @param {number} [when]
   */
  start(when) {}

  /**
   * Releases the voice at `when` (engine seconds; default now), at that
   * sample. A stop issued after `start()` always ends the note, even in the
   * same tick with no audio rendered between them; a stop time before the
   * start time means the voice never sounds. InvalidStateError (a
   * DOMException) when the oscillator was never started; RangeError for a
   * negative or NaN `when`. No `ended` event is fired for an oscillator.
   * @param {number} [when]
   */
  stop(when) {}

  /**
   * Switches the voice to the wave's wavetable and `type` to 'custom'.
   * TypeError for anything that is not a PeriodicWave.
   * @param {PeriodicWave} wave
   */
  setPeriodicWave(wave) {}

}

/**
 * A gain on a source's path. Every source started with this node downstream
 * multiplies its gain by `gain`, live: `.value` writes and automation reach
 * the playing sources (see the file header). Several GainNodes on one path
 * multiply. A source started before the node was connected is not affected.
 */
class GainNode extends AudioNode {

  /** Default 1, unbounded. Live. @readonly @type {AudioParam} */
  gain;

}

/**
 * A band-limited wavetable built from Fourier coefficients (cosine terms in
 * `real`, sine terms in `imag`, index 0 = DC) at the engine sample rate.
 *
 * Two constructor forms: Web Audio's `new PeriodicWave(ctx, {real, imag,
 * disableNormalization})`, recognised by an AudioContext first argument, and
 * a positional `new PeriodicWave(real, imag, options)`. Each half is a
 * Float32Array or a plain array of numbers; a missing, undefined or null half
 * is empty, and anything else (another typed array, a detached one, an
 * ArrayBuffer) is a TypeError. Unlike Web Audio, the halves may differ in
 * length: the shorter is zero-padded. No properties or methods.
 */
class PeriodicWave {

  /**
   * @param {AudioContext|Float32Array|Array<number>} [ctxOrReal]
   * @param {PeriodicWaveOptions|Float32Array|Array<number>} [optionsOrImag]
   * @param {PeriodicWaveOptions} [options]  Positional form only.
   */
  constructor(ctxOrReal, optionsOrImag, options) {}

}

/**
 * One of the master bus's 4 filter slots. Creating the node allocates the
 * slot (lowpass, 350 Hz, Q 1, 0 dB) but leaves it OFF, so creating a filter
 * does not change the sound. The filter node's own `connect()` switches the
 * slot on, and it then filters the whole mix; `disconnect()` switches it off
 * again. Throws Error("No filter slots available") when all 4 are taken;
 * garbage collection releases the slot. For per-bus or per-voice filtering
 * use the bus filter API or `setVoiceFilter*`.
 */
class BiquadFilterNode extends AudioNode {

  /**
   * 'lowpass' | 'highpass' | 'bandpass' | 'notch' | 'allpass' | 'peaking' |
   * 'lowshelf' | 'highshelf'. Live; unknown names act as lowpass.
   * @type {string}
   */
  type;

  /**
   * Hz, default 350. Live. The slot's cutoff is
   * frequency * 2^(detune / 1200), which the engine clamps to 20..20000.
   * @readonly @type {AudioParam}
   */
  frequency;

  /** Cents, default 0. Live: shifts the slot's cutoff, as above. @readonly @type {AudioParam} */
  detune;

  /** Default 1 (the engine clamps to 0.1..30). Live. @readonly @type {AudioParam} */
  Q;

  /** dB, default 0, -40..40 (peaking / shelf types). Live. @readonly @type {AudioParam} */
  gain;

  /**
   * RBJ-cookbook response of the params at `currentTime` (automation and
   * detune included). `frequencyHz` is a Float32Array or a plain array of
   * numbers; the two outputs must be Float32Arrays. TypeError otherwise,
   * including for a detached array. Writes min(lengths) entries.
   * @param {Float32Array|Array<number>} frequencyHz
   * @param {Float32Array} magResponse
   * @param {Float32Array} phaseResponse
   */
  getFrequencyResponse(frequencyHz, magResponse, phaseResponse) {}

}

/**
 * Reads the latest samples of the engine's mono output, the microphone, or
 * both, and runs a Blackman-windowed FFT on demand. The float `get*` methods
 * take a Float32Array and the byte methods a Uint8Array; anything else
 * (no argument, a plain array, another element type, a detached array)
 * throws TypeError.
 *
 * Differs from Web Audio: what it measures is picked by `source`, not by what
 * is connected to it. An AudioBufferSourceNode upstream writes its processed
 * buffer into the analyser once, at `start()`, and the analyser then reads
 * the tail of that buffer rather than the live output, until disconnected.
 * Otherwise (with `source` 0) it reads the engine's mono output mix. A live
 * source connected to it (an oscillator, directly or through other nodes)
 * therefore shows up, since sources play whether connected onward or not,
 * but so does everything else that is playing, and it shows up at its
 * mixed level.
 */
class AnalyserNode extends AudioNode {

  /**
   * Not in Web Audio. 0 = engine output (default), 1 = microphone ring
   * (needs capture running: getUserMedia or bro.mic), 2 = both summed (the
   * mic part only while `ctx.micMuted` is false). Other values read as 0.
   * @type {number}
   */
  source;

  /**
   * Power of two, 32..32768, default 2048; RangeError otherwise. The source
   * rings hold 16384 samples, so 32768 repeats data.
   * @type {number}
   */
  fftSize;

  /** fftSize / 2. @readonly @type {number} */
  frequencyBinCount;

  /** Default -100. Maps dB to the byte range. @type {number} */
  minDecibels;

  /** Default -30. @type {number} */
  maxDecibels;

  /** 0..1 (clamped), default 0.8. Shared by the float and byte frequency reads. @type {number} */
  smoothingTimeConstant;

  /** @param {Float32Array} array  Receives up to frequencyBinCount dB values. */
  getFloatFrequencyData(array) {}

  /** @param {Uint8Array} array  Receives up to frequencyBinCount values, 0..255 over [minDecibels, maxDecibels]. */
  getByteFrequencyData(array) {}

  /** @param {Float32Array} array  Receives up to fftSize samples. */
  getFloatTimeDomainData(array) {}

  /** @param {Uint8Array} array  Receives up to fftSize samples mapped -1..1 to 0..255. */
  getByteTimeDomainData(array) {}

}

/**
 * PCM data, one Float32 array per channel. Made by `ctx.createBuffer`,
 * `new AudioBuffer({...})` or `ctx.decodeAudioData`.
 *
 * `sampleRate` is the rate the frames are at, and it is honoured: an
 * AudioBufferSourceNode plays the buffer at its own rate, resampled to the
 * context rate on the fly, and `createClip(buffer)` resamples it to the
 * engine rate. `createBuffer` and `new AudioBuffer` default it to the
 * context rate; decodeAudioData's buffers are already at that rate.
 *
 * Differs from Web Audio: `copyFromChannel` / `copyToChannel` silently
 * ignore a bad channel or start index instead of throwing. Their array must
 * be a Float32Array (TypeError otherwise, including for a detached one).
 */
class AudioBuffer {

  /**
   * @param {AudioBufferOptions} options
   */
  constructor(options) {}

  /** @readonly @type {number} */
  numberOfChannels;

  /** Frames. @readonly @type {number} */
  length;

  /** @readonly @type {number} */
  sampleRate;

  /** length / sampleRate, in seconds. @readonly @type {number} */
  duration;

  /**
   * The channel's Float32Array. The same array is returned on every call,
   * and writes into it are what `start()`, `createClip` and
   * `copyFromChannel` read. RangeError for a bad index. The view is held on
   * the buffer's native side, not as a property of the AudioBuffer, so no
   * script write can swap what the engine reads.
   * @param {number} channel
   * @returns {Float32Array}
   */
  getChannelData(channel) {}

  /**
   * @param {Float32Array} destination
   * @param {number} channelNumber
   * @param {number} [startInChannel=0]
   */
  copyFromChannel(destination, channelNumber, startInChannel) {}

  /**
   * @param {Float32Array} source
   * @param {number} channelNumber
   * @param {number} [startInChannel=0]
   */
  copyToChannel(source, channelNumber, startInChannel) {}

}

/**
 * Plays an AudioBuffer as an engine clip. `start()` interleaves the buffer,
 * applies the downstream graph to the samples (biquad at the slot's current
 * settings, DelayNode as a shift inside the buffer's length, ConvolverNode
 * with its impulse, WaveShaperNode curve, DynamicsCompressorNode, and feeds
 * any AnalyserNode), then plays the result. The gain product, stereo pan and
 * PannerNode position found on the way stay live (see the file header). As
 * for an oscillator, the walk also switches on the master-bus effect of
 * each Delay / Compressor / WaveShaper / Convolver node it reaches and binds
 * a Delay's or compressor's params to the bus live, so those nodes act
 * twice: offline on the buffer and live on the whole mix.
 * Plays whether or not it is connected. The buffer plays at its own
 * `sampleRate`, resampled to the context rate.
 *
 * While it plays, the binding holds the node (it is not collected), and
 * `playbackRate`, `detune`, `loop`, `loopStart` and `loopEnd` are live.
 *
 * Differs from Web Audio: the playback id is not exposed, so the engine's
 * setPlayback* methods cannot address it.
 */
class AudioBufferSourceNode extends AudioNode {

  /**
   * An AudioBuffer, or null (the initial value). Assigning null or undefined
   * clears it; assigning anything that is not an AudioBuffer throws
   * TypeError. Read at `start()`.
   * @type {AudioBuffer|null}
   */
  buffer;

  /** Live while playing. @type {boolean} */
  loop;

  /**
   * Seconds into the buffer, default 0. With `loopEnd`, the loop window;
   * live while playing (moving either end moves the playing window). The
   * window applies only when 0 <= loopStart < loopEnd; each end is clamped to
   * the buffer's length. Otherwise (including the default loopEnd of 0) the
   * whole buffer loops, and loopStart is not used. This is the actualLoopStart
   * / actualLoopEnd rule of Web Audio's playback algorithm, and what Chrome
   * and Firefox do.
   * @type {number}
   */
  loopStart;

  /** Seconds into the buffer, default 0. See loopStart. @type {number} */
  loopEnd;

  /**
   * Default 1, range 0..1024 (the engine clamps the resulting rate to
   * 0.01..16). Live.
   * @readonly @type {AudioParam}
   */
  playbackRate;

  /**
   * Cents, default 0. Live: the playback rate is
   * playbackRate * 2^(detune / 1200), times the buffer-to-context rate ratio.
   * @readonly @type {AudioParam}
   */
  detune;

  /**
   * Called once the source ends: when the playback finishes (the buffer or
   * `duration` runs out, which a loop without `duration` never does) or
   * reaches its `stop()` time. It runs on bro's first frame tick after the
   * end (or at the end of a `ctx.renderBlock()`), not on the audio thread.
   * It is called with `this` = the node and one event
   * `{ type: 'ended', target: node, currentTarget: node }`, before any
   * `addEventListener('ended', ...)` listeners. A source that was never
   * started, or started without a buffer (or with an empty one), never ends
   * and never fires it.
   * @type {function({type: string, target: AudioBufferSourceNode, currentTarget: AudioBufferSourceNode}): void|null}
   */
  onended;

  /**
   * Web Audio's `start(when, offset, duration)`, all in seconds:
   * `when` on the context clock (0, or any time already past, plays now;
   * later times are scheduled sample-accurately on the audio clock),
   * `offset` into the buffer (in buffer time, clamped to its length), and
   * `duration` of buffer content to play before the source ends, counting
   * content played across loop wraps (so it is measured in buffer time, not
   * wall time when playbackRate is not 1). Without `duration` a
   * non-looping source plays to the buffer's end and a looping one plays
   * until stopped. RangeError when any argument is negative or NaN; Error on
   * a second call. Does nothing audible without a buffer.
   * @param {number} [when=0]
   * @param {number} [offset=0]
   * @param {number} [duration]
   */
  start(when, offset, duration) {}

  /**
   * Web Audio's `stop(when)`: `when` on the context clock. 0 (the default),
   * or any time already past, stops at once; a later time stops
   * sample-accurately on the audio clock, and calling again moves the stop.
   * A stop at or before the scheduled start means the source never sounds
   * (it still ends). InvalidStateError (a DOMException) when the source was
   * never started; RangeError for a negative or NaN `when`. `ended` fires
   * on the first frame tick after the playback has stopped.
   * @param {number} [when=0]
   */
  stop(when) {}

}

/**
 * Spatializes a source started with it downstream. The position params are
 * live: `.value` writes, `setPosition()` and automation move a playing
 * source. The distance settings (refDistance, maxDistance, rolloffFactor,
 * distanceModel) are copied onto the source at `start()`; changing them
 * afterwards does not affect it. The engine uses its own head model
 * (`setHeadModel*`, or the `HRTF` of `setSpatialPanningModel`) whatever
 * `panningModel` says, and ignores orientation and the cone settings.
 *
 * In an OfflineAudioContext the node follows Web Audio, orientation, cone and
 * all. 'equalpower' pans by level alone. 'HRTF' is a head: each ear hears the
 * sound at its own time, the far one in a shadow that low sounds go round;
 * above and below move a notch, and what is behind is duller. No delay for
 * distance and no loss to the air: those are yours to add.
 *
 * 
 *   // A sound 4 m off to the left, for headphones.
 *   const ctx = new OfflineAudioContext(2, 48000 * 3, 48000), from = ctx.createPanner();
 *   from.panningModel = 'HRTF';
 *   from.setPosition(-4, 0, 0);
 *   from.connect(ctx.destination);
 */
class PannerNode extends AudioNode {

  /** 'equalpower' (default) | 'HRTF'. What it does offline is above; live it is stored only. Other values are ignored. @type {string} */
  panningModel;

  /** 'inverse' (default) | 'linear' | 'exponential'; other values are ignored. @type {string} */
  distanceModel;

  /** Default 1. @type {number} */
  refDistance;

  /** Default 10000. @type {number} */
  maxDistance;

  /** Default 1. @type {number} */
  rolloffFactor;

  /** Default 360. Stored only. @type {number} */
  coneInnerAngle;

  /** Default 360. Stored only. @type {number} */
  coneOuterAngle;

  /** Default 0. Stored only. @type {number} */
  coneOuterGain;

  /** Default 0. Live. @readonly @type {AudioParam} */
  positionX;
  /** Default 0. Live. @readonly @type {AudioParam} */
  positionY;
  /** Default 0. Live. @readonly @type {AudioParam} */
  positionZ;
  /** Default 1. Stored only. @readonly @type {AudioParam} */
  orientationX;
  /** Default 0. Stored only. @readonly @type {AudioParam} */
  orientationY;
  /** Default 0. Stored only. @readonly @type {AudioParam} */
  orientationZ;

  /**
   * Sets positionX/Y/Z. Needs all three arguments.
   * @param {number} x
   * @param {number} y
   * @param {number} z
   */
  setPosition(x, y, z) {}

  /**
   * Sets orientationX/Y/Z. Needs all three arguments.
   * @param {number} x
   * @param {number} y
   * @param {number} z
   */
  setOrientation(x, y, z) {}

}

/**
 * Pans a source started with it downstream left/right, live. For an
 * oscillator the pan is added to the voice's own `pan` param (the sum
 * clamped to -1..1).
 */
class StereoPannerNode extends AudioNode {

  /**
   * -1..1, default 0. Live. Set it through `pan.value`: assigning a number to
   * `pan` itself replaces the param and has no effect.
   * @readonly @type {AudioParam}
   */
  pan;

}

/**
 * Drives the master bus delay (see the file header). `delayTime` is applied
 * at `connect()` and when a source's `start()` (OscillatorNode or
 * AudioBufferSourceNode) reaches the node. That start also binds the node
 * to the master bus: from then on its `delayTime` is live (`.value` writes
 * and automation reach the bus). The engine clamps the time to
 * 0.001..2 s and uses its own feedback setting (`setDelayFeedback`).
 * For an AudioBufferSourceNode the buffer is also shifted by the delay at
 * `start()` (dropped past the buffer's end).
 */
class DelayNode extends AudioNode {

  /**
   * @param {number} [maxDelayTime=1]  Seconds; <= 0 means 1, capped at 180.
   */
  constructor(maxDelayTime) {}

  /** Seconds, default 0, range 0..maxDelayTime. @readonly @type {AudioParam} */
  delayTime;

}

/**
 * Drives the master bus compressor (see the file header), and compresses an
 * AudioBufferSourceNode's samples at `start()` with the Web Audio parameter
 * meanings below. The params are applied to the bus at `connect()` and when
 * a source's `start()` (OscillatorNode or AudioBufferSourceNode) reaches the
 * node; that start also binds the node to the master bus, and from then on
 * threshold, ratio, attack and release are live (`.value` writes and
 * automation). The buffer-source pass uses the values at `start()` only.
 *
 * Unit conversion onto the bus: `threshold` dB becomes the bus's linear
 * level (10^(dB/20), so -24 dB is about 0.063); attack and release seconds
 * become milliseconds. The bus clamps attack to 0.1..100 ms, so an `attack`
 * above 0.1 s acts as 0.1 s on the bus (the buffer-source pass uses the
 * full value), and release to 1..1000 ms.
 */
class DynamicsCompressorNode extends AudioNode {

  /** dB, default -24, -100..0. @readonly @type {AudioParam} */
  threshold;

  /** dB, default 30, 0..40. Buffer-source processing only: the bus has no knee. @readonly @type {AudioParam} */
  knee;

  /** Default 12, 1..20. @readonly @type {AudioParam} */
  ratio;

  /** Seconds, default 0.003, 0..1. The bus caps it at 0.1 s. @readonly @type {AudioParam} */
  attack;

  /** Seconds, default 0.25, 0..1. @readonly @type {AudioParam} */
  release;

  /**
   * dB of gain reduction left by the last buffer-source pass (0 until one
   * has run). It does not follow the live master compressor.
   * @readonly @type {number}
   */
  reduction;

}

/**
 * Drives the master bus distortion in soft-clip mode (see the file header).
 * `curve` is applied only to AudioBufferSourceNode samples at `start()`.
 */
class WaveShaperNode extends AudioNode {

  /**
   * A copy of the curve, or null when unset. Assigning copies a Float32Array
   * or plain array of numbers in; null or undefined clears it; anything else
   * (another typed array, a detached one) throws TypeError.
   * @type {Float32Array|null}
   */
  curve;

  /** 'none' (default) | '2x' | '4x'. Stored only; other values are ignored. @type {string} */
  oversample;

}

/**
 * Drives the master bus's algorithmic reverb (see the file header); the
 * impulse response is used only to convolve AudioBufferSourceNode samples at
 * `start()` (a mono source comes out stereo; more than 2 channels pass
 * through unconvolved).
 */
class ConvolverNode extends AudioNode {

  /**
   * The impulse response, or null (the initial value). Assigning null or
   * undefined clears it; anything that is not an AudioBuffer throws TypeError.
   * @type {AudioBuffer|null}
   */
  buffer;

  /** Default true. @type {boolean} */
  normalize;

}

/**
 * Placeholder for graph compatibility: routes nothing, but the `start()`
 * graph walk passes through it to the nodes behind it.
 */
class ChannelSplitterNode extends AudioNode {

  /** @param {number} [numberOfOutputs=6]  Clamped to 1..32 (<= 0 means 6). */
  constructor(numberOfOutputs) {}

  /** @readonly @type {number} */
  numberOfOutputs;

}

/**
 * Placeholder for graph compatibility, like ChannelSplitterNode.
 */
class ChannelMergerNode extends AudioNode {

  /** @param {number} [numberOfInputs=6]  Clamped to 1..32 (<= 0 means 6). */
  constructor(numberOfInputs) {}

  /** @readonly @type {number} */
  numberOfInputs;

}

/**
 * A MediaStream (docs/media-recorder-api.js) as a graph node: the sound tracks
 * it has when the node is made, heard as far as the graph leads to
 * `destination`, as a media element's node is (`createMediaElementSource`).
 *
 * For getUserMedia's own stream, the microphone, it carries no audio through
 * the graph: its only effect is that connecting it to an AnalyserNode sets the
 * analyser's `source` to 1. Hearing the mic is `ctx.micMuted` /
 * `micMonitorGain` / `micBus`.
 */
class MediaStreamAudioSourceNode extends AudioNode {}

/**
 * A place for the graph to end in other than the output: what is connected to
 * it is not heard, but is the sound of the one track in `stream`, to be sent
 * (docs/webrtc-api.js) or recorded (docs/media-recorder-api.js). GainNodes and
 * StereoPannerNodes on the way count; other effects on the way are the master
 * bus's, and so are not in it.
 */
class MediaStreamAudioDestinationNode extends AudioNode {

  /** @param {AudioContext} context */
  constructor(context) {}

  /** Stereo, at the context's rate. @readonly @type {MediaStream} */
  stream;

}

/**
 * The listener, `ctx.listener`: a plain object, not a class instance. The
 * methods set the engine's listener, which every spatialized voice and
 * playback is heard from.
 *
 * Differs from Web Audio: the position/forward/up AudioParams exist but are
 * not wired to the engine; use the methods.
 */
class AudioListener {

  /** @param {number} x @param {number} y @param {number} z */
  setPosition(x, y, z) {}

  /**
   * Forward vector then up vector. Needs all six arguments.
   * @param {number} fx @param {number} fy @param {number} fz
   * @param {number} ux @param {number} uy @param {number} uz
   */
  setOrientation(fx, fy, fz, ux, uy, uz) {}

  /** Used for Doppler. @param {number} x @param {number} y @param {number} z */
  setVelocity(x, y, z) {}

  /** Same as setPosition. @param {number} x @param {number} y @param {number} z */
  setListenerPosition(x, y, z) {}

  /** Same as setOrientation. */
  setListenerOrientation(fx, fy, fz, ux, uy, uz) {}

  /** Default 0. Not wired. @readonly @type {AudioParam} */
  positionX;
  /** Default 0. Not wired. @readonly @type {AudioParam} */
  positionY;
  /** Default 0. Not wired. @readonly @type {AudioParam} */
  positionZ;
  /** Default 0, -1..1. Not wired. @readonly @type {AudioParam} */
  forwardX;
  /** Default 0, -1..1. Not wired. @readonly @type {AudioParam} */
  forwardY;
  /** Default -1, -1..1. Not wired. @readonly @type {AudioParam} */
  forwardZ;
  /** Default 0, -1..1. Not wired. @readonly @type {AudioParam} */
  upX;
  /** Default 1, -1..1. Not wired. @readonly @type {AudioParam} */
  upY;
  /** Default 0, -1..1. Not wired. @readonly @type {AudioParam} */
  upZ;

}

/**
 * Entry point. `webkitAudioContext` is the same constructor. Takes no
 * options (any argument is ignored). See the file header for how contexts
 * share the one engine. The engine methods (clips, playbacks, streams,
 * voices, wavetables, buses, master bus, head model, offline rendering,
 * presets) are in `audio-engine-api.js`.
 */
class AudioContext {

  constructor() {}

  // ── Properties ──────────────────────────────────────────────────────────

  /** Engine time in seconds; shared by every context. @readonly @type {number} */
  currentTime;

  /** The engine sample rate. @readonly @type {number} */
  sampleRate;

  /** 'running' | 'suspended' | 'closed'. @readonly @type {string} */
  state;

  /**
   * Output latency in seconds as the device layer measures it now (0 headless).
   * PipeWire: one graph period plus the measured delay to the device;
   * WASAPI and CoreAudio: the device buffer only, a lower bound.
   * @readonly @type {number}
   */
  outputLatency;

  /** Always 0. @readonly @type {number} */
  baseLatency;

  /** @readonly @type {AudioDestinationNode} */
  destination;

  /** @readonly @type {AudioListener} */
  listener;

  /** @readonly @type {AudioWorklet} */
  audioWorklet;

  /** Not in Web Audio. Engine master gain, 0..2: the user's volume setting (1 unless changed). @type {number} */
  masterGain;

  /** Not in Web Audio. Whether startRecording is active. @readonly @type {boolean} */
  recording;

  /** Not in Web Audio. Doppler scale: 0 disables, 1 physical (default), > 1 exaggerates. @type {number} */
  dopplerFactor;

  /**
   * Not in Web Audio. Default true: captured mic audio is not played to the
   * output. Analysis and `bro.mic` taps see the mic either way.
   * @type {boolean}
   */
  micMuted;

  /** Not in Web Audio. Mic monitor level when unmuted, default 0.5. @type {number} */
  micMonitorGain;

  /** Not in Web Audio. Bus the mic monitor goes to; -1 (default) = straight to the output. @type {number} */
  micBus;

  // ── Lifecycle ───────────────────────────────────────────────────────────

  /**
   * Pauses the engine clock: every voice, clip, schedule and `currentTime`
   * freezes (all contexts). No-op once closed.
   * @returns {Promise<void>}  already resolved
   */
  suspend() {}

  /** Unpauses the engine. No-op once closed. @returns {Promise<void>} */
  resume() {}

  /**
   * Stops and removes this context's oscillator voices, stops mic capture
   * and recording, and pauses the engine.
   * @returns {Promise<void>}
   */
  close() {}

  // ── Node factories ──────────────────────────────────────────────────────

  /** @returns {GainNode} */
  createGain() {}

  /** Allocates an engine voice (sine, 440 Hz). @returns {OscillatorNode} */
  createOscillator() {}

  /**
   * Each half is a Float32Array or a plain array of numbers; anything else
   * (another typed array, a detached one, an ArrayBuffer) throws TypeError.
   * Unlike Web Audio the lengths may differ: the shorter half is
   * zero-padded to the longer. `options.disableNormalization` is read only
   * when it is a boolean.
   * @param {Float32Array|Array<number>} real
   * @param {Float32Array|Array<number>} imag
   * @param {PeriodicWaveOptions} [options]
   * @returns {PeriodicWave|null} null with fewer than two arguments
   */
  createPeriodicWave(real, imag, options) {}

  /** See BiquadFilterNode (throws when the 4 slots are taken). @returns {BiquadFilterNode} */
  createBiquadFilter() {}

  /** @returns {AnalyserNode} */
  createAnalyser() {}

  /** @returns {AudioBufferSourceNode} */
  createBufferSource() {}

  /**
   * Unlike Web Audio, a zero length does not throw (a negative one reads as
   * 0). A buffer over 2^28 samples (numberOfChannels x length) is a
   * RangeError, as is one that cannot be allocated.
   * @param {number} [numberOfChannels=1]  Clamped to 1..32.
   * @param {number} [length=0]  Frames, saturated into the int32 range.
   * @param {number} [sampleRate]  Default: the context rate. Honoured when
   *   the buffer plays (see AudioBuffer).
   * @returns {AudioBuffer}
   */
  createBuffer(numberOfChannels, length, sampleRate) {}

  /** @returns {PannerNode} */
  createPanner() {}

  /** @returns {StereoPannerNode} */
  createStereoPanner() {}

  /** @param {number} [maxDelayTime=1] @returns {DelayNode} */
  createDelay(maxDelayTime) {}

  /** @returns {DynamicsCompressorNode} */
  createDynamicsCompressor() {}

  /** @returns {WaveShaperNode} */
  createWaveShaper() {}

  /** @returns {ConvolverNode} */
  createConvolver() {}

  /** @param {number} [numberOfOutputs=6] @returns {ChannelSplitterNode} */
  createChannelSplitter(numberOfOutputs) {}

  /** @param {number} [numberOfInputs=6] @returns {ChannelMergerNode} */
  createChannelMerger(numberOfInputs) {}

  /**
   * TypeError("Expected MediaStream argument") for anything that is not a
   * MediaStream; undefined with no argument.
   * @param {MediaStream} stream
   * @returns {MediaStreamAudioSourceNode}
   */
  createMediaStreamSource(stream) {}

  /** @returns {MediaStreamAudioDestinationNode} */
  createMediaStreamDestination() {}

  /**
   * An <audio> or <video> element's sound as a node. From then on it is heard
   * only as far as the graph leads to `destination`, at the element's volume
   * times the GainNodes and StereoPannerNodes on the way. As for every live
   * source, other effects on the way are the master bus's, and an analyser
   * reads the output mix. TypeError for anything else, InvalidStateError for
   * an element that has a node.
   * @param {HTMLMediaElement} element
   * @returns {MediaElementAudioSourceNode}
   */
  createMediaElementSource(element) {}

  /** See `audio-engine-api.js`. @param {number} [maxVoices=16] @returns {VoiceAllocator} */
  createVoiceAllocator(maxVoices) {}

  /** The engine-wide matrix; see `audio-engine-api.js`. @returns {ModMatrix} */
  createModMatrix() {}

  /** Same as createModMatrix. @returns {ModMatrix} */
  getModMatrix() {}

  /** See `audio-engine-api.js`. @returns {MidiInput|null} null without an engine */
  createMidiInput() {}

  /**
   * TypeError("Expected VoiceAllocator argument") for anything that is not a
   * VoiceAllocator; undefined with no argument. See `audio-engine-api.js`.
   * @param {VoiceAllocator} allocator
   * @returns {Sequence}
   */
  createSequence(allocator) {}

  // ── Decoding ────────────────────────────────────────────────────────────

  /**
   * Decodes WAV / FLAC / MP3 / Ogg Vorbis / Ogg Opus / M4A (AAC) bytes
   * synchronously (format from the leading bytes; Opus decodes at 48 kHz
   * over libopus, in every build with vcpkg - without libopus Opus input
   * fails with a reason saying so; AAC is LC, HE and HE v2),
   * resamples to the engine rate, and returns an already-settled promise of
   * an AudioBuffer.
   * The AudioBuffer (and the promise object itself, so
   * `ctx.decodeAudioData(bytes).samples` works without awaiting) also carry
   * the AudioDecodedBuffer fields. `successCallback` / `errorCallback` are
   * called before the promise settles. Failure rejects with an Error named
   * 'EncodingError' - except that bad or undecodable input with NO callbacks
   * returns null instead of a promise. No argument rejects with an Error
   * named 'TypeError'.
   * @param {ArrayBuffer|ArrayBufferView} audioData
   * @param {function(AudioBuffer): void} [successCallback]
   * @param {function(Error): void} [errorCallback]
   * @returns {Promise<AudioBuffer>|null}
   */
  decodeAudioData(audioData, successCallback, errorCallback) {}

  /**
   * Decodes a file synchronously (resampled to the engine rate): the same
   * formats as decodeAudioData, chosen by extension (.wav .flac .mp3
   * .ogg .opus .m4a .m4b .mp4; .ogg/.opus sniff Vorbis vs Opus).
   * @param {string} path
   * @returns {AudioDecodedBuffer|null} null when missing or undecodable
   */
  decodeAudioFile(path) {}

  // ── Recording & WAV ─────────────────────────────────────────────────────

  /**
   * Starts capturing the engine's final output: the master mix after the
   * master gain and the limiter, on both the device and the headless render
   * paths, so a headless `advanceTime` capture is what a listener would hear.
   * `channels` 1 (default) folds to mono, 2 keeps the stereo mix interleaved.
   * `seconds` (default 60) sizes the ring; the capture keeps the last
   * `seconds` of output, capped at 2^27 samples in all.
   * @param {{channels?: 1|2, seconds?: number}} [opts]
   */
  startRecording(opts) {}

  /** Not in Web Audio. Channel count of the current or last capture. @readonly @type {number} */
  recordingChannels;

  /**
   * Stops and returns the capture at the engine rate: mono samples, or
   * interleaved L/R pairs for a stereo capture.
   * @returns {Float32Array|null} null when nothing was recorded
   */
  stopRecording() {}

  /**
   * Writes the last recording (call after stopRecording) as a 16-bit WAV
   * with the capture's channel count.
   * @param {string} path
   * @returns {boolean}
   */
  exportRecordingToWav(path) {}

  /**
   * Writes interleaved float samples as a 16-bit WAV. Needs all four
   * arguments (false otherwise). TypeError when `samples` is not a
   * Float32Array (another element type or a detached array included); false
   * when channels or sampleRate is not positive or the file cannot be
   * written.
   * @param {string} path
   * @param {Float32Array} samples
   * @param {number} channels
   * @param {number} sampleRate
   * @returns {boolean}
   */
  saveWav(path, samples, channels, sampleRate) {}

}

// ── OfflineAudioContext ─────────────────────────────────────────────────────

/**
 * Renders a node graph as fast as it can into an AudioBuffer instead of
 * playing it. It has every `create*` factory of an AudioContext (and
 * `createBuffer`, `decodeAudioData`, `createPeriodicWave`), plus
 * `createConstantSource` and `createIIRFilter`; `destination`, `listener`
 * (its params automate per quantum), addEventListener and friends,
 * `oncomplete` and `onstatechange`. The live-engine members (buses, clips,
 * voices, renderBlock) are not on it.
 *
 * Rendering starts after the script that called `startRendering()` (in a
 * promise job) and runs without yielding up to the next `suspend` time or the
 * end. Then the promise resolves with the buffer, and in a later job
 * `complete` (an OfflineAudioCompletionEvent with `renderedBuffer`) fires and
 * `state` is 'closed'. `statechange` fires for 'running', 'suspended' and
 * 'closed'.
 *
 * @example
 *   const ctx = new OfflineAudioContext(1, 44100, 44100);   // or ({numberOfChannels, length, sampleRate})
 *   const osc = ctx.createOscillator();
 *   osc.connect(ctx.destination);
 *   osc.start();
 *   const buffer = await ctx.startRendering();
 */
class OfflineAudioContext {
  /**
   * @param {number|{numberOfChannels?: number, length: number, sampleRate: number}} channelsOrOptions
   *   1..32 channels (default 1 in the options form).
   * @param {number} [length] Frames, at least 1. NotSupportedError otherwise.
   * @param {number} [sampleRate] 3000..768000. NotSupportedError otherwise.
   */
  constructor(channelsOrOptions, length, sampleRate) {}

  /** @readonly @type {number} */ length;
  /** @readonly @type {number} */ sampleRate;
  /** The time rendered so far (at a suspend, the suspend time). @readonly @type {number} */ currentTime;
  /** 'suspended' until startRendering, 'running', 'suspended' at a suspend, then 'closed'. @readonly @type {string} */ state;
  /** @readonly @type {AudioWorklet} */ audioWorklet;

  /** Rejects with InvalidStateError when called a second time. @returns {Promise<AudioBuffer>} */
  startRendering() {}

  /**
   * Stops rendering at `suspendTime`, rounded up to a 128-frame boundary, and
   * resolves there; the graph may then be changed before `resume()`. Rejects
   * with InvalidStateError for a time at or past `length`, one already
   * rendered, or a second suspend at the same quantum.
   * @param {number} suspendTime seconds
   * @returns {Promise<void>}
   */
  suspend(suspendTime) {}

  /** Goes on after a suspend. InvalidStateError before startRendering or once closed. @returns {Promise<void>} */
  resume() {}

  /** @returns {ConstantSourceNode} */
  createConstantSource() {}

  /**
   * @param {number[]|Float32Array} feedforward 1..20 coefficients, not all zero
   * @param {number[]|Float32Array} feedback 1..20 coefficients, feedback[0] not zero
   * @returns {IIRFilterNode}
   */
  createIIRFilter(feedforward, feedback) {}
}

/** The `complete` event: `new OfflineAudioCompletionEvent(type, {renderedBuffer})`. */
class OfflineAudioCompletionEvent {
  /** @readonly @type {AudioBuffer} */ renderedBuffer;
}

/** A constant (its `offset` param, automatable) from start() to stop(); offline only. */
class ConstantSourceNode extends AudioNode {
  /** a-rate, default 1. @readonly @type {AudioParam} */ offset;
  /** @param {number} [when] */ start(when) {}
  /** @param {number} [when] */ stop(when) {}
}

/** A general IIR filter (Web Audio's difference equation); offline only. */
class IIRFilterNode extends AudioNode {
  /**
   * @param {Float32Array} frequencyHz
   * @param {Float32Array} magResponse
   * @param {Float32Array} phaseResponse
   */
  getFrequencyResponse(frequencyHz, magResponse, phaseResponse) {}
}

// ── AudioWorklet ────────────────────────────────────────────────────────────

/**
 * `context.audioWorklet`, on an AudioContext and an OfflineAudioContext alike:
 * runs modules on a thread of its own, in an AudioWorkletGlobalScope, where
 * they register AudioWorkletProcessors. Not constructible.
 *
 * Offline, process() is called in graph order at the frame it renders, so the
 * result is exact. Live, the thread renders ahead of the audio callback, which
 * never waits for it:
 * - What a worklet makes is heard about 1024 frames (21 ms at 48 kHz) after it
 *   is computed. When the thread falls behind there is a gap, and the lead
 *   grows, up to 4096 frames.
 * - A live source feeding a worklet is held back about 1024 frames more. All
 *   of that source's connections, the ones straight to the destination too,
 *   are delayed alike, until it ends.
 * - `currentTime` / `currentFrame` in process() are when the quantum is heard.
 * - GainNode and StereoPannerNode params on the way in or out are applied per
 *   sample; a PannerNode after a worklet places it. A DelayNode, compressor,
 *   shaper, convolver or filter is a master-bus effect as for any live source.
 * - Oscillators, buffer sources, media elements and the microphone can feed a
 *   worklet. Audio connected to an AudioWorkletNode's AudioParam has no effect,
 *   and a worklet connected back to itself hears silence.
 *
 * @example
 *   await ctx.audioWorklet.addModule('noise.js');
 *   const node = new AudioWorkletNode(ctx, 'noise', { parameterData: { level: 0.2 } });
 *   node.connect(ctx.destination);
 *   // noise.js
 *   registerProcessor('noise', class extends AudioWorkletProcessor {
 *     static get parameterDescriptors() { return [{ name: 'level', defaultValue: 1 }]; }
 *     process(inputs, outputs, parameters) {
 *       const level = parameters.level;
 *       for (const ch of outputs[0])
 *         for (let i = 0; i < ch.length; i++)
 *           ch[i] = (Math.random() * 2 - 1) * (level.length > 1 ? level[i] : level[0]);
 *       return true;
 *     }
 *   });
 */
class AudioWorklet {
  /**
   * Runs a module: a path or URL as `new Worker` takes it, or a blob: or data:
   * URL. It may import others. Resolves once it has run, on a later frame
   * tick; a module already added to this context is not run again. Rejects
   * with AbortError when it cannot be read, or with the error it threw (name
   * and message).
   * @param {string} moduleURL
   * @returns {Promise<void>}
   */
  addModule(moduleURL) {}

  /** To the global scope's `port`; there from the first addModule(). @readonly @type {MessagePort} */
  port;
}

/**
 * A node whose sound a registered processor makes. `extends AudioWorkletNode`
 * works. A live node is kept while process() returns true or something is
 * connected to it.
 */
class AudioWorkletNode extends AudioNode {
  /**
   * InvalidStateError when no processor `name` is registered in the context,
   * NotSupportedError with neither inputs nor outputs, IndexSizeError when
   * outputChannelCount has not one entry (1..32) per output.
   * @param {AudioContext|OfflineAudioContext} context
   * @param {string} name
   * @param {Object} [options]
   * @param {number} [options.numberOfInputs=1]
   * @param {number} [options.numberOfOutputs=1]
   * @param {number[]} [options.outputChannelCount] Without it, a node with one
   *   input and one output has its input's channels on its output, any other 1.
   * @param {Object<string, number>} [options.parameterData] The params' first values.
   * @param {*} [options.processorOptions] Cloned for the processor's constructor.
   * @param {number} [options.channelCount]
   * @param {string} [options.channelCountMode]
   * @param {string} [options.channelInterpretation]
   */
  constructor(context, name, options) {}

  /**
   * The params `parameterDescriptors` names. Each also has a settable
   * `automationRate`, 'a-rate' or 'k-rate'.
   * @readonly @type {Map<string, AudioParam>}
   */
  parameters;

  /** To the processor's `port`. Messages are structured clones, delivered on the frame tick. @readonly @type {MessagePort} */
  port;

  /**
   * The processor's constructor or process() threw: `{type: 'processorerror',
   * message, error}`. The node is silent from then on. Also as listeners.
   * @type {?function(Object): void}
   */
  onprocessorerror;
}

/**
 * In a module's global scope, beside `currentFrame`, `currentTime`,
 * `sampleRate` and `port`. That scope has console, URL, TextEncoder /
 * TextDecoder, structuredClone, EventTarget and MessageChannel, and no timers,
 * fetch or files.
 */
class AudioWorkletProcessor {
  /** To the node's `port`. @readonly @type {MessagePort} */
  port;

  /**
   * Makes one quantum of 128 frames. The arrays are reused from call to call.
   * @param {Float32Array[][]} inputs [input][channel]; no channels when nothing is connected
   * @param {Float32Array[][]} outputs [output][channel], zeroed
   * @param {Object<string, Float32Array>} parameters 128 values, or 1 when the
   *   param does not change within the quantum
   * @returns {boolean} true to be called again while nothing is connected
   */
  process(inputs, outputs, parameters) {}
}

/**
 * In a module's global scope only. NotSupportedError for an empty name or one
 * already registered. The class may have a static `parameterDescriptors`:
 * `[{name, defaultValue = 0, minValue, maxValue, automationRate = 'a-rate'}]`.
 * @param {string} name
 * @param {function(new:AudioWorkletProcessor, Object)} processorCtor
 */
function registerProcessor(name, processorCtor) {}

// ── Microphone ───────────────────────────────────────────────────────────────

/**
 * Starts engine mic capture (default device) and resolves with a MediaStream
 * for `ctx.createMediaStreamSource`. The constraints are ignored. Rejects
 * with Error("Failed to access microphone") when capture cannot start.
 *
 * Capture feeds the mic analysis ring (AnalyserNode `source` 1 / 2) and every
 * `bro.mic` tap. It is not heard unless `ctx.micMuted = false` (then at
 * `ctx.micMonitorGain`, on `ctx.micBus`). `ctx.close()` stops capture.
 * The same function is also the global `__nativeGetUserMedia`.
 *
 * For fixed-size PCM chunks at a chosen rate (speech, ML, level meters) use
 * `bro.mic` instead: `bro.mic.start({ chunkFrames, targetRate, agc, live,
 * samples, onChunk, ... })`, `stop`, `isActive`, `engineRate`, `stats`,
 * `levels`, `feed` and `drain` (deliver pending chunks now, instead of
 * waiting for the once-per-frame drain). See `mic-api.js`.
 *
 * @example
 *   const ctx = new AudioContext();
 *   const stream = await navigator.mediaDevices.getUserMedia({ audio: true });
 *   const an = ctx.createAnalyser();
 *   ctx.createMediaStreamSource(stream).connect(an);   // an.source becomes 1
 *   const buf = new Float32Array(an.fftSize);
 *   an.getFloatTimeDomainData(buf);
 *
 * @param {MediaStreamConstraints} [constraints]
 * @returns {Promise<MediaStream>}
 */
navigator.mediaDevices.getUserMedia = function(constraints) {};
