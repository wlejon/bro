/**
 * @fileoverview bro.audio.output - The listener's audio output as an app sees
 * it: which parts of the listener's settings apply here, and readings of
 * broaudio's output stage (meters, spectra, curve responses, the output's
 * delay). The settings themselves are `audio.*` keys in `bro.settings`
 * (settings.md "Audio output"); the engine's Audio panel edits them.
 *
 * The output stage runs after the app's own master bus: group volumes and
 * equalizers, headphone correction, the tone equalizer, hearing compensation,
 * stereo (balance, width, mono, swap), crossfeed, the leveller, night mode,
 * output gain and the limiter. None of it adds delay except the lookahead
 * limiter when the listener picks it.
 *
 * @example
 * // A rhythm game hears its mix exactly (correction and hearing still apply):
 * bro.audio.output.allow('exact');
 * // or, in bro.json: { "audioOutput": "exact" }
 *
 * @example
 * // Tag sounds so the listener's group volumes reach them:
 * ctx.setPlaybackGroup(musicPlayback, 'music');
 * ctx.setBusGroup(dialogueBus, 'voice');
 */

/**
 * A parametric curve: what `audio.eq.*`, `audio.correction.*` and
 * `audio.<group>.eq.*` hold, and what `parseCorrection` returns.
 * @typedef {{on?: boolean, preamp?: number, bands: Array<{type?: 'bell'|'lowshelf'|'highshelf'|'lowcut'|'highcut'|'notch'|'bandpass',
 *            freq?: number, gain?: number, q?: number, slope?: number,
 *            channel?: 'both'|'left'|'right'|'mid'|'side', on?: boolean}>}} AudioCurve
 */

/**
 * Which parts of the listener's settings apply in this app.
 * @typedef {{groups: boolean, eq: boolean, correction: boolean, hearing: boolean,
 *            spatial: boolean, dynamics: boolean}} AudioOutputPolicy
 */

