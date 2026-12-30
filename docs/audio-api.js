/**
 * =============================================================================
 * AudioContext & friends - Web-Audio-shaped front end over broaudio
 * =============================================================================
 *
 * The binding lives in broaudio (`../broaudio/src/api`) and is installed once
 * per realm on the main thread. It is NOT available inside a Worker.
 *
 * An AudioContext is Web Audio's node graph, rendered on the audio thread in
 * quanta of 128 frames by the same code an OfflineAudioContext renders with:
 * the same graph gives the same samples in both. Nodes sound as far as they
 * are connected to `destination`, and any number of any kind may be. a-rate
 * params follow their automation frame by frame, audio may be connected to a
 * param, channels are mixed up and down, and a cycle is allowed through a
 * DelayNode (whose delay is then at least a quantum). What a script changes in
 * one go is heard in one go, at a quantum's edge. Beyond Web Audio's rules:
 *
 * - ONE ENGINE. The graphs of every context, and the engine's own voices and
 *   clips, are mixed by one process-wide engine. `currentTime` never restarts,
 *   `suspend()` stops one context's graph and clock; when no context is running
 *   the engine rests too, with every clip, voice and schedule on it.
 * - CONNECTING DOES NOT CLICK. A connection made or cut while it carries sound
 *   is faded over one quantum (2.7 ms at 48 kHz). A source's own start and stop
 *   are at the exact frame, as Web Audio has them: a tone stopped in the middle
 *   of a cycle clicks, so ramp its gain down first.
 * - AFTER THE GRAPH COMES THE MASTER BUS. `destination` is the engine's master
 *   bus: `ctx.masterGain`, its effects (`setBus*` with bus 0) and the limiter,
 *   which begins to turn down what comes near full scale. Leave several loud
 *   sounds at once some room. A DynamicsCompressorNode, DelayNode,
 *   ConvolverNode or BiquadFilterNode is only on its own path and has nothing to
 *   do with the buses' effects.
 * - EVENTS ARRIVE ON THE FRAME TICK. `ended` (an AudioScheduledSourceNode's:
 *   `onended` and listeners) and an AudioContext's `statechange` are delivered
 *   by bro's frame pump, once per frame, including while `bro.time` is paused,
 *   and at the end of each `ctx.renderBlock()`: on the first frame after the
 *   source ended, not at the exact sample. Nodes and contexts are EventTargets.
 *   What a handler throws is reported and stops nothing.
 * - A PLAYING SOURCE IS KEPT, with the nodes after it, until it has ended: a
 *   sound can be started and forgotten. What nothing reaches any more, a cycle
 *   of nodes included, is collected.
 * - UNDERSCORE PROPERTIES ARE INTERNAL. `_listeners` (addEventListener),
 *   `_buffer` (a buffer source's or convolver's AudioBuffer), and on the synth
 *   helpers `_laneCbs` (Sequence lane callbacks), `_voiceSetup`, `_cc_<n>`,
 *   `_rawCb`, `_pitchBendCb`, `_connectedAllocator` and `_allocator` hold what
 *   the collector must see. They are not API: do not read, write or rely on them.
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
 * - WEB AUDIO'S OWN ARGUMENTS ARE CHECKED AS IT SAYS. For a node's options, an
 *   AudioParam's value and scheduling calls, start() and stop(): TypeError for
 *   a number that is missing or not finite and for an unknown enumeration
 *   value in the options, RangeError for a negative time. An unknown value
 *   written to an attribute such as `type` is ignored.
 * - Node constructors are Web Audio's: `new GainNode(ctx, { gain: 0.5 })`, the
 *   first argument an AudioContext or OfflineAudioContext (TypeError
 *   otherwise). Options may hold the node's params by name, its other
 *   attributes, and channelCount, channelCountMode and channelInterpretation.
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
 * VoiceAllocator, ModMatrix, MidiInput and Sequence. That half is documented in
 * `audio-engine-api.js`.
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
 *   // An oscillator through a gain and a stereo panner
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
 *   g.gain.setValueAtTime(0.3, ctx.currentTime);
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
 * The audio is resampled: by `decodeAudioFile` to the engine rate, by
 * `decodeAudioData` to the context's.
 * @typedef {Object} AudioDecodedBuffer
 * @property {Float32Array} samples -  Interleaved samples, `numFrames * channels` long.
 * @property {number} channels -  Channel count of the file.
 * @property {number} sampleRate -  The rate it was resampled to (not the file's).
 * @property {number} numFrames -  Frames after resampling.
 */

