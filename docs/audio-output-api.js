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
   * gain (dB), and momentary loudness (LUFS). `active` is false before the app
   * has made any sound.
   * @returns {{active: boolean, in: {peak: number[], rms: number[]}, out: {peak: number[], rms: number[]},
   *            groups: {music: number, effects: number, voice: number, ambience: number, interface: number},
   *            groupsRouted: boolean, night: number, limiter: number, leveller: number, loudness: number}}
   */
  meters() {},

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
   * Route the groups through their own sums even at their defaults, so
   * `meters().groups` reads them (the Audio panel does this while its Volume
   * tab shows). Costs a few buffer adds per block while on.
   * @param {boolean} on
   */
  watchGroups(on) {},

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