const bro_audio_output = {
  /** The sound groups, in order. @type {string[]} */
  groups: ['music', 'effects', 'voice', 'ambience', 'interface'],

  /** The parts a policy names, in order. @type {string[]} */
  parts: ['groups', 'eq', 'correction', 'hearing', 'spatial', 'dynamics'],

  /**
   * The audiogram frequencies of hearing compensation, in Hz: one value per
   * ear at each in `audio.hearing.left` / `.right`.
   * @type {number[]}
   */
  hearingHz: [125, 250, 500, 1000, 2000, 3000, 4000, 6000, 8000],

  /**
   * What applies in this app now (bro.json `audioOutput`, then `allow`).
   * @returns {AudioOutputPolicy}
   */
  policy() {},

  /**
   * Change what applies in this app. An object sets the parts it names and
   * keeps the rest; `true` allows all; `false` or `'exact'` keeps only
   * `correction` and `hearing`; `'none'` allows nothing. A part turned off acts
   * as if the listener had it off; their setting is kept for other apps.
   * Throws TypeError on an unknown part.
   * @param {Partial<AudioOutputPolicy>|boolean|'exact'|'none'|'all'} parts
   * @returns {AudioOutputPolicy} The policy now.
   */
  allow(parts) {},

  /**
   * The output stage's levels over the last ~50 ms: peaks and RMS (linear) of
   * what enters it (`in`) and what leaves it (`out`), each group's peak
   * (while the groups are routed: something set on one, or `watchGroups`),
   * the night mode's and limiter's reduction (dB, 0 or below), the leveller's
   * gain (dB), and momentary loudness (LUFS) out and in. `nightMode` is what
   * night mode judges: the moment's level and the mix's running level it
   * compares against (dBFS, -120 while it is off), and its gain now (dB, up
   * positive). `hearingMix` is the share of the hearing lift applied now (1,
   * or less while `audio.hearing.compress` spares a loud moment). `active` is
   * false before the app has made any sound.
   * @returns {{active: boolean, in: {peak: number[], rms: number[]}, out: {peak: number[], rms: number[]},
   *            groups: {music: number, effects: number, voice: number, ambience: number, interface: number},
   *            groupsRouted: boolean, night: number, limiter: number, leveller: number, loudness: number,
   *            loudnessIn: number, nightMode: {level: number, reference: number, gain: number}, hearingMix: number}}
   */
  meters() {},

  /**
   * Night mode's law with the settings as they stand: its gain in dB (down
   * negative, up positive) for a moment at each level from `fromDb` to `toDb`,
   * when the mix's running level is `referenceDb`. Attack and release smooth
   * it in time; this is where it heads.
   * @param {number} [referenceDb=-30]
   * @param {number} [fromDb=-80]
   * @param {number} [toDb=0]
   * @param {number} [points=81]
   * @returns {{levels: number[], gains: number[]}|null}
   */
  nightCurve(referenceDb, fromDb, toDb, points) {},

  /**
   * Play a hearing test's tone: a sine at `freq` Hz, peaking at `level` dBFS,
   * in one ear or both, pulsed 200 ms on and off unless `pulsed` is false.
   * The app's sound goes silent while it plays. Only the correction curve
   * shapes it (the headphones as measured); the tone, hearing and stereo
   * settings do not. `testTone(null)` stops it and the sound returns.
   * Throws TypeError without an audio device.
   * @param {{freq?: number, level?: number, ear?: 'left'|'right'|'both', pulsed?: boolean}|null} tone
   */
  testTone(tone) {},

  /**
   * The spectrum of the last ~85 ms, before (`'in'`) or after (`'out'`) the
   * stage: dB per log-spaced band from `minHz` to `maxHz` (each the loudest bin
   * in it; a full-scale sine reads 0). Null before the app has made any sound.
   * @param {'in'|'out'} [where='out']
   * @param {number} [bins=96]
   * @param {number} [minHz=20]
   * @param {number} [maxHz=20000]
   * @returns {number[]|null}
   */
  spectrum(where, bins, minHz, maxHz) {},

  /**
   * A curve's response in dB at `bins` log-spaced frequencies, per ear. `curve`
   * names one of the listener's (`'eq'`, `'correction'`, `'hearing'`, or a
   * group's name), as set, whatever this app allows; or is a curve object
   * (a curve with no `on` counts as on). Throws TypeError otherwise.
   * @param {'eq'|'correction'|'hearing'|string|AudioCurve} curve
   * @param {number} [bins=128]
   * @param {number} [minHz=20]
   * @param {number} [maxHz=20000]
   * @returns {{freqs: number[], left: number[], right: number[]}}
   */
  response(curve, bins, minHz, maxHz) {},

  /**
   * The output's delay: the device's reported latency, the lookahead
   * limiter's (0 with the instant limiter), and their sum, in ms.
   * @returns {{deviceMs: number, lookaheadMs: number, totalMs: number, sampleRate: number}}
   */
  latency() {},

  /**
   * How the device is being kept fed; null before anything has sounded.
   * `gaps` counts the times it ran dry, each one a click, and many in a row
   * a buzz: a longer period (AudioContext's `latencyHint`) or a lighter graph
   * is the cure. `slowestMs` is the longest a period's sound has taken to make.
   * @returns {{device: string, sampleRate: number, periodMs: number, calls: number, gaps: number, slowestMs: number}|null}
   */
  stream() {},

  /**
   * Route the groups through their own sums even at their defaults, so
   * `meters().groups` reads them (the Audio panel does this while its Volume
   * tab shows). Costs a few buffer adds per block while on.
   * @param {boolean} on
   */
  watchGroups(on) {},

  /**
   * Hear one sound group alone, or every group again with null: the others
   * play muted until then. It is never saved (the Audio panel clears it when
   * it closes). Throws TypeError on an unknown group.
   * @param {string|null} group
   */
  solo(group) {},

  /**
   * The group heard alone, or null.
   * @returns {string|null}
   */
  soloed() {},

  /**
   * Read a parametric EQ in Equalizer APO's text form, which AutoEq publishes
   * per headphone ("Preamp: -6.2 dB", "Filter 1: ON PK Fc 105 Hz Gain -2.1 dB
   * Q 0.70", ...): PK, LS/LSC, HS/HSC, LP, HP, NO and BP filters, Q or "BW Oct".
   * Throws TypeError, naming the line, when nothing reads.
   * @param {string} text
   * @returns {AudioCurve}
   */
  parseCorrection(text) {},
};

/** @namespace bro */
bro.audio.output = bro_audio_output;