/**
 * The third argument of `createPeriodicWave`, and with `real` and `imag` in it
 * the second of `new PeriodicWave(ctx, options)`.
 * @typedef {Object} PeriodicWaveOptions
 * @property {Float32Array|Array<number>} [real] -  `new PeriodicWave(ctx, options)` only.
 * @property {Float32Array|Array<number>} [imag] -  `new PeriodicWave(ctx, options)` only.
 * @property {boolean} [disableNormalization=false] -  Keep the summed table's
 *   amplitude instead of scaling its peak to 1.
 */

/**
 * The option object of `new AudioBuffer(options)`.
 * @typedef {Object} AudioBufferOptions
 * @property {number} length -  Frames, at least 1 (NotSupportedError otherwise;
 *   TypeError when missing). numberOfChannels x length over 2^28 samples is a
 *   RangeError.
 * @property {number} [numberOfChannels=1] -  1..32, NotSupportedError otherwise.
 * @property {number} sampleRate -  The rate the frames are at; see AudioBuffer.
 *   TypeError when missing.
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
 * The timeline is Web Audio's, followed frame by frame ('a-rate') or once a
 * quantum ('k-rate'); audio connected to the param is added to it, and the sum
 * is clamped into [minValue, maxValue]. A time already past counts from now. A
 * ramp with no earlier event starts from `.value` at the call's `currentTime`.
 * NotSupportedError for an event inside a value curve, or a curve over events.
 */
class AudioParam {

  /**
   * Reading returns the timeline evaluated at `currentTime` (the value set
   * when nothing is scheduled; what is connected to the param is not in it).
   * Writing is a setValueAtTime(value, currentTime): a step, from the next
   * quantum. What is scheduled later still happens (cancelScheduledValues takes
   * it away). To change a level that is heard, ramp it.
   * @type {number}
   */
  value;

  /**
   * 'a-rate' or 'k-rate'. InvalidStateError for setting 'a-rate' on a param
   * that is always k-rate (AudioBufferSourceNode's, DynamicsCompressorNode's).
   * @type {string}
   */
  automationRate;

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
   * RangeError for a value of 0. From 0, or from the other sign, there is no
   * such ramp: the old value holds until `endTime`.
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

/** Base of every node class below. */
class AudioNode {

  /**
   * Connects `output` to a node's `input`, or to an AudioParam (whose value
   * then has the sound added, mixed down to one channel). Any number of
   * connections may meet at one input; the same one twice is one. Returns the
   * destination node, so calls chain; undefined for a param. TypeError when
   * `destination` is neither, InvalidAccessError when it is of another
   * context, IndexSizeError for an output or input that is not there. It may
   * be called while everything plays.
   * @param {AudioNode|AudioParam} destination
   * @param {number} [output=0]
   * @param {number} [input=0]  Nodes only.
   * @returns {AudioNode|undefined} destination
   */
  connect(destination, output, input) {}

  /**
   * Cuts connections: all of them with no argument, those of one output
   * (`disconnect(1)`), or those to a node or param, narrowed by `output` and
   * `input`. InvalidAccessError when there is no such connection.
   * @param {AudioNode|AudioParam|number} [destination]
   * @param {number} [output]
   * @param {number} [input]
   */
  disconnect(destination, output, input) {}

  /**
   * An EventTarget subset. Adds a function listener for `type`; the same
   * (type, listener) pair is added only once, and `options.once` removes it
   * before its first call. It is called with `this` = the node and the event
   * `{ type, target, currentTarget }`, after the `on<type>` property handler
   * and in the order listeners were added (the list is snapshotted when the
   * event fires). A non-string type or a non-function listener (including an
   * object with `handleEvent`) is ignored; the capture option means nothing here.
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

  /** The context it was made with. @readonly @type {AudioContext|OfflineAudioContext} */
  context;

  /** 0 for sources, the input count for a ChannelMergerNode or AudioWorkletNode, else 1. @readonly @type {number} */
  numberOfInputs;

  /** 0 for the destinations, the output count for a ChannelSplitterNode or AudioWorkletNode, else 1. @readonly @type {number} */
  numberOfOutputs;

  /**
   * How the inputs' channels are mixed, as Web Audio has it. 2 by default (a
   * splitter its output count, a merger 1, an offline destination the
   * context's channels). 1..32, else NotSupportedError; at most 2 on a panner,
   * convolver or compressor, and fixed on a splitter or merger.
   * @type {number}
   */
  channelCount;

