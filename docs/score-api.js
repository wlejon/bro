/**
 * =============================================================================
 * bro.score - written music
 * =============================================================================
 *
 * A piece as a musician writes it: parts, staves, voices and bars, with exact
 * lengths. It is read from and written to MusicXML, MIDI, ABC and a short text
 * form, changed and checked, performed as a player would, heard through built-in
 * instruments or the user's SoundFonts and SFZ files, and drawn as sheet music.
 *
 * Lengths and places are `Fraction`s of a whole note: 1/4 is a quarter. Bars,
 * parts and voices are counted from 0 in the API; the bar numbers in messages
 * and on the page are the printed ones. Notes are held at the pitch they sound;
 * a clarinet's or a guitar's written pitch is made when it is drawn or exported.
 *
 * bro ships no samples. The built-in instruments are synthesised. 'Bass' names
 * the singer; the others are 'Double Bass', 'Bass Guitar' and 'Synth Bass'.
 *
 * Paths follow the app's file access (docs/apps.md).
 *
 * @example
 *   const s = bro.score.parse(`
 *     @title Little Waltz
 *     @time 3/4
 *     @key G
 *     @tempo 132 Allegretto
 *     @part Violin
 *     !mp (D5:4 B4 G4) | "Am7" A4:2 C5:4 | !< [D4 B4]:4* r F#4 | !f G4:2.@fermata |]
 *     @part Piano
 *     1: B4:2.      | C5       | A4          | B4 |]
 *     2: G2:4 D3 D3 | A2 E3 E3 | D2 A2 C3    | G2:2. |]
 *   `);
 *   s.write('waltz.musicxml').write('waltz.mid');
 *   for (const f of s.checkVoices()) console.log(f.text, '-', f.why);
 *   const { samples, sampleRate } = s.render();          // offline, nothing is heard
 *   const view = s.view(document.querySelector('#page'));
 *   view.follow(s.play());                               // heard, with a cursor
 *
 * The text form
 * -------------
 * Header lines: `@title`, `@subtitle`, `@composer`, `@lyricist`, `@rights`,
 * `@time 6/8` (also `2+3/8`, `C`, `C|`), `@key F# minor`, `@tempo 3/8=60 Andante`,
 * `@swing 0.66`, and `@part Name` with `instrument=`, `clefs=treble,bass`,
 * `staves=`, `program=`, `volume=`, `pan=`, `abbreviation=`. `//` starts a comment.
 *
 * Music lines may begin with a label: `2:` is voice 2 of a part of one staff, or
 * the first voice of staff 2; `2.1:` is staff 2, voice 1. A line with the same
 * label goes on where that voice was. Every bar has to add up, but for an upbeat
 * and the last bar.
 *
 *   G4  F#4  Bb3          a note; accidentals are always written, whatever the key
 *   G4:8  G4:4.  G4:breve a value; it holds for the notes after it
 *   [C4 E4 G4]            a chord
 *   r  s  R  X            a rest, a hidden rest, a whole bar's rest, a hidden one
 *   3{C4:8 D4 E4}         a triplet; `5/4{...}` is five in the time of four
 *   g{D5:16} G{D5:8}      grace notes: crushed, or leaning
 *   ~  ( )                a tie to the next note, a slur
 *   * > ^ _ '             staccato, accent, marcato, tenuto, staccatissimo
 *   @trill @mordent @prall @turn @invertedturn @arpeggio @fermata @upbow @downbow
 *   @harmonic @pizz @arco @gliss @breath   $1 a finger   /3 a tremolo of three beams
 *   F#4!                  shows its accidental though the key has it
 *   !pp ... !ffff !sfz !fp   loudness;  !<  !>  hairpins, up to the next mark or !|
 *   "Am7"                 a chord symbol
 *   | || |] |: :| :|x3    bar lines and repeats;  |1  |2  endings;  % the bar before
 *   {key D} {time 3/4} {tempo 80} {clef bass} {words dolce} {swing 0.6}
 *   {pedal down} {pedal up} {8va} {8va end} {break} {break page}
 *   {rehearsal A} {segno} {coda} {tocoda} {fine} {dc} {ds}
 *   lyrics: Glo- ri- a _  .   under the line before; `-` goes on in the next
 *                         note, `_` holds, `.` has none; a second line is verse 2
 */

