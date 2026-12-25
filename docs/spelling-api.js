/**
 * =============================================================================
 * bro.spelling - The System's Spell Checker
 * =============================================================================
 *
 * The spell checker that comes with Windows and macOS, with the dictionaries
 * the system has for its languages and the words the user added to it. Linux
 * has none to ask: `languages` is empty there, and programs read the Hunspell
 * dictionaries in /usr/share/hunspell themselves.
 *
 * A language named is matched to the nearest the system has ("en-ZA" to
 * another English); one it has nothing for finds no word wrong. Nothing is
 * learnt and nothing leaves the machine. On the page's thread only: there is
 * no `bro.spelling` in a Worker.
 *
 * @example
 *   bro.spelling.wrong(['the', 'teh', 'cat']);      // ['teh']
 *   bro.spelling.suggest('teh');                    // ['the', ...]
 *   bro.spelling.wrong(['Straße', 'Strase'], 'de'); // ['Strase'], where German is installed
 */

/** @namespace */
const bro_spelling = {
  /**
   * The languages it can check, as BCP 47 tags. Read-only.
   * @type {string[]}
   */
  languages: [],

  /**
   * The one used when none is named: the nearest to the viewer's
   * (`bro.locale.languages`), or `''` when it has none of them. Read-only.
   * @type {string}
   */
  language: 'en-US',

  /**
   * The words of a list that are not in the language.
   * @param {string[]} words - One word each, without the marks around it.
   * @param {string} [language] - A BCP 47 tag; `language` when left out.
   * @returns {string[]}
   */
  wrong(words, language) {},

  /**
   * What a word may have been meant to be, the likeliest first.
   * @param {string} word
   * @param {string} [language] - A BCP 47 tag; `language` when left out.
   * @returns {string[]}
   */
  suggest(word, language) {},
};