  /** 'max', 'clamped-max' or 'explicit' (Web Audio's default per node kind). @type {string} */
  channelCountMode;

  /** 'speakers' or 'discrete' ('discrete' on a splitter). @type {string} */
  channelInterpretation;

}

/** `ctx.destination`: the way to the master bus. Not constructible. */
class AudioDestinationNode extends AudioNode {

  /** 2; an OfflineAudioContext's channels. @readonly @type {number} */
  maxChannelCount;

}

/**
 * A band-limited periodic wave (Chromium's tables). For noise, an envelope or a
 * filter of its own, use an engine voice (`createVoice`, `audio-engine-api.js`)
 * or a SynthGraph (`audio-synth-graph-api.js`).
 */
class OscillatorNode extends AudioNode {

  /**
   * 'sine' (default) | 'square' | 'sawtooth' | 'triangle'; 'custom' after
   * setPeriodicWave (InvalidStateError when assigned). Other names are ignored.
   * @type {string}
   */
  type;

  /** Hz, a-rate, default 440, within half the sample rate. @readonly @type {AudioParam} */
  frequency;

  /** Cents, a-rate, default 0: it plays at frequency * 2^(detune / 1200). @readonly @type {AudioParam} */
  detune;

  /**
   * Called on the first frame tick after it has stopped; see AudioBufferSourceNode.
   * @type {function({type: string, target: OscillatorNode, currentTarget: OscillatorNode}): void|null}
   */
  onended;

  /**
   * Starts at `when` (context seconds), at that frame; a time already past, or
   * none, is now. InvalidStateError on a second call; RangeError for a negative `when`,
   * TypeError for one not finite (a rejected call does not count as the start).
   * @param {number} [when=0]
   */
  start(when) {}

  /**
   * Stops at `when`, at that frame; again before then moves the stop. A stop
   * before the start means it never sounds (it still ends). InvalidStateError
   * when it was never started; RangeError for a negative `when`, TypeError for one not finite.
   * @param {number} [when=0]
   */
  stop(when) {}

  /**
   * Plays `wave` and sets `type` to 'custom'. TypeError for anything that is
   * not a PeriodicWave.
   * @param {PeriodicWave} wave
   */
  setPeriodicWave(wave) {}

}

/** What comes in, times `gain`. */
class GainNode extends AudioNode {

  /** a-rate, default 1, unbounded. @readonly @type {AudioParam} */
  gain;

}

/**
 * A periodic wave of Fourier coefficients (cosine terms in `real`, sine terms
 * in `imag`, index 0 = DC), band-limited when it plays.
 *
 * Each half is an array or typed array of finite numbers (TypeError otherwise), 2
 * or more and as many in both (IndexSizeError). One half not given is zeros,
 * neither given is a sine. No properties or methods.
 */
class PeriodicWave {

  /**
   * @param {AudioContext|OfflineAudioContext} context
   * @param {PeriodicWaveOptions} [options]
   */
  constructor(context, options) {}

}

/** Web Audio's biquad filter, on what is connected to it. Make as many as you like. */
class BiquadFilterNode extends AudioNode {

  /**
   * 'lowpass' | 'highpass' | 'bandpass' | 'notch' | 'allpass' | 'peaking' |
   * 'lowshelf' | 'highshelf'. Other names are ignored.
   * @type {string}
   */
  type;

  /** Hz, a-rate, default 350, 0..half the sample rate. @readonly @type {AudioParam} */
  frequency;

  /** Cents, a-rate, default 0: the filter is at frequency * 2^(detune / 1200). @readonly @type {AudioParam} */
  detune;

  /**
   * a-rate, default 1. As Web Audio has it, in dB for 'lowpass' and 'highpass'
   * (the resonance's height; -3 is flat), a ratio for the others; the shelves
   * do not use it.
   * @readonly @type {AudioParam}
   */
  Q;

  /** dB, a-rate, default 0 (peaking and shelf types). @readonly @type {AudioParam} */
  gain;

  /**
   * The response of the params at `currentTime` (automation and detune
   * included). `frequencyHz` is a Float32Array or a plain array of
   * numbers; the two outputs must be Float32Arrays. TypeError otherwise,
   * including for a detached array. Writes min(lengths) entries.
   * @param {Float32Array|Array<number>} frequencyHz
   * @param {Float32Array} magResponse
   * @param {Float32Array} phaseResponse
   */
  getFrequencyResponse(frequencyHz, magResponse, phaseResponse) {}

}

/**
 * Keeps the latest samples of what is connected to it, mixed down to one
 * channel, and runs a Blackman-windowed FFT on demand; the sound goes on
 * through it unchanged, and it hears it whether or not it is connected onward.
 * With nothing connected to it, it reads the engine's whole output, after the
 * limiter: every context's graph and the engine's own voices and clips.
 *
 * The float `get*` methods take a Float32Array and the byte methods a
 * Uint8Array; anything else (no argument, a plain array, another element type,
 * a detached array) throws TypeError.
 */
class AnalyserNode extends AudioNode {