/** An exact length or place, in whole notes. Never changes; `valueOf` is the number. */
class Fraction {
  /** @param {number} n @param {number} [d=1] */
  constructor(n, d) {}
  /** In lowest terms. @readonly @type {number} */
  n;
  /** @readonly @type {number} */
  d;
  /** @param {Fraction} other @returns {Fraction} */
  add(other) {}
  /** @param {Fraction} other @returns {Fraction} */
  sub(other) {}
  /** @param {Fraction} other @returns {Fraction} */
  mul(other) {}
  /** @param {Fraction} other @returns {Fraction} */
  div(other) {}
  /** Below, at or above 0 as this is less, equal or more. @param {Fraction} other @returns {number} */
  cmp(other) {}
  /** @param {Fraction} other @returns {boolean} */
  eq(other) {}
}

/**
 * @typedef {Object} ScorePitch
 * @property {string} step - 'A' to 'G'
 * @property {number} alter - semitones up or down: 1 is sharp
 * @property {number} octave - middle C is C4
 * @property {boolean} [tie] - goes on into the next note
 * @property {boolean} [showAccidental]
 */

/**
 * One sound of a voice, or a rest when it has no notes.
 * @typedef {Object} ScoreEvent
 * @property {Array<ScorePitch>} notes - of a drum part, the pitch of the General MIDI key
 * @property {number} base - as written: 4 a quarter, 0.5 a breve
 * @property {number} dots
 * @property {Fraction} length - as it counts, tuplets and all
 * @property {({n: number, of: number, start?: boolean, stop?: boolean}|null)} tuplet
 * @property {number} staff
 * @property {boolean} [wholeBar] - a rest for the bar, however long
 * @property {boolean} [hidden]
 * @property {('acciaccatura'|'appoggiatura')} [grace] - takes no time in its bar
 * @property {Array<number>} [slurStart] - numbers that a later `slurEnd` has too
 * @property {Array<number>} [slurEnd]
 * @property {Array<string>} [articulations]
 * @property {Array<string>} [ornaments]
 * @property {number} [tremolo]
 * @property {boolean} [arpeggio]
 * @property {boolean} [fermata]
 * @property {Array<number>} [fingering]
 * @property {Array<{verse: number, text: string, hyphen?: boolean, extend?: boolean}>} [lyrics]
 */

/**
 * What a bar has for all parts.
 * @typedef {Object} ScoreBar
 * @property {number} number - as printed
 * @property {Fraction} start
 * @property {Fraction} length - less than the time says for an upbeat
 * @property {{beats: Array<number>, unit: number, symbol: string}} time
 * @property {{fifths: number, mode: string}} key
 * @property {Array<{at: Fraction, bpm: number, unit: Fraction, text: string}>} tempos
 * @property {Array<{at: Fraction, kind: string, text: string}>} marks - kinds: segno, coda, tocoda, fine, dc, ds, rehearsal
 * @property {boolean} repeatStart
 * @property {number} repeatEnd - how often it is played; 0 for no repeat
 * @property {(Array<number>|null)} ending
 * @property {(''|'double'|'final')} barline
 * @property {(''|'system'|'page')} break - a new line or page begins here
 */

/**
 * What a bar has for one part. The voices of staff `s` are 4s to 4s + 3. Marks
 * have `at`, `staff` and a kind: 'dynamic' with `value`; 'wedge' with `type`
 * ('crescendo' or 'diminuendo'); 'words' with `text`; 'pedal'; 'octave' with
 * `shift`. Those that last have `end`: {bar, at}.
 * @typedef {Object} ScorePartBar
 * @property {Array<Array<ScoreEvent>>} voices
 * @property {Array<{at: Fraction, staff: number, clef: string}>} clefs
 * @property {Array<Object>} marks
 * @property {Array<Object>} chords - as `bro.score.chord` gives, with `at`
 */

