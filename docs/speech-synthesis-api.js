/**
 * =============================================================================
 * speechSynthesis - Text Spoken by the System's Voices
 * =============================================================================
 *
 * The web's speech synthesis over the voices the operating system has: SAPI and
 * the OneCore voices on Windows, AVSpeechSynthesizer on macOS, and
 * speech-dispatcher on Linux where it is installed.
 *
 * On Windows and macOS the voice is mixed with the app's other sound, in the
 * "voice" group (its level is bro.audio's to set), and `boundary` events follow
 * what is playing. speech-dispatcher plays its voice itself. With no audio
 * device, as headless, an utterance runs through all its events unheard.
 *
 * getVoices() is empty until the system has listed its voices;
 * `voiceschanged` says when it has. A system with none gives each utterance an
 * `error` event.
 *
 * @example
 *   const u = new SpeechSynthesisUtterance('The door is open.');
 *   u.onboundary = (e) => highlight(e.charIndex, e.charLength);
 *   speechSynthesis.speak(u);
 *
 * @example
 *   speechSynthesis.onvoiceschanged = () => {
 *     u.voice = speechSynthesis.getVoices().find((v) => v.lang === 'en-GB');
 *   };
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * The global `speechSynthesis`: a queue of utterances. Fires `voiceschanged`.
 */
class SpeechSynthesis {

  /**
   * Utterances wait behind the one being said.
   *
   * @type {boolean}
   */
  pending;

  /** @type {boolean} */
  speaking;

  /** @type {boolean} */
  paused;

  /**
   * Add to the queue.
   *
   * @param {SpeechSynthesisUtterance} utterance
   */
  speak(utterance) {}

  /**
   * Empty the queue. Each utterance gets an `error` event: 'interrupted' for the one being said, 'canceled' for the others.
   */
  cancel() {}

  /**
   * Hold the voice where it is, and the queue.
   */
  pause() {}

  /**
   * Go on from there.
   */
  resume() {}

  /**
   * @returns {SpeechSynthesisVoice[]}
   */
  getVoices() {}

}

/**
 * What to say and how. Fires `start`, `boundary`, `pause`, `resume`, `end` and
 * `error`.
 */
class SpeechSynthesisUtterance {

  /**
   * @param {string} [text]
   */
  constructor(text) {}

  /** @type {string} */
  text;

  /**
   * The language to pick a voice for; the voice's, else the page's, unless set.
   *
   * @type {string}
   */
  lang;

  /** @type {SpeechSynthesisVoice|null} */
  voice;

  /**
   * 0 to 1.
   *
   * @type {number}
   */
  volume;

  /**
   * 0.1 to 10, 1 being the voice's own.
   *
   * @type {number}
   */
  rate;

  /**
   * 0 to 2, 1 being the voice's own.
   *
   * @type {number}
   */
  pitch;

}

/**
 * A voice of the system's.
 */
class SpeechSynthesisVoice {

  /** @type {string} */
  voiceURI;

  /** @type {string} */
  name;

  /** @type {string} */
  lang;

  /** @type {boolean} */
  localService;

  /** @type {boolean} */
  default;

}

/**
 * An utterance's event. An `error` event is a SpeechSynthesisErrorEvent, with
 * `error` one of 'canceled', 'interrupted', 'voice-unavailable' and
 * 'synthesis-failed'.
 */
class SpeechSynthesisEvent {

  /** @type {SpeechSynthesisUtterance} */
  utterance;

  /**
   * Where in the text, in UTF-16 units.
   *
   * @type {number}
   */
  charIndex;

  /** @type {number} */
  charLength;

  /**
   * Seconds since the utterance began.
   *
   * @type {number}
   */
  elapsedTime;

  /**
   * For `boundary`: 'word' or 'sentence'.
   *
   * @type {string}
   */
  name;

}
