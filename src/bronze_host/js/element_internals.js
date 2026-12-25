// element.attachInternals(), over host_element_internals.cpp: ElementInternals
// and CustomStateSet. See docs/custom_elements-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_internals;
    if (!native) return;

    const construction = {};
    const attached = new WeakMap();  // element -> its ElementInternals
    let entriesOf;                   // (internals) -> what it submits, below

    const flags = ['valueMissing', 'typeMismatch', 'patternMismatch', 'tooShort', 'tooLong',
        'rangeUnderflow', 'rangeOverflow', 'stepMismatch', 'badInput', 'customError'];

    class CustomStateSet {
        #el;
        #set = new Set();
        constructor(key, el) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#el = el;
        }
        get size() { return this.#set.size; }
        add(state) {
            state = String(state);
            this.#set.add(state);
            native.state(this.#el, state, true);
            return this;
        }
        delete(state) {
            state = String(state);
            if (!this.#set.delete(state)) return false;
            native.state(this.#el, state, false);
            return true;
        }
        clear() { for (const state of [...this.#set]) this.delete(state); }
        has(state) { return this.#set.has(String(state)); }
        forEach(fn, self) { for (const state of [...this.#set]) fn.call(self, state, state, this); }
        keys() { return this.#set.values(); }
        values() { return this.#set.values(); }
        entries() { return this.#set.entries(); }
        [Symbol.iterator]() { return this.#set.values(); }
        get [Symbol.toStringTag]() { return 'CustomStateSet'; }
    }

    // A value to submit or to keep: a string, a File, or a FormData's entries.
    function taken(value) {
        if (value === null || value === undefined) return null;
        if (value instanceof g.FormData) {
            const entries = [];
            for (const [name, v] of value) entries.push({ name, value: v });
            return entries;
        }
        if (value instanceof g.File) return value;
        if (value instanceof g.Blob) return new g.File([value], 'blob', { type: value.type });
        return String(value);
    }

    class ElementInternals {
        #el;
        #formAssociated;
        #value = null;
        #anchor = null;
        #states = null;
        #aria = new Map();

        constructor(key, el, formAssociated) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#el = el;
            this.#formAssociated = formAssociated;
        }

        static {
            entriesOf = (internals) => {
                const el = internals.#el;
                const value = internals.#value;
                if (!internals.#formAssociated || value === null || native.disabled(el)) return [];
                if (Array.isArray(value)) return value;
                const name = el.getAttribute('name');
                return name ? [{ name, value }] : [];
            };
        }

        #needForm(member) {
            if (this.#formAssociated) return;
            throw new g.DOMException(member + ': the element is not form-associated', 'NotSupportedError');
        }

        get shadowRoot() { return native.shadowRoot(this.#el); }
        get states() { return this.#states || (this.#states = new CustomStateSet(construction, this.#el)); }

        get form() {
            this.#needForm('form');
            return native.form(this.#el);
        }
        get labels() {
            this.#needForm('labels');
            return native.labels(this.#el);
        }

        // `state` is what formStateRestoreCallback would be handed; bro never
        // restores a form, so it is checked and let go.
        setFormValue(value, state) {
            this.#needForm('setFormValue');
            if (arguments.length < 1) throw new TypeError('setFormValue: a value is needed');
            taken(state);
            this.#value = taken(value);
        }

        get willValidate() {
            this.#needForm('willValidate');
            return native.willValidate(this.#el);
        }
        get validity() {
            this.#needForm('validity');
            return native.validity(this.#el);
        }
        get validationMessage() {
            this.#needForm('validationMessage');
            return native.message(this.#el);
        }
        setValidity(given, message, anchor) {
            this.#needForm('setValidity');
            let bits = 0;
            const f = given || {};
            flags.forEach((name, i) => { if (f[name]) bits |= 1 << i; });
            if (bits && (message === undefined || message === '')) {
                throw new TypeError('setValidity: an invalid state needs a message');
            }
            if (anchor !== undefined && anchor !== null) {
                if (!(anchor instanceof g.HTMLElement)) throw new TypeError('setValidity: the anchor is not an HTMLElement');
                if (!holds(this.#el, anchor)) {
                    throw new g.DOMException('setValidity: the anchor is not inside the element', 'NotFoundError');
                }
            }
            this.#anchor = bits ? anchor || null : null;
            native.setValidity(this.#el, bits, bits ? String(message).replace(/\r\n?/g, '\n') : '');
        }
        checkValidity() {
            this.#needForm('checkValidity');
            return native.check(this.#el);
        }
        // Moves to what is at fault; bro has no bubble to show the message in.
        reportValidity() {
            this.#needForm('reportValidity');
            if (native.check(this.#el)) return true;
            (this.#anchor || this.#el).focus();
            return false;
        }

        static aria(name, attribute) {
            Object.defineProperty(ElementInternals.prototype, name, {
                get() {
                    const v = this.#aria.get(name);
                    return v === undefined ? null : v;
                },
                set(value) {
                    value = value === null || value === undefined ? null : String(value);
                    this.#aria.set(name, value);
                    native.aria(this.#el, attribute, value);
                },
                enumerable: true,
                configurable: true,
            });
        }

        static ariaElements(name, many) {
            Object.defineProperty(ElementInternals.prototype, name, {
                get() {
                    const v = this.#aria.get(name);
                    return v === undefined ? null : v;
                },
                set(value) {
                    if (value === undefined) value = null;
                    if (value !== null) {
                        const all = many ? [...value] : [value];
                        if (!all.every((e) => e instanceof g.Element)) throw new TypeError(name + ': not an Element');
                        value = many ? Object.freeze(all) : value;
                    }
                    this.#aria.set(name, value);
                    if (name === 'ariaLabelledByElements') native.labelledBy(this.#el, value);
                },
                enumerable: true,
                configurable: true,
            });
        }

        get [Symbol.toStringTag]() { return 'ElementInternals'; }
    }

    // Whether `node` is `el` or in it, shadow trees included.
    function holds(el, node) {
        for (let n = node; n; n = n.parentNode || n.host) if (n === el) return true;
        return false;
    }

    ElementInternals.aria('role', 'role');
    for (const name of ['Atomic', 'AutoComplete', 'BrailleLabel', 'BrailleRoleDescription', 'Busy', 'Checked', 'ColCount',
        'ColIndex', 'ColIndexText', 'ColSpan', 'Current', 'Description', 'Disabled', 'Expanded', 'HasPopup', 'Hidden',
        'Invalid', 'KeyShortcuts', 'Label', 'Level', 'Live', 'Modal', 'MultiLine', 'MultiSelectable', 'Orientation',
        'Placeholder', 'PosInSet', 'Pressed', 'ReadOnly', 'Relevant', 'Required', 'RoleDescription', 'RowCount',
        'RowIndex', 'RowIndexText', 'RowSpan', 'Selected', 'SetSize', 'Sort', 'ValueMax', 'ValueMin', 'ValueNow',
        'ValueText']) {
        ElementInternals.aria('aria' + name, 'aria-' + name.toLowerCase());
    }
    ElementInternals.ariaElements('ariaActiveDescendantElement', false);
    for (const name of ['Controls', 'DescribedBy', 'Details', 'ErrorMessage', 'FlowTo', 'LabelledBy', 'Owns']) {
        ElementInternals.ariaElements('aria' + name + 'Elements', true);
    }
    delete ElementInternals.aria;
    delete ElementInternals.ariaElements;

    const proto = g.HTMLElement.prototype;
    Object.defineProperty(proto, 'attachInternals', {
        value: function attachInternals() {
            const internals = new ElementInternals(construction, this, native.attach(this));
            attached.set(this, internals);
            return internals;
        },
        writable: true,
        enumerable: true,
        configurable: true,
    });
    // What brokit's FormData asks each control of a form.
    Object.defineProperty(proto, Symbol.for('brokit.formEntries'), {
        value: function () {
            const internals = attached.get(this);
            return internals ? entriesOf(internals) : null;
        },
        writable: true,
        configurable: true,
    });

    g.ElementInternals = ElementInternals;
    g.CustomStateSet = CustomStateSet;
})();