/**
 * @typedef {Object} ScorePartOptions
 * @property {string} [name] - an instrument in it is found: 'Violin II'
 * @property {string} [instrument]
 * @property {string} [abbreviation]
 * @property {number} [program] - General MIDI, from 0
 * @property {boolean} [percussion]
 * @property {Array<string>} [clefs] - one for each staff: 'treble', 'bass', 'alto', 'tenor', 'soprano', 'mezzo', 'treble8', 'treble8va', 'bass8', 'percussion'
 * @property {({steps: number, semitones: number}|null)} [transpose] - from the written to the sounding pitch
 * @property {number} [volume=1]
 * @property {number} [pan] - -1 to 1; spread over the parts when not given
 */

/** One instrument's music. It has the fields of ScorePartOptions, and: */
class Part {
  /** @param {ScorePartOptions} [options] */
  constructor(options) {}
  /** One for each bar of the score. @type {Array<ScorePartBar>} */
  bars;
  /** @readonly @type {number} */
  staves;
}

/**
 * A finding of `checkVoices` or `checkRange`.
 * @typedef {Object} ScoreFinding
 * @property {string} rule - 'parallel-fifths', 'crossing', 'range' and so on
 * @property {('error'|'warning')} severity
 * @property {number} bar
 * @property {Fraction} at
 * @property {Array<string>} voices
 * @property {string} text - what and where
 * @property {string} why
 */

/**
 * @typedef {Object} ScorePerformOptions
 * @property {number} [seed=1] - of the small unevennesses; the same seed plays the same
 * @property {number} [human=1] - how uneven; 0 is exact
 * @property {number} [phrasing=1] - how far phrases swell, beats are leaned on and the end slows
 * @property {number} [tempo=1] - times the written one
 * @property {number} [swing] - where the offbeat eighth falls in its beat, over the score's own: 0.5 is even, 0.667 a triplet
 * @property {('auto'|'marked')} [pedal='auto'] - 'auto' pedals a piano whose music has no pedal marks
 * @property {boolean} [repeats=true]
 */

/**
 * A score as timed notes. Repeats are played out, so a bar may come more than
 * once: `bars` is in the order of playing.
 * @typedef {Object} ScorePerformance
 * @property {number} duration - seconds
 * @property {Array<{time: number, duration: number, part: number, midi: number, velocity: number, quarter: number, quarters: number, bar: number, order: number, event: ScoreEvent}>} notes
 * @property {Array<{time: number, part: number, number: number, value: number}>} controls - MIDI controllers
 * @property {Array<{time: number, part: number, text: string}>} lyrics - the first verse
 * @property {Array<{quarter: number, time: number, bpm: number}>} tempos
 * @property {Array<{bar: number, order: number, quarter: number, time: number}>} bars
 * @property {number} quarters
 * @property {((quarter: number) => number)} timeAt
 */

/**
 * As ScorePerformOptions, and:
 * @typedef {Object} ScoreSoundOptions
 * @property {Object} [instruments] - for a part's name or number: a built-in instrument's name, or an instrument
 * @property {SoundFontFile} [soundfont] - for the parts not named in `instruments`
 * @property {ScorePerformance} [performance] - to play this one
 * @property {number} [gain=0.7]
 * @property {number} [reverb=0.32] - how much of each part goes into the room
 * @property {(number|{size?: number, damping?: number, level?: number})} [room=0.6] - the room's size
 */

