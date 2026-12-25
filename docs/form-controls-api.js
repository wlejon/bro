/**
 * =============================================================================
 * Form Controls - Date and Time Inputs, Pickers, Folders, Labels
 * =============================================================================
 *
 * `<input type=date|month|week|time|datetime-local>` hold the web's strings
 * ("2026-12-24", "2026-12", "2026-W52", "13:05", "2026-12-24T13:05"). The glyph
 * at the field's right edge opens a calendar or clock in the viewer's language,
 * first weekday and 12 or 24 hour clock. `min`, `max` and `step` (in days,
 * months, weeks, or seconds) decide what it offers and what is valid, as they
 * do for `stepUp`, `stepDown` and validity. In the picker the arrows, Page Up
 * and Page Down move, Tab goes to the hours and minutes, and Enter picks. A
 * pick fires `input` at each change and one `change` as the picker closes.
 *
 * `showPicker()` opens it from script, and also a colour input's colours, a
 * <select>'s list and a file input's dialog. It needs no user gesture here.
 *
 * `<input type=file webkitdirectory>` asks for a folder (several, with
 * `multiple`) and `files` is then every file under it, each with its
 * `webkitRelativePath` ("photos/2026/a.jpg"). Headless, `setPickedFiles([dir])`
 * answers it.
 *
 * `inputMode` and `enterKeyHint` reflect their attributes, for on-screen
 * keyboards; bro has none of its own to change.
 *
 * A submitted form loads its `action` in its `target` (this page, an <iframe>
 * by name, a new window) unless a listener of `submit` calls
 * `preventDefault()`, so an app that handles a form itself must call it.
 * With method=get the entries are the new page's `location.search`; the pages
 * of an app have no server behind them, so with method=post the page loads and
 * the body goes nowhere, and a POST to an http(s) address is refused with a
 * warning: listen for `submit` and `fetch` instead. method=dialog closes the
 * <dialog> the form is in. The encoding is always UTF-8.
 *
 * @example
 *   const due = document.querySelector('input[type=date]');
 *   due.min = '2026-12-24';
 *   due.addEventListener('change', () => plan(due.valueAsDate));
 *   button.onclick = () => due.showPicker();
 *
 * @example
 *   const input = document.createElement('input');
 *   input.type = 'file';
 *   input.webkitdirectory = true;
 *   input.onchange = () => { for (const f of input.files) console.log(f.webkitRelativePath); };
 *   input.click();
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * An <input>'s members beyond the text field's.
 */
class HTMLInputElement {

  /**
   * The value as a number: milliseconds since 1970 (UTC) for the dates and
   * times, months since 1970 for a month. NaN for an empty or other field.
   * @type {number}
   */
  valueAsNumber;

  /**
   * The value as a Date (UTC); null for an empty field, a datetime-local and
   * the types without dates.
   * @type {Date|null}
   */
  valueAsDate;

  /** @param {number} [n=1] */
  stepUp(n) {}

  /** @param {number} [n=1] */
  stepDown(n) {}

  /** Throws an InvalidStateError when the control is disabled or readonly. */
  showPicker() {}

  /** @type {boolean} */
  webkitdirectory;

  /**
   * On a colour input: the value keeps its opacity and the picker offers it.
   * `value` takes any CSS colour and reads "#rrggbb"; with `alpha`,
   * "color(srgb r g b / a)"; with colorSpace "display-p3",
   * "color(display-p3 r g b / a)".
   * @type {boolean}
   */
  alpha;

  /** @type {'limited-srgb'|'display-p3'} */
  colorSpace;

  /**
   * Of an `<input type=image>`, in CSS px: the size it is drawn at, or, when it
   * is not rendered, what the attribute says, else its picture's own. 0 for the
   * other types. The picture is its `src`, loaded as an <img>'s is, with a
   * `load` or an `error` event on the input; without one it shows its `alt`.
   * Writing it writes the attribute.
   * @type {number}
   */
  width;

  /** See `width`. @type {number} */
  height;

  /**
   * The <label>s of the control; null for a hidden input. <button>, <select>,
   * <textarea>, <meter>, <output> and <progress> have it too.
   * @type {NodeList|null}
   */
  labels;