  /**
   * Not in Web Audio. 0 = what is connected (default), 1 = the engine's
   * microphone ring (needs capture running: getUserMedia or bro.mic), 2 = both
   * summed (the mic part only while `ctx.micMuted` is false). Other values
   * read as 0.
   * @type {number}
   */
  source;

  /** Power of two, 32..32768, default 2048; IndexSizeError otherwise. @type {number} */
  fftSize;

  /** fftSize / 2. @readonly @type {number} */
  frequencyBinCount;

  /** Default -100. Maps dB to the byte range. IndexSizeError unless under maxDecibels. @type {number} */
  minDecibels;

  /** Default -30. @type {number} */
  maxDecibels;

  /** 0..1, default 0.8; IndexSizeError otherwise. @type {number} */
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
 * engine rate. decodeAudioData's buffers are already at the context's rate.
 *
 * `copyFromChannel` / `copyToChannel` take a Float32Array (TypeError
 * otherwise, for a detached one and for a view of a SharedArrayBuffer too).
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
   * `copyFromChannel` read. IndexSizeError for a bad index. The view is held on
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
 * Plays an AudioBuffer, at the buffer's own `sampleRate` resampled to the
 * context's. The samples are taken at `start()`: later writes into the buffer
 * are not heard. `playbackRate`, `detune`, `loop`, `loopStart` and `loopEnd`
 * may be changed while it plays.
 */
class AudioBufferSourceNode extends AudioNode {

  /**
   * An AudioBuffer, or null (the initial value); anything else throws
   * TypeError. InvalidStateError for a second buffer: a source is given one
   * once (null, and then another, is allowed). Give it before the source starts
   * to play: one without a buffer has then already ended.
   * @type {AudioBuffer|null}
   */
  buffer;

  /** @type {boolean} */
  loop;

  /**
   * Seconds into the buffer, default 0. With `loopEnd`, the loop window. The
   * window applies only when 0 <= loopStart < loopEnd; loopEnd is clamped to
   * the buffer's length. Otherwise (including the default loopEnd of 0) the
   * whole buffer loops, and loopStart is not used.
   * @type {number}
   */
  loopStart;

  /** Seconds into the buffer, default 0. See loopStart. @type {number} */
  loopEnd;

  /** k-rate, default 1, at most 1024 times either way; negative plays backwards (start at the end: `start(0, buffer.duration)`). @readonly @type {AudioParam} */
  playbackRate;

  /** Cents, k-rate, default 0: the rate is playbackRate * 2^(detune / 1200). @readonly @type {AudioParam} */
  detune;

  /**
   * Called once the source ends: when the buffer or `duration` runs out (which
   * a loop without `duration` never does) or its `stop()` time is reached. It
   * runs on bro's first frame tick after the end (or at the end of a
   * `ctx.renderBlock()`), not on the audio thread. It is called with `this` =
   * the node and one event `{ type: 'ended', target: node, currentTarget: node }`,
   * before any `addEventListener('ended', ...)` listeners. A source without a
   * buffer plays nothing and ends as soon as it starts. In an OfflineAudioContext
   * it runs in a job of its own once the rendering stops, at a suspend or the end.
   * @type {function({type: string, target: AudioBufferSourceNode, currentTarget: AudioBufferSourceNode}): void|null}
   */
  onended;

  /**
   * Web Audio's `start(when, offset, duration)`, all in seconds:
   * `when` on the context clock, at that frame (0, or any time already past,
   * is now), `offset` into the buffer (clamped to its length), and `duration`
   * of buffer content to play before the source ends, counting content played
   * across loop wraps (so it is measured in buffer time, not wall time when
   * playbackRate is not 1). RangeError when any argument is negative, TypeError when one is not finite;
   * InvalidStateError on a second call.
   * @param {number} [when=0]
   * @param {number} [offset=0]
   * @param {number} [duration]
   */
  start(when, offset, duration) {}