/** A piece of music. */
class Score {
  /** @param {{title?: string, subtitle?: string, composer?: string, lyricist?: string, rights?: string, time?: string, key?: string, tempo?: number, swing?: number, parts?: Array<(string|ScorePartOptions)>, bars?: number}} [options] */
  constructor(options) {}
  /** @type {string} */
  title;
  /** @type {string} */
  subtitle;
  /** @type {string} */
  composer;
  /** @type {string} */
  lyricist;
  /** @type {string} */
  rights;
  /** @type {number} */
  swing;
  /** @type {Array<ScoreBar>} */
  bars;
  /** @type {Array<Part>} */
  parts;
  /** @readonly @type {Fraction} */
  length;
  /** @param {(string|ScorePartOptions)} options @returns {Part} */
  addPart(options) {}
  /** Bars at the end, in the time and key of the last. @param {number} [count=1] @returns {ScoreBar} the last */
  addBars(count) {}
  /** From a bar to the next change. What is in the bars stays as it is. @param {number} bar @param {string} time */
  setTime(bar, time) {}
  /** The signature only; `transpose` moves the notes. @param {number} bar @param {string} key */
  setKey(bar, key) {}
  /** @param {number} bar @param {(number|{bpm: number, unit?: string, text?: string})} tempo @param {(string|Fraction)} [at] */
  setTempo(bar, tempo, at) {}
  /** Works out the bars' starts and numbers again, after a change to a `length`. @returns {Score} */
  retime() {}
  /** Every event in turn, of one part or of all. @param {number} [part] @returns {Iterable<{part: number, bar: number, voice: number, index: number, event: ScoreEvent, at: Fraction, time: Fraction}>} */
  events(part) {}
  /** Bars that do not add up and ties that lead nowhere. @returns {Array<{part: number, bar: number, voice: number, kind: ('long'|'short'|'tie'), text: string}>} */
  check() {}
  /** @returns {Score} */
  clone() {}
  /** @param {(Object|string)} json - as JSON.stringify makes of a score @returns {Score} */
  static fromJSON(json) {}

  /** @returns {string} */
  toText() {}
  /** Text or bytes, as `bro.score.encode`. @param {string} format @param {Object} [options] @returns {(string|Uint8Array)} */
  encode(format, options) {}
  /** A file in the format of its ending. @param {string} path @param {Object} [options] @returns {Score} */
  write(path, options) {}

  /**
   * A new score, moved by an interval ('M3', '-P5', or semitones) or to a key,
   * with the spelling that fits.
   * @param {(string|number|{to: string, direction?: ('up'|'down'|'near')})} by
   * @param {{parts?: Array<(number|string)>}} [options] - only these, and then the key stays
   * @returns {Score}
   */
  transpose(by, options) {}
  /** Upside down about a pitch, or about each part's first note: within the key, or by semitones when exact. @param {string} [axis] @param {{exact?: boolean, parts?: Array<(number|string)>}} [options] @returns {Score} */
  invert(axis, options) {}
  /** Backwards. Grace notes, lyrics, clef changes and chord symbols are left out. @param {{parts?: Array<(number|string)>}} [options] @returns {Score} */
  retrograde(options) {}
  /** Every value times a factor, set again in bars of the first time and key. @param {(number|string)} [factor=2] - '1/2' for half @returns {Score} */
  augment(factor) {}

  /**
   * Keys, chords by roman numeral, and cadences. A chord is looked for on every
   * beat, or with `finer` on every half of one.
   * @param {{key?: string, finer?: boolean}} [options]
   * @returns {{key: Object, name: string, keys: Array<{bar: number, key: Object, name: string}>, chords: Array<{bar: number, at: Fraction, length: Fraction, chord: string, roman: string, key: string, bass: string, fit: number}>, cadences: Array<{bar: number, at: Fraction, kind: ('perfect'|'imperfect'|'half'|'plagal'|'deceptive')}>}}
   */
  analyse(options) {}
  /** The key the notes are in, whatever the signature says. @returns {{fifths: number, mode: string}} */
  findKey() {}
  /**
   * How the voices move against each other: parallels, crossing, spacing, leaps,
   * leading notes and sevenths; with `species` 1 to 5, counterpoint against the
   * `cantus` (a line's name; the lowest when not given). 'loose' keeps to
   * parallels by similar motion and crossing.
   * @param {{style?: ('chorale'|'loose'), key?: string, parts?: Array<(number|string)>, species?: number, cantus?: string, range?: boolean}} [options]
   * @returns {Array<ScoreFinding>}
   */
  checkVoices(options) {}
  /** Notes an instrument does not have or has at its edge, stretches, and stops that cannot be fingered. @returns {Array<ScoreFinding>} */
  checkRange() {}

