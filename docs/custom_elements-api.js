/**
 * =============================================================================
 * customElements & HTMLElement - Web Components Custom Elements Registry
 * =============================================================================
 *
 * Implements the W3C Custom Elements specification: custom element registration,
 * constructor invocation, lifecycle callbacks (connectedCallback,
 * disconnectedCallback, attributeChangedCallback), and DOM subtree upgrading.
 *
 * @example
 *   // Define and register a custom element
 *   class MyCounter extends HTMLElement {
 *     count: number = 0;
 *     static get observedAttributes() { return ["count"]; }
 *     constructor() {
 *       super();
 *       this.count = 0;
 *     }
 *     connectedCallback() {
 *       console.log("Connected to DOM");
 *     }
 *     disconnectedCallback() {
 *       console.log("Disconnected from DOM");
 *     }
 *     attributeChangedCallback(name, oldValue, newValue) {
 *       console.log("Attribute " + name + " changed from " + oldValue + " to " + newValue);
 *     }
 *   }
 *   customElements.define("my-counter", MyCounter);
 *
 * @example
 *   // Instantiate custom element via document.createElement
 *   const el = document.createElement("my-counter");
 *   document.body.appendChild(el);
 *
 * `parent.moveBefore(node, childOrNull)` moves a node within its tree keeping
 * its focus and an open popover or dialog. A custom element so moved gets
 * `connectedMoveCallback()`; one without it is disconnected and connected.
 *
 * Shadow roots (`attachShadow`) are EventTargets on the composed path: a
 * listener on the root hears events from inside its tree (currentTarget is
 * the root; a non-composed event stops there, a composed one continues to
 * the host retargeted), and `shadowRoot.dispatchEvent` targets the root. A
 * <slot> whose assigned nodes change (children added or removed, a child's
 * `slot` or the slot's `name` changed) gets a bubbling `slotchange` at the
 * next microtask checkpoint.
 *
 * `attachShadow({ mode, delegatesFocus, clonable, serializable })`: the three
 * flags read back from the root; cloneNode copies a clonable root with its
 * host, and `delegatesFocus` is recorded only (focus does not move by it).
 *
 * Declarative shadow roots: in a page's own markup, `setHTMLUnsafe(html)` (on
 * an element or a shadow root) and `Document.parseHTMLUnsafe(html)`, a
 * `<template shadowrootmode="open|closed">` becomes its parent's shadow root,
 * with `shadowrootdelegatesfocus`, `shadowrootclonable` and
 * `shadowrootserializable` for the flags. innerHTML and DOMParser leave it a
 * template. The first attachShadow of the same mode on such a host answers
 * that root, emptied.
 *
 * `getHTML({ serializableShadowRoots, shadowRoots })`, on an element or a
 * shadow root, is innerHTML with those shadow roots written as such templates:
 * every serializable one when the first is true, and each root in the array.
 *
 * @example
 *   el.setHTMLUnsafe('<my-card><template shadowrootmode="open" shadowrootserializable><slot></slot></template>Hi</my-card>');
 *   el.firstChild.shadowRoot.querySelector('slot');
 *   el.getHTML({ serializableShadowRoots: true });
 *
 * `new CustomElementRegistry()` is a scoped registry: its definitions hold only
 * where it is used, and the same name may mean another class elsewhere. Say
 * where with `customElementRegistry` in the options of createElement,
 * createElementNS, attachShadow and importNode, or with
 * `registry.initialize(root)`, which gives it to everything in `root` that has
 * no registry. Markup set within an element or shadow root gets the registry
 * of what it is put in; `customelementregistry` on an element and
 * `shadowrootcustomelementregistry` on a declarative root's template ask for
 * none, until initialize. A scoped registry takes no `extends`.
 * `customElementRegistry` on an element, a shadow root and a document reads it
 * back, null for none (in a <template>, or a document without a window).
 *
 * @example
 *   const registry = new CustomElementRegistry();
 *   registry.define("x-row", class extends HTMLElement {});
 *   const root = el.attachShadow({ mode: "open", customElementRegistry: registry });
 *   root.innerHTML = "<x-row></x-row>";   // this registry's x-row
 *
 * A class with `static formAssociated = true` is a form control: it is in its
 * form's `elements`, its FormData, its validity and its reset, a <label> can
 * name it, and `attachInternals()` answers the ElementInternals it speaks
 * through. The form calls it back: formAssociatedCallback(form),
 * formDisabledCallback(disabled) and formResetCallback(), wherever the change
 * came from: another form taking the id its `form` attribute names, say.
 * `focus()` needs a tabindex on it, and does nothing while it is disabled.
 * `el.matches(':state(x)')` and the same in a stylesheet match a state in
 * `internals.states`.
 *
 * @example
 *   customElements.define("x-rating", class extends HTMLElement {
 *     static formAssociated = true;
 *     #internals = this.attachInternals();
 *     set value(n) {
 *       this.#internals.setFormValue(String(n));
 *       this.#internals.setValidity(n ? {} : { valueMissing: true }, "Pick a rating");
 *       if (n === 5) this.#internals.states.add("full"); else this.#internals.states.delete("full");
 *     }
 *     formResetCallback() { this.value = 0; }
 *   });
 *
 * @example
 *   const root = el.attachShadow({ mode: "open" });
 *   root.innerHTML = "<slot></slot>";
 *   root.addEventListener("slotchange", (e) => console.log(e.target.assignedElements()));
 */

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * Options for custom element definition (e.g. customized built-in element extension).
 * @typedef {Object} CustomElementOptions
 * @property {string} [extends] -  Tag name of built-in element being extended.
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * Custom element registry for registering and querying custom element definitions.
 */