  /** As OscillatorNode's. @param {number} [when=0] */
  stop(when) {}

}

/** A constant (its `offset` param, automatable) from start() to stop(). */
class ConstantSourceNode extends AudioNode {
  /** a-rate, default 1. @readonly @type {AudioParam} */ offset;
  /** As OscillatorNode's. @type {function(Object): void|null} */ onended;
  /** @param {number} [when=0] */ start(when) {}
  /** @param {number} [when=0] */ stop(when) {}
}

/** A general IIR filter (Web Audio's difference equation). `new IIRFilterNode(ctx, { feedforward, feedback })`. */
class IIRFilterNode extends AudioNode {
  /**
   * @param {Float32Array} frequencyHz
   * @param {Float32Array} magResponse
   * @param {Float32Array} phaseResponse
   */
  getFrequencyResponse(frequencyHz, magResponse, phaseResponse) {}
}

/**
 * Puts what is connected to it at a place, heard from `ctx.listener`, as Web
 * Audio has it: distance, orientation and cone. 'equalpower' pans by level
 * alone. 'HRTF' is a head: each ear hears the sound at its own time, the far
 * one in a shadow that low sounds go round; above and below move a notch, and
 * what is behind is duller. No Doppler, no delay for distance and no loss to
 * the air: those are yours to add, or the engine's own for its voices and
 * clips (`setVoiceSpatialPosition`, `setPlaybackPosition`).
 *
 * 
 *   // A sound 4 m off to the left, for headphones.
 *   const ctx = new AudioContext(), from = ctx.createPanner();
 *   from.panningModel = 'HRTF';
 *   from.setPosition(-4, 0, 0);
 *   from.connect(ctx.destination);
 */
class PannerNode extends AudioNode {

  /** 'equalpower' (default) | 'HRTF'. Other values are ignored. @type {string} */
  panningModel;

  /** 'inverse' (default) | 'linear' | 'exponential'; other values are ignored. @type {string} */
  distanceModel;

  /** Default 1. RangeError when negative. @type {number} */
  refDistance;

  /** Default 10000. RangeError unless positive. @type {number} */
  maxDistance;

  /** Default 1. RangeError when negative. @type {number} */
  rolloffFactor;

  /** Degrees, default 360. @type {number} */
  coneInnerAngle;

  /** Degrees, default 360. @type {number} */
  coneOuterAngle;

  /** 0..1, default 0. InvalidStateError outside it. @type {number} */
  coneOuterGain;

  /** Default 0. @readonly @type {AudioParam} */
  positionX;
  /** Default 0. @readonly @type {AudioParam} */
  positionY;
  /** Default 0. @readonly @type {AudioParam} */
  positionZ;
  /** Default 1. @readonly @type {AudioParam} */
  orientationX;
  /** Default 0. @readonly @type {AudioParam} */
  orientationY;
  /** Default 0. @readonly @type {AudioParam} */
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

/** Pans left/right with equal power, as Web Audio has it (a mono sound is 3 dB down in the centre). */
class StereoPannerNode extends AudioNode {

  /**
   * a-rate, -1..1, default 0. Set it through `pan.value`: assigning a number to
   * `pan` itself replaces the param and has no effect.
   * @readonly @type {AudioParam}
   */
  pan;

}

/** Delays what is connected to it. In a cycle the delay is at least a quantum (128 frames). */
class DelayNode extends AudioNode {

  /**
   * NotSupportedError unless maxDelayTime is over 0 and under 180 seconds.
   * @param {AudioContext|OfflineAudioContext} context
   * @param {{maxDelayTime?: number, delayTime?: number}} [options]  maxDelayTime: default 1.
   */
  constructor(context, options) {}

  /** Seconds, a-rate, default 0, 0..maxDelayTime. @readonly @type {AudioParam} */
  delayTime;

}

/** Web Audio's compressor (Chromium's curve, look-ahead of 6 ms and make-up gain), on what is connected to it. */
class DynamicsCompressorNode extends AudioNode {

  /** dB, default -24, -100..0. @readonly @type {AudioParam} */
  threshold;

  /** dB, default 30, 0..40. @readonly @type {AudioParam} */
  knee;

  /** Default 12, 1..20. @readonly @type {AudioParam} */
  ratio;

  /** Seconds, default 0.003, 0..1. @readonly @type {AudioParam} */
  attack;

  /** Seconds, default 0.25, 0..1. @readonly @type {AudioParam} */
  release;

  /** dB (0 or below) it is turning the sound down by now. @readonly @type {number} */
  reduction;

}

/** Shapes what is connected to it by `curve`, which spans -1..1; without one it passes it on. */
class WaveShaperNode extends AudioNode {