  /** @param {ScorePerformOptions} [options] @returns {ScorePerformance} */
  perform(options) {}
  /**
   * The piece as samples; nothing is heard. One render holds about 690 seconds
   * at 48 kHz; longer pieces go in parts with `from` and `to`.
   * @param {ScoreSoundOptions} [options] - and `sampleRate` (48000), `from` and `to` in seconds, `tail` (2.5) seconds after the end, `normalize` to bring the peak to -1 dB
   * @returns {{samples: Float32Array, sampleRate: number, channels: number, duration: number, performance: ScorePerformance}} samples are left and right in turn
   */
  render(options) {}
  /** Plays it. @param {ScoreSoundOptions} [options] - and `from` in seconds, `loop` as for `setLoop`, `bus` @returns {Playback} */
  play(options) {}

  /** @param {ScoreEngraveOptions} [options] @returns {Engraving} */
  engrave(options) {}
  /** Shows it in an element. @param {HTMLElement} element @param {ScoreViewOptions} [options] @returns {ScoreView} */
  view(element, options) {}
}

/** A piece being played, from `Score.play`. */
class Playback {
  /** Seconds into the performance, as heard; setting it seeks. @type {number} */
  position;
  /** @readonly @type {number} */
  duration;
  /** @readonly @type {boolean} */
  playing;
  /** @readonly @type {boolean} */
  stopped;
  /** @readonly @type {ScorePerformance} */
  performance;
  /** Resolves when it has ended or is stopped. @readonly @type {Promise} */
  ended;
  /** Called when it has played to its end. @type {(Function|null)} */
  onended;
  /** @returns {Playback} */
  pause() {}
  /** @returns {Playback} */
  resume() {}
  /** @param {(number|{bar: number})} to - seconds, or a bar's first playing @returns {Playback} */
  seek(to) {}
  /** Round and round between two places, the end left out; null goes on to the end. @param {({from?: (number|{bar: number}), to?: (number|{bar: number})}|null)} loop @returns {Playback} */
  setLoop(loop) {}
  /** @param {number} gain @returns {Playback} */
  setGain(gain) {}
  /** A mixer's hand on a part, heard at once: `level` times its own volume, and `shift` (-2 to 2) added to where it stands. @param {(number|string)} part - number or name @param {number} [level=1] - 0 to 8 @param {number} [shift=0] @returns {Playback} */
  mix(part, level, shift) {}
  stop() {}
  /** The notes of the performance that sound now. @returns {Array<Object>} */
  sounding() {}
}

/**
 * @typedef {Object} ScoreEngraveOptions
 * @property {number} [width=900] - of the page, in pixels
 * @property {number} [height] - of the page; one page as long as it takes when not given
 * @property {number} [space=7] - between two staff lines
 * @property {number} [margin=40]
 * @property {Array<(number|string)>} [parts] - only these
 * @property {boolean} [concert=false] - all at sounding pitch
 * @property {boolean} [title=true]
 * @property {boolean} [partNames=true]
 * @property {boolean} [barNumbers=true] - at the start of each line
 * @property {number} [barsPerLine] - aimed at; a line that will not hold them has fewer
 * @property {boolean} [justifyLast=false] - the last line goes to the margin too
 * @property {string} [font] - a loaded SMuFL font to take the signs from, by family name
 * @property {Object} [metadata] - that font's metadata JSON, for its sizes
 */

