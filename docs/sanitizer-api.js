/**
 * =============================================================================
 * Sanitizer - Markup from elsewhere, without what could run in it
 * =============================================================================
 *
 * `element.setHTML(html, { sanitizer })`, the same on a shadow root, and
 * `Document.parseHTML(html, { sanitizer })` parse markup, take out what the
 * sanitizer does not let through, and only then put it in place. Whatever the
 * sanitizer allows, these never let through scripts, frames, <object>, <embed>,
 * SVG's <use>, event handler attributes or javascript: links. They need no
 * TrustedHTML.
 *
 * `setHTMLUnsafe` and `Document.parseHTMLUnsafe` take a `sanitizer` too, and
 * hold to what it says alone.
 *
 * Without one, or with "default", what is kept is text markup, tables, lists,
 * links, MathML and basic SVG shapes with their own attributes, and `dir`,
 * `lang`, `title` and the presentation attributes; not `class`, `id`, `style`,
 * data-* attributes, images, form controls or comments.
 *
 * @example
 *   message.setHTML(text);
 *   message.setHTML(text, { sanitizer: { elements: ['b', 'i', { name: 'a', attributes: ['href'] }] } });
 *   const s = new Sanitizer();
 *   s.allowElement({ name: 'img', attributes: ['src', 'alt'] });
 *   s.allowAttribute('class');
 *   message.setHTML(text, { sanitizer: s });
 */

/**
 * A name alone is an HTML element's, or an attribute's of no namespace.
 * @typedef {string|{name: string, namespace?: string|null}} SanitizerName
 */

/**
 * `elements` or `removeElements`, and `attributes` or `removeAttributes`: what
 * is let through, or what is not. An entry of `elements` may have `attributes`
 * and `removeAttributes` of its own.
 * @typedef {Object} SanitizerConfig
 * @property {SanitizerName[]} [elements]
 * @property {SanitizerName[]} [removeElements]
 * @property {SanitizerName[]} [replaceWithChildrenElements]  gone, what is in them kept
 * @property {SanitizerName[]} [attributes]
 * @property {SanitizerName[]} [removeAttributes]
 * @property {boolean} [comments]
 * @property {boolean} [dataAttributes]  with `attributes`: all data-* as well
 */

/**
 * The methods answer whether they changed anything.
 */
class Sanitizer {

  /**
   * Throws a TypeError for a configuration that contradicts itself.
   * @param {"default"|SanitizerConfig} [configuration="default"]
   */
  constructor(configuration) {}

  /**
   * @returns {SanitizerConfig}
   */
  get() {}

  /**
   * @param {SanitizerName} element
   * @returns {boolean}
   */
  allowElement(element) {}

  /**
   * @param {SanitizerName} element
   * @returns {boolean}
   */
  removeElement(element) {}

  /**
   * @param {SanitizerName} element
   * @returns {boolean}
   */
  replaceElementWithChildren(element) {}

  /**
   * @param {SanitizerName} attribute
   * @returns {boolean}
   */
  allowAttribute(attribute) {}

  /**
   * @param {SanitizerName} attribute
   * @returns {boolean}
   */
  removeAttribute(attribute) {}

  /**
   * @param {boolean} allow
   * @returns {boolean}
   */
  setComments(allow) {}

  /**
   * @param {boolean} allow
   * @returns {boolean}
   */
  setDataAttributes(allow) {}

  /**
   * Takes out what setHTML would not let through anyway.
   * @returns {boolean}
   */
  removeUnsafe() {}

}