  /**
   * A copy of the curve, or null when unset. Assigning copies a Float32Array
   * or plain array of numbers in; null or undefined clears it; anything else
   * (another typed array, a detached one) throws TypeError.
   * @type {Float32Array|null}
   */
  curve;

  /** 'none' (default) | '2x' | '4x'; other values are ignored. @type {string} */
  oversample;

}

/** Convolves what is connected to it with an impulse response, of any length, without added latency. */
class ConvolverNode extends AudioNode {

  /**
   * The impulse response, or null (the initial value, which is silence): 1, 2
   * or 4 channels, at the context's sample rate, else NotSupportedError.
   * Its samples are taken when it is assigned. TypeError for anything that is
   * not an AudioBuffer.
   * @type {AudioBuffer|null}
   */
  buffer;

  /** Default true. Read when `buffer` is assigned. @type {boolean} */
  normalize;

}

/** One output per channel of what is connected to it, each mono. */
class ChannelSplitterNode extends AudioNode {

  /**
   * @param {AudioContext|OfflineAudioContext} context
   * @param {{numberOfOutputs?: number}} [options]  1..32, default 6; IndexSizeError otherwise.
   */
  constructor(context, options) {}

}

/** One channel per input, each mixed down to mono: `source.connect(merger, 0, channel)`. */
class ChannelMergerNode extends AudioNode {

  /**
   * @param {AudioContext|OfflineAudioContext} context
   * @param {{numberOfInputs?: number}} [options]  1..32, default 6; IndexSizeError otherwise.
   */
  constructor(context, options) {}

}

/**
 * The sound of a MediaStream (docs/media-recorder-api.js): the sound tracks it
 * has when the node is made, heard only through the graph, as a media element's
 * (`createMediaElementSource`). `getUserMedia`'s is the microphone (mono, a few
 * quanta late), whatever `ctx.micMuted` says; the engine's own monitor of it is
 * `ctx.micMuted` / `micMonitorGain` / `micBus`.
 */
class MediaStreamAudioSourceNode extends AudioNode {
  /** @readonly @type {MediaStream} */ mediaStream;
}

/** An <audio> or <video> element's sound: see `ctx.createMediaElementSource`. */
class MediaElementAudioSourceNode extends AudioNode {}

/**
 * A place for the graph to end in other than the output: what is connected to
 * it is not heard, but is the sound of the one track in `stream`, to be sent
 * (docs/webrtc-api.js) or recorded (docs/media-recorder-api.js).
 */
class MediaStreamAudioDestinationNode extends AudioNode {

  /** @param {AudioContext} context */
  constructor(context) {}

  /** Stereo, at the context's rate. @readonly @type {MediaStream} */
  stream;

}

/**
 * The listener, `ctx.listener`: a plain object, not a class instance. Every
 * PannerNode of the context is heard from it, and so are the engine's
 * spatialized voices and clips, whose listener it moves. (Move a listener bound
 * to a scene's camera through the scene; a graph reads the engine's wherever
 * this one was not set.)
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

  /** Default 0. @readonly @type {AudioParam} */
  positionX;
  /** Default 0. @readonly @type {AudioParam} */
  positionY;
  /** Default 0. @readonly @type {AudioParam} */
  positionZ;
  /** Default 0. @readonly @type {AudioParam} */
  forwardX;
  /** Default 0. @readonly @type {AudioParam} */
  forwardY;
  /** Default -1. @readonly @type {AudioParam} */
  forwardZ;
  /** Default 0. @readonly @type {AudioParam} */
  upX;
  /** Default 1. @readonly @type {AudioParam} */
  upY;
  /** Default 0. @readonly @type {AudioParam} */
  upZ;

}

/**
 * Entry point. See the file header for how contexts share the one engine. The engine methods (clips, playbacks, streams,
 * voices, wavetables, buses, master bus, head model, offline rendering,
 * presets) are in `audio-engine-api.js`.
 */
class AudioContext {

  /**
   * A context made with a `sampleRate` runs its whole graph at it, worklets,
   * decodeAudioData and what comes in (the microphone, streams, elements)
   * included; the sound is converted to the engine's rate on its way out.
   * `latencyHint` sets how often the device asks for sound, for the engine all
   * contexts share: 'interactive' as often as it can (2.7 ms), 'balanced' every
   * 10 ms, 'playback' every 20 ms, a number half those seconds. Left out it
   * changes nothing. A game on a busy machine wants 'balanced'.
   * @param {Object} [options]
   * @param {'interactive'|'balanced'|'playback'|number} [options.latencyHint]
   * @param {number} [options.sampleRate] 3000..768000, NotSupportedError
   *        otherwise; the engine's when left out. Kept to a whole number.
   */
  constructor(options) {}