/** A score laid out as pages, from `Score.engrave`. */
class Engraving {
  /** @readonly @type {Array<{width: number, height: number}>} */
  pages;
  /** The bars on the pages; x, y, width and height in pixels, y at the top staff line. @readonly @type {Array<{bar: number, page: number, system: number, x: number, y: number, width: number, height: number}>} */
  bars;
  /** How many lines of music. @readonly @type {number} */
  lines;
  /** What the numbers in `data-note`, `highlight` and `sounding` stand for. @readonly @type {Array<{part: number, bar: number, voice: number, index: number, at: Fraction, event: ScoreEvent}>} */
  notes;
  /** A page as SVG text. The signs of a note have its number as `data-note`, and a head which note of the event it is as `data-head`. @param {number} [page=0] @param {{color?: string, background?: string, textFont?: string}} [options] @returns {string} */
  svg(page, options) {}
  /** Draws a page on a canvas. @param {CanvasRenderingContext2D} ctx @param {number} [page=0] @param {{x?: number, y?: number, scale?: number, color?: string, textFont?: string, highlight?: Array<number>, highlightColor?: string}} [options] @returns {Engraving} */
  draw(ctx, page, options) {}
  /** Where a place is. @param {number} bar @param {number} [quarter=0] @returns {({page: number, x: number, y: number, height: number}|null)} */
  locate(bar, quarter) {}
  /** Where a performance is at a time in seconds. @param {ScorePerformance} performance @param {number} time @returns {({page: number, x: number, y: number, height: number, bar: number, order: number}|null)} */
  at(performance, time) {}
  /** The staves of every line; y is the top staff line, height the four spaces. @readonly @type {Array<{page: number, system: number, part: number, staff: number, x: number, y: number, width: number, height: number}>} */
  staves;
  /** What is under a point of a page: the place, the staff nearest, and what a note there would sound in the key. @param {number} page @param {number} x @param {number} y @returns {({bar: number, quarter: number, part: number, staff: number, pitch: ScorePitch}|null)} */
  hit(page, x, y) {}
  /** The note or rest whose sign is under a point: its number in `notes`, and which of its event's notes (-1 for a rest). @param {number} page @param {number} x @param {number} y @returns {({id: number, note: number}|null)} */
  noteAt(page, x, y) {}
  /** The numbers of the notes and rests with a sign in a box of a page. @param {number} page @param {number} x0 @param {number} y0 @param {number} x1 @param {number} y1 @returns {Array<number>} */
  notesIn(page, x0, y0, x1, y1) {}
  /** The numbers of the notes that sound at a time. @param {ScorePerformance} performance @param {number} time @returns {Array<number>} */
  sounding(performance, time) {}
}

/**
 * As ScoreEngraveOptions (the width is the element's when not given), and:
 * @typedef {Object} ScoreViewOptions
 * @property {Playback} [playback] - to follow
 * @property {boolean} [follow=true] - scrolls the line being played into view
 * @property {boolean} [seek=true] - a click plays from there
 * @property {((place: {bar: number, quarter: number}) => void)} [onclick]
 * @property {string} [color='#000']
 * @property {string} [background='#fff']
 * @property {string} [noteColor] - of the notes that sound
 * @property {string} [cursorColor]
 */

/** Sheet music in an element, from `Score.view`. */
class ScoreView {
  /** @readonly @type {Engraving} */
  engraving;
  /** Moves a cursor with a playback until it stops or another is followed. @param {Playback} playback @returns {ScoreView} */
  follow(playback) {}
  /** The cursor at a time of a performance; null puts it away. @param {(ScorePerformance|null)} performance @param {number} [time] */
  show(performance, time) {}
  /** Empties the element. */
  remove() {}
}

// ---- reading and writing -------------------------------------------------------

/**
 * A score from text or bytes, whose format is seen from the content: 'musicxml',
 * 'mxl', 'midi', 'abc', 'text' or 'json'. Of ABC with several tunes `tune` says
 * which. MIDI has no spelling, voices or bars of its own: they are worked out,
 * with `title`, `time` and `key` over what the file says, `finest` the shortest
 * value written, and `triplets` false for none.
 * @param {(string|Uint8Array|ArrayBuffer|Object)} source
 * @param {{format?: string, tune?: number, title?: string, time?: string, key?: string, finest?: number, triplets?: boolean}} [options]
 * @returns {Score}
 */
bro.score.parse = function(source, options) {};

/** The same from a file. @param {string} path @param {Object} [options] - as for `parse` @returns {Score} */
bro.score.read = function(path, options) {};