  /**
   * The selection's ends in UTF-16 units, null for a type without a text
   * selection (number, date, ...), where setting one throws an
   * InvalidStateError. <textarea> has all of these too. A change script makes
   * fires `select` in a task after it.
   * @type {number|null}
   */
  selectionStart;

  /** @type {number|null} */
  selectionEnd;

  /** @type {'forward'|'backward'|'none'|null} */
  selectionDirection;

  /** Select all of the text. */
  select() {}

  /**
   * @param {number} start
   * @param {number} end
   * @param {'forward'|'backward'|'none'} [direction='none']
   */
  setSelectionRange(start, end, direction) {}

  /**
   * Replace the text from `start` to `end`, or what is selected. One step for
   * undo; no `input` event.
   * @param {string} replacement
   * @param {number} [start]
   * @param {number} [end]
   * @param {'select'|'start'|'end'|'preserve'} [mode='preserve']
   */
  setRangeText(replacement, start, end, mode) {}

  /**
   * What is wrong with the value; always current. Every control, <fieldset>,
   * <output> and <object> has it, with `willValidate`, `validationMessage`,
   * `checkValidity()`, `reportValidity()` and `setCustomValidity(message)`.
   * bro shows no message of its own.
   * @readonly
   * @type {ValidityState}
   */
  validity;

}

/**
 * A <form>. Its controls are also its properties, by index and by name.
 */
class HTMLFormElement {

  /**
   * The form's controls, but for image buttons. Live.
   * @readonly
   * @type {HTMLFormControlsCollection}
   */
  elements;

  /** @readonly @type {number} */
  length;

  /** Submit with no validation and no `submit` event. */
  submit() {}

  /**
   * Submit as a press of `submitter` does. Throws a TypeError for what is no
   * submit button, a NotFoundError for another form's.
   * @param {HTMLElement} [submitter]
   */
  requestSubmit(submitter) {}

  reset() {}

  /** @returns {boolean} False when a control is invalid, which gets `invalid`. */
  checkValidity() {}

  /** @returns {boolean} */
  reportValidity() {}

}

/**
 * A <button>. Pressed, it submits or resets its form, or does its `command`
 * to the element `commandfor` names: "show-modal", "close" and
 * "request-close" a <dialog>, "show-popover", "hide-popover" and
 * "toggle-popover" a popover. A command of your own begins with "--". The
 * element gets a cancelable `command` event first (CommandEvent: `command`,
 * and `source`, the button). In a form it needs type=button for that.
 *
 * @example
 *   <button commandfor="settings" command="show-modal">Settings</button>
 *   <button commandfor="view" command="--rotate">Rotate</button>
 *   view.addEventListener('command', (e) => { if (e.command === '--rotate') turn(); });
 */
class HTMLButtonElement {

  /** What a press does. @type {'submit'|'reset'|'button'} */
  type;

  /** "" for one that is no command. @type {string} */
  command;

  /** @type {Element|null} */
  commandForElement;

  /** <input> has it too. @type {Element|null} */
  popoverTargetElement;

}

/**
 * A <select>. A <selectedcontent> in one without `multiple` holds a copy of
 * what the selected option holds, without its scripts and frames. It follows
 * the selection before the call that changed it returns, and in a microtask
 * when the selected option was removed. The select itself draws the option's
 * text and not that element, unless it is a base select.
 *
 * With `appearance: base-select` a select is laid out from elements,
 * which the page styles as any others: a <button> that is its first child, or
 * else the selected option's label; select::picker-icon; and the list,
 * select::picker(select), holding the options and whatever else is in the
 * select. The list is in the top layer, placed by the select as by an anchor.
 * select:open and select::picker(select):popover-open match while it is shown,
 * and option::checkmark is before each option's content; ::before and ::after
 * may follow ::picker(select), and @starting-style is for it as well. The list
 * is these elements when ::picker(select) has `appearance: base-select` too,
 * and otherwise the one other selects open. A list box (`multiple`, or `size`
 * above 1) has its options in it: a click on one selects it, and with
 * `multiple` deselects it again. Typing finds an option by how its label begins.
 */
class HTMLSelectElement {

  /** Open its list. */
  showPicker() {}

}