class CustomElementRegistry {

  /** Creates a scoped registry; the window's own is `customElements`. */
  constructor() {}

  /**
   * Register a new custom element definition.
   *
   * @param {string} name - Custom element tag name (must contain a hyphen)
   * @param {Function} constructor - Class constructor extending HTMLElement
   * @param {CustomElementOptions} [options] - Not for a scoped registry
   */
  define(name, constructor, options) {}

  /**
   * The name a class is defined by here, or null.
   *
   * @param {Function} constructor
   * @returns {string|null}
   */
  getName(constructor) {}

  /**
   * Use this registry for everything in `root` (its nested shadow trees apart)
   * that has none, and upgrade it. The window's own is for its document's
   * nodes alone, else a NotSupportedError.
   *
   * @param {Document|DocumentFragment|Element} root
   */
  initialize(root) {}

  /**
   * Retrieve constructor for a registered custom element.
   *
   * @param {string} name - Custom element tag name
   * @returns {Function|undefined} Constructor function or undefined
   */
  get(name) {}

  /**
   * Return a promise that resolves with the constructor when the named custom element is defined.
   *
   * @param {string} name - Custom element tag name
   * @returns {Promise<Function>}
   */
  whenDefined(name) {}

  /**
   * Upgrade all custom elements within a DOM subtree.
   *
   * @param {Node} root - Root node of the subtree to upgrade
   */
  upgrade(root) {}

}

/**
 * Base class for all HTML elements, extended by custom web components.
 */
class HTMLElement {

  /**
   * Creates a new HTMLElement instance.
   */
  constructor() {}

  /**
   * A custom element's internals, once: a second call, or one on an element
   * that is not a custom one, throws a NotSupportedError.
   *
   * @returns {ElementInternals}
   */
  attachInternals() {}

}

/**
 * What a custom element says of itself without attributes. The form members
 * throw a NotSupportedError where its class is not formAssociated. It also has
 * `role` and the aria* properties (ariaLabel, ariaChecked, ...), which the
 * accessibility tree reads where the element has no attribute of its own.
 */
class ElementInternals {

  /** @type {ShadowRoot|null} */
  shadowRoot;

  /** @type {HTMLFormElement|null} */
  form;

  /** @type {NodeList} */
  labels;

  /** @type {boolean} */
  willValidate;

  /** @type {ValidityState} */
  validity;

  /** @type {string} */
  validationMessage;

  /**
   * Its custom states, a set of strings.
   * @type {CustomStateSet}
   */
  states;

  /**
   * What the form submits: a string or File under the element's name, a
   * FormData's own entries, or null for nothing.
   *
   * @param {string|File|FormData|null} value
   * @param {string|File|FormData|null} [state] - Accepted, and not kept
   */
  setFormValue(value, state) {}

  /**
   * @param {Object} [flags] - ValidityState's names; {} is valid
   * @param {string} [message] - Needed when a flag is true
   * @param {HTMLElement} [anchor] - The part of it that is at fault
   */
  setValidity(flags, message, anchor) {}

  /** @returns {boolean} False after firing `invalid` */
  checkValidity() {}

  /** @returns {boolean} */
  reportValidity() {}

}