/** A score as text ('musicxml', 'abc', 'text', 'json') or bytes ('mxl', 'midi'). With `performed` a MIDI file has the timing of `perform`. @param {Score} score @param {string} format @param {{performed?: boolean, ppq?: number}} [options] @returns {(string|Uint8Array)} */
bro.score.encode = function(score, format, options) {};

/** Writes a file in the format of its ending: .musicxml, .xml, .mxl, .mid, .abc, .json, or the text form. @param {Score} score @param {string} path @param {Object} [options] - as for `encode`, and `format` */
bro.score.write = function(score, path, options) {};

/** An empty score. @param {Object} [options] - as for `Score` @returns {Score} */
bro.score.create = function(options) {};

/** An event for a voice. @param {Array<(string|number|ScorePitch)>} notes - none for a rest @param {number} base - 4 for a quarter @param {number} [dots=0] @param {Object} [more] - other fields of ScoreEvent @returns {ScoreEvent} */
bro.score.event = function(notes, base, dots, more) {};

/** @param {(string|number|Fraction)} value - '3/8', a number, or with `d` the upper part @param {number} [d] @returns {Fraction} */
bro.score.fraction = function(value, d) {};

/** A stretch of a bar cut into values that show its beats. @param {(string|Fraction)} at - where in the bar it begins @param {(string|Fraction)} length @param {(string|Object)} time - '3/4', or a bar's `time` @returns {Array<{at: Fraction, length: Fraction, base: number, dots: number}>} */
bro.score.values = function(at, length, time) {};

/** The same as events, tied to each other where it takes several. @param {Array<(string|ScorePitch)>} notes @param {(string|Fraction)} at @param {(string|Fraction)} length @param {(string|Object)} time @param {Object} [more] - other fields of ScoreEvent, for the first @returns {Array<ScoreEvent>} */
bro.score.events = function(notes, at, length, time, more) {};

/** The names of the clefs. @type {Array<string>} */
bro.score.clefs;

/** A sign of sheet music as an SVG path about its origin, y down, for an icon; named as in SMuFL ('noteheadBlack', 'restQuarter'). @param {string} name @param {number} [size=10] - of a staff space @returns {{path: string, box: Array<number>}} the box is left, top, right, bottom */
bro.score.glyph = function(name, size) {};

// ---- pitches, keys and chords ----------------------------------------------------

/** @param {string} text - 'F#4' @returns {ScorePitch} */
bro.score.pitch = function(text) {};
/** @param {ScorePitch} pitch @returns {number} */
bro.score.midiOf = function(pitch) {};
/** @param {ScorePitch} pitch @returns {string} */
bro.score.pitchName = function(pitch) {};
/** A MIDI key as a signature of so many sharps (or, below 0, flats) would spell it. @param {number} midi @param {number} [fifths=0] @returns {ScorePitch} */
bro.score.spell = function(midi, fifths) {};
/** @param {(string|number)} text - 'M3', '-P5', or semitones @returns {{steps: number, semitones: number}} */
bro.score.interval = function(text) {};
/** @param {ScorePitch} from @param {ScorePitch} to @returns {string} */
bro.score.intervalName = function(from, to) {};
/** A pitch moved by an interval. @param {(string|ScorePitch)} pitch @param {(string|number)} by @returns {ScorePitch} */
bro.score.shift = function(pitch, by) {};
/** @param {string} text - 'F# minor', 'Bbm', 'G dorian' @returns {{fifths: number, mode: string}} */
bro.score.key = function(text) {};
/** @param {{fifths: number, mode: string}} key @returns {string} */
bro.score.keyName = function(key) {};
/** What a key's signature does to a step: 1, 0 or -1. @param {(string|Object)} key @param {string} step - 'A' to 'G' @returns {number} */
bro.score.keyAlter = function(key, step) {};
/** A chord symbol taken apart; `tones` are [degree, semitones above the root]. @param {string} text - 'F#m7b5/A' @returns {{root: Object, kind: string, bass: (Object|null), text: string, tones: Array<Array<number>>}} */
bro.score.chord = function(text) {};
/** A chord's notes from the root up, spelled, without octaves. @param {(string|Object)} chord @returns {Array<{step: string, alter: number, degree: number}>} */
bro.score.chordNotes = function(chord) {};
/** A chord in a key: 'V65'. @param {(string|Object)} chord @param {string} key @returns {string} */
bro.score.roman = function(chord, key) {};
/** @param {string} text - 'V7/V', 'ii6', 'bVI' @param {string} key @returns {Object} as `chord` */
bro.score.chordOfRoman = function(text, key) {};