  // ── Properties ──────────────────────────────────────────────────────────

  /**
   * Seconds on the engine's clock, less what this context has been suspended
   * while another ran. The engine's own methods (clips, voices, sequences) are
   * scheduled on the engine's.
   * @readonly @type {number}
   */
  currentTime;

  /** The rate its graph runs at. @readonly @type {number} */
  sampleRate;

  /**
   * 'running' | 'suspended' | 'closed'. A new context is 'suspended' and turns to
   * 'running' on the next frame tick; `statechange` follows each change a tick
   * later, after the handlers of the promise it settles.
   * @readonly @type {string}
   */
  state;

  /** Frames in a render quantum: 128. @readonly @type {number} */
  renderQuantumSize;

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
   * Stops this context's graph and `currentTime` where they are. When no other
   * context runs the engine stops with it: every voice, clip and schedule.
   * Rejects with InvalidStateError once closed.
   * @returns {Promise<void>}  Resolves on the next frame tick, when `state` changes.
   */
  suspend() {}

  /** Goes on from there. Resolves and rejects as suspend(). @returns {Promise<void>} */
  resume() {}

  /**
   * The context time that is heard now, and what `performance.now()` was then.
   * @returns {{contextTime: number, performanceTime: number}}
   */
  getOutputTimestamp() {}

  /**
   * Takes this context's graph out of the mix. With the last open context it
   * also stops mic capture and recording and pauses the engine. Rejects with
   * InvalidStateError when it is closed already.
   * @returns {Promise<void>}
   */
  close() {}

  // ── Node factories ──────────────────────────────────────────────────────

  /** @returns {GainNode} */
  createGain() {}

  /** @returns {OscillatorNode} */
  createOscillator() {}

  /**
   * See ScriptProcessorNode.
   * @param {number} [bufferSize=0] 256..16384, a power of 2; 0 leaves it to the engine (2048).
   * @param {number} [numberOfInputChannels=2] 0..32
   * @param {number} [numberOfOutputChannels=2] 0..32
   * @returns {ScriptProcessorNode}
   */
  createScriptProcessor(bufferSize, numberOfInputChannels, numberOfOutputChannels) {}

  /**
   * Both halves, as PeriodicWave has them; TypeError with fewer than two.
   * @param {ArrayLike<number>} real
   * @param {ArrayLike<number>} imag
   * @param {PeriodicWaveOptions} [options]
   * @returns {PeriodicWave}
   */
  createPeriodicWave(real, imag, options) {}

  /** @returns {BiquadFilterNode} */
  createBiquadFilter() {}

  /**
   * @param {number[]|Float32Array} feedforward 1..20 coefficients, not all zero
   * @param {number[]|Float32Array} feedback 1..20 coefficients, feedback[0] not zero
   * @returns {IIRFilterNode}
   */
  createIIRFilter(feedforward, feedback) {}

  /** @returns {ConstantSourceNode} */
  createConstantSource() {}

  /** @returns {AnalyserNode} */
  createAnalyser() {}

  /** @returns {AudioBufferSourceNode} */
  createBufferSource() {}

  /**
   * NotSupportedError for what a buffer cannot be; a buffer over 2^28 samples
   * (numberOfChannels x length) is a RangeError, as is one that cannot be
   * allocated. All three are required.
   * @param {number} numberOfChannels  1..32.
   * @param {number} length  Frames, at least 1.
   * @param {number} sampleRate  3000..768000. Honoured when the buffer plays
   *   (see AudioBuffer).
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
   * TypeError for anything that is not a MediaStream.
   * @param {MediaStream} stream
   * @returns {MediaStreamAudioSourceNode}
   */
  createMediaStreamSource(stream) {}

  /** @returns {MediaStreamAudioDestinationNode} */
  createMediaStreamDestination() {}

