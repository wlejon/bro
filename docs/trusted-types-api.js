/**
 * =============================================================================
 * trustedTypes - Strings That May Become Markup or Code
 * =============================================================================
 *
 * A policy turns strings into TrustedHTML, TrustedScript and TrustedScriptURL
 * values, which innerHTML and the other sinks take in place of a string.
 *
 * A page whose <head> has
 *   <meta http-equiv="Content-Security-Policy"
 *         content="require-trusted-types-for 'script'; trusted-types clean default">
 * takes nothing else there: a plain string throws a TypeError, unless the
 * policy named "default" makes a value of it. `trusted-types` lists the names
 * createPolicy may be given ('allow-duplicates' and * as on the web). These two
 * directives are all bro reads of a Content-Security-Policy, from the page's
 * markup, not from a <meta> added later.
 *
 * The sinks: innerHTML, outerHTML, insertAdjacentHTML, setHTMLUnsafe,
 * parseHTMLUnsafe, DOMParser.parseFromString, createContextualFragment, a
 * script's src and text, the src attribute of an embed and data of an object,
 * event handler attributes, and eval and Function (whose strings only a default
 * policy can let through).
 *
 * Whatever the policy refuses is also a `securitypolicyviolation` event at the
 * document, a SecurityPolicyViolationEvent whose `violatedDirective` is the
 * directive and whose `sample` is "Element innerHTML|" and the string's first 40
 * characters, or the name of the refused policy.
 *
 * @example
 *   const clean = trustedTypes.createPolicy('clean', { createHTML: (s) => sanitize(s) });
 *   el.innerHTML = clean.createHTML(comment);
 */

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * @typedef {Object} TrustedTypePolicyOptions
 * @property {Function} [createHTML] - (input, ...args) => string
 * @property {Function} [createScript] - (input, ...args) => string
 * @property {Function} [createScriptURL] - (input, ...args) => string
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * The global `trustedTypes`.
 */
class TrustedTypePolicyFactory {

  /**
   * @param {string} name - "default" for the one the sinks ask about plain strings, with (string, type, sink)
   * @param {TrustedTypePolicyOptions} [options]
   * @returns {TrustedTypePolicy}
   */
  createPolicy(name, options) {}

  /**
   * @param {any} value
   * @returns {boolean}
   */
  isHTML(value) {}

  /**
   * @param {any} value
   * @returns {boolean}
   */
  isScript(value) {}

  /**
   * @param {any} value
   * @returns {boolean}
   */
  isScriptURL(value) {}

  /** @type {TrustedHTML} */
  emptyHTML;

  /** @type {TrustedScript} */
  emptyScript;

  /** @type {TrustedTypePolicy|null} */
  defaultPolicy;

  /**
   * The type an attribute takes, "TrustedScriptURL", or null for any string.
   *
   * @param {string} tag
   * @param {string} attribute
   * @returns {string|null}
   */
  getAttributeType(tag, attribute) {}

  /**
   * @param {string} tag
   * @param {string} property
   * @returns {string|null}
   */
  getPropertyType(tag, property) {}

}

/**
 * What createPolicy made. A create method without a rule throws a TypeError.
 */
class TrustedTypePolicy {

  /** @type {string} */
  name;

  /**
   * @param {string} input
   * @param {...any} args - Handed to the rule
   * @returns {TrustedHTML}
   */
  createHTML(input, ...args) {}

  /**
   * @param {string} input
   * @param {...any} args - Handed to the rule
   * @returns {TrustedScript}
   */
  createScript(input, ...args) {}

  /**
   * @param {string} input
   * @param {...any} args - Handed to the rule
   * @returns {TrustedScriptURL}
   */
  createScriptURL(input, ...args) {}

}