/**
 * Chords set for voices that move little and avoid the faults `checkVoices`
 * finds, with the chord symbols over them.
 * @param {(string|Array<string>)} chords - 'C Am F G7', or roman numerals in `key`
 * @param {{key?: string, voices?: Array<string>, length?: string, time?: string, melody?: Array<(string|null)>, tempo?: number, title?: string, raw?: boolean}} [options] - soprano, alto, tenor and bass, each chord '1/2' long; `melody` fixes the top note of each; `raw` gives an array of pitches for each chord instead
 * @returns {(Score|Array<Array<ScorePitch>>)}
 */
bro.score.voiceProgression = function(chords, options) {};

// ---- sound ---------------------------------------------------------------------------

/** Puts a performance on a sequence of `AudioContext.createSequence`, whose tempo becomes 60: a beat is a second. @param {(Score|ScorePerformance)} score @param {Object} sequence @param {Object} [options] - as for `perform`, and `part` for one alone @returns {ScorePerformance} */
bro.score.toSequence = function(score, sequence, options) {};

/** A SoundFont opened by `bro.score.soundFont`. */
class SoundFontFile {
  /** @readonly @type {string} */
  name;
  /** @readonly @type {Array<{name: string, bank: number, program: number}>} */
  presets;
  /** One of its instruments, by name, by program, or by bank and program; drums are in bank 128. @param {(string|number|{bank: number, program: number})} which @returns {Object} */
  instrument(which) {}
}

/** Opens a .sf2 file, or an .sf3 whose samples are Ogg Vorbis. @param {(string|Uint8Array|ArrayBuffer)} source @returns {SoundFontFile} */
bro.score.soundFont = function(source) {};

/** An SFZ instrument from a path, or from text with `read` for its samples' bytes or their `folder`. Its `leftOut` says which regions were not taken. @param {string} source @param {{folder?: string, read?: ((name: string) => Uint8Array), name?: string}} [options] @returns {Object} an instrument */
bro.score.sfz = function(source, options) {};

/** An instrument of samples the program has. A zone's `loop` is 'none', 'forever', 'held' or 'oneshot', its `amp` an envelope {delay, attack, hold, decay, sustain, release}. @param {string} name @param {Array<{samples: Float32Array, sampleRate: number, channels?: number, key?: number, lowKey?: number, highKey?: number, lowVelocity?: number, highVelocity?: number, loop?: string, loopStart?: number, loopEnd?: number, gain?: number, pan?: number, amp?: Object}>} zones @returns {Object} an instrument */
bro.score.sampled = function(name, zones) {};

/**
 * A built-in instrument by name or General MIDI program, or one of the
 * program's own from a synthesis graph (docs/audio-synth-graph-api.js): `freq`
 * names the parameter or parameters that are the pitch in Hz, `params` gives any
 * for a note. Keys are brought to one loudness over `range`.
 * @param {(string|number|{name?: string, graph: Object, freq?: (string|Array<string>), params?: ((midi: number, loudness: number, seconds: number) => Object), range?: Array<number>, gain?: number})} what
 * @returns {Object} an instrument, for `ScoreSoundOptions.instruments`
 */
bro.score.instrument = function(what) {};

/** The names of the built-in instruments. @type {Array<string>} */
bro.score.instruments;

/** What is known of an instrument: its clefs, range and easy range in MIDI keys, transposition and program; null when there is none. @param {string} name @returns {(Object|null)} */
bro.score.instrumentInfo = function(name) {};