  /**
   * An <audio> or <video> element's sound as a node, at the element's volume.
   * From then on it is heard only through the graph. TypeError for anything
   * else, InvalidStateError for an element that has a node.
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
   * called before the promise settles. Failure rejects with a DOMException
   * 'EncodingError', a detached buffer with 'DataCloneError', no argument with a
   * TypeError.
   * @param {ArrayBuffer|ArrayBufferView} audioData
   * @param {function(AudioBuffer): void} [successCallback]
   * @param {function(Error): void} [errorCallback]
   * @returns {Promise<AudioBuffer>}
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
 * playing it. It has every node factory of an AudioContext but the media
 * ones, `createBuffer`, `decodeAudioData`, `createPeriodicWave`; `destination`, `listener`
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
}

/** The `complete` event: `new OfflineAudioCompletionEvent(type, {renderedBuffer})`. */
class OfflineAudioCompletionEvent {
  /** @readonly @type {AudioBuffer} */ renderedBuffer;
}

// ── ScriptProcessorNode ─────────────────────────────────────────────────────

/**
 * Audio made or changed by a handler of the page, a block at a time; from
 * `createScriptProcessor`. What the handler writes is heard two blocks after what
 * it was given, and live the handler runs on the frame tick: with a block
 * shorter than a frame (800 frames at 60 Hz) there are gaps. Use an
 * AudioWorkletNode for anything new.
 *
 * @example
 *   const node = ctx.createScriptProcessor(1024, 1, 1);
 *   node.onaudioprocess = (e) => {
 *     const x = e.inputBuffer.getChannelData(0), y = e.outputBuffer.getChannelData(0);
 *     for (let i = 0; i < x.length; i++) y[i] = Math.tanh(4 * x[i]);
 *   };
 */
class ScriptProcessorNode extends AudioNode {
  /** Frames in a block. @readonly @type {number} */
  bufferSize;

  /** Also as listeners. @type {?function(AudioProcessingEvent): void} */
  onaudioprocess;
}

/** An `audioprocess` event. */
class AudioProcessingEvent {
  /** The context time at which outputBuffer is heard. @readonly @type {number} */ playbackTime;
  /** @readonly @type {AudioBuffer} */ inputBuffer;
  /** Zeroed; the handler's to fill. @readonly @type {AudioBuffer} */ outputBuffer;
}

// ── AudioWorklet ────────────────────────────────────────────────────────────

/**
 * `context.audioWorklet`, on an AudioContext and an OfflineAudioContext alike:
 * runs modules on a thread of its own, in an AudioWorkletGlobalScope, where
 * they register AudioWorkletProcessors. Not constructible.
 *
 * An AudioWorkletNode is a node like any other: audio may be connected to its
 * params, and it may be in a cycle through a DelayNode. While a context has one
 * the whole graph is rendered on this thread. Offline that is exact. Live, it is
 * ahead of the audio callback, which never waits for it: everything is heard
 * about 1024 frames (21 ms at 48 kHz) after it is computed, what a script changes
 * too. When the thread falls behind there is a gap, and the lead grows, up to
 * 4096 frames. `currentTime` / `currentFrame` in process() are when the quantum
 * is heard.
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

  /**
   * To the global scope's `port`. As any MessagePort, it and the ones below keep
   * what comes until `onmessage` is set or start() is called.
   * @readonly @type {MessagePort}
   */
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
   * The processor's constructor or process() threw: an ErrorEvent, whose
   * filename, lineno and colno say where when it was an Error. The node is silent
   * from then on. Also as listeners.
   * @type {?function(ErrorEvent): void}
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
   * Makes one quantum of 128 frames. The arrays are frozen, and reused from call
   * to call.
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
 * already registered. The class may have a static `parameterDescriptors`,
 * any iterable of them: `[{name, defaultValue = 0, minValue, maxValue, automationRate = 'a-rate'}]`.
 * @param {string} name
 * @param {function(new:AudioWorkletProcessor, Object)} processorCtor
 */
function registerProcessor(name, processorCtor) {}

// ── Microphone ───────────────────────────────────────────────────────────────

/**
 * A microphone as a MediaStream for `ctx.createMediaStreamSource`. Which one,
 * echo cancellation, and choosing the output: docs/media-devices-api.js.
 * Capture feeds the graph through createMediaStreamSource, the mic analysis ring
 * (AnalyserNode `source` 1 / 2) and every `bro.mic` tap. The engine does not play it unless `ctx.micMuted = false` (then at
 * `ctx.micMonitorGain`, on `ctx.micBus`). `ctx.close()` stops capture.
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
 *   ctx.createMediaStreamSource(stream).connect(an);
 *   const buf = new Float32Array(an.fftSize);
 *   an.getFloatTimeDomainData(buf);
 *
 * @param {MediaStreamConstraints} [constraints]
 * @returns {Promise<MediaStream>}
 */
navigator.mediaDevices.getUserMedia = function(constraints) {};
