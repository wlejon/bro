// The UI event CLASSES a page constructs: UIEvent, MouseEvent, KeyboardEvent,
// InputEvent, FocusEvent, WheelEvent, PointerEvent, DragEvent,
// CompositionEvent, TextEvent, BeforeUnloadEvent, DeviceMotionEvent,
// DeviceOrientationEvent, AnimationEvent, AnimationPlaybackEvent, TransitionEvent, ClipboardEvent,
// SubmitEvent, ErrorEvent, HashChangeEvent, PopStateEvent, FormDataEvent,
// ProgressEvent, PromiseRejectionEvent — over bronze's builtin `Event`
// (its runtime/builtin_web_events.cpp), so `new MouseEvent('click')
// instanceof Event` holds and the base's preventDefault / stopPropagation /
// composedPath are inherited rather than copied.
//
// These are the INITIALIZER shapes W3C UI Events specifies: each constructor
// reads its dictionary members off `opts` with the spec's defaults and puts
// them on the instance as plain data properties. That is what a program
// needs from `new KeyboardEvent('keydown', {key: 'a'})` — an object it can
// hand to `dispatchEvent`, whose reader (host_event_spec.cpp) builds the
// engine's own dom::Event from it for the walk; listeners receive the object
// itself. An event the engine raises is made on these classes' prototypes
// without running their constructors (host_dom_events_object.cpp).
//
// HOW IT IS SHIPPED. Compiled by bronze at build time (bro_compile_js in
// ../CMakeLists.txt, against js/module.globals) and entered from
// installEventsModule() (host_js_modules.cpp), with `globalThis.Event` there
// to extend; the installer then lifts each class
// into the host-global registry so a compiled bare `MouseEvent` resolves.
(function () {
    'use strict';

    const g = globalThis;
    const Event = g.Event;
    if (typeof Event !== 'function') {
        throw new TypeError('events.js: globalThis.Event is not installed');
    }

    const num = (opts, k, d) => (opts && typeof opts[k] === 'number') ? opts[k] : d;
    const str = (opts, k, d) => (opts && typeof opts[k] === 'string') ? opts[k] : d;
    const flag = (opts, k) => !!(opts && opts[k]);
    const ref = (opts, k) => (opts && opts[k] !== undefined) ? opts[k] : null;

    // The modifiers with no member of their own (`modifierCapsLock: true`), on
    // the events that were given one.
    const MODIFIERS = Symbol('modifiers');
    const OTHER_MODIFIERS = ['AltGraph', 'CapsLock', 'Fn', 'FnLock', 'Hyper', 'NumLock', 'ScrollLock', 'Super',
                             'Symbol', 'SymbolLock'];
    const RANGES = Symbol('targetRanges');
    const hide = (o, key, value) =>
        Object.defineProperty(o, key, { value, writable: true, enumerable: false, configurable: true });

    function keepModifiers(event, opts) {
        if (!opts) return;
        let on = null;
        for (let i = 0; i < OTHER_MODIFIERS.length; i++) {
            if (opts['modifier' + OTHER_MODIFIERS[i]]) (on || (on = [])).push(OTHER_MODIFIERS[i]);
        }
        if (on) hide(event, MODIFIERS, on);
    }

    function modifierState(key) {
        switch (key) {
            case 'Alt': return this.altKey;
            case 'Control': return this.ctrlKey;
            case 'Shift': return this.shiftKey;
            case 'Meta': return this.metaKey;
            default: return this[MODIFIERS] !== undefined && this[MODIFIERS].includes(String(key));
        }
    }

    // A window, this one or a frame's: its own `window`.
    function viewOf(view) {
        if (view === undefined || view === null) return null;
        if (view !== g && (typeof view !== 'object' || view.window !== view)) {
            throw new TypeError("UIEvent: member view is not of type Window");
        }
        return view;
    }

    // The element that asked for a toggle or a command.
    function sourceOf(opts, name) {
        const source = opts ? opts.source : undefined;
        if (source === undefined || source === null) return null;
        if (!(source instanceof g.Element)) throw new TypeError(name + ': member source is not of type Element');
        return source;
    }

    // The legacy init*Event methods: `event` reinitialized with `type`,
    // `bubbles` and `cancelable`. False while it is being dispatched, when
    // they do nothing.
    function reinit(event, args, method) {
        if (args.length < 1) throw new TypeError(method + ': 1 argument required, but only 0 present');
        const dispatching = event.eventPhase !== 0;
        event.initEvent(args[0], !!args[1], !!args[2]);
        return !dispatching;
    }

    class UIEvent extends Event {
        constructor(type, opts = undefined) {
            super(type, opts);
            this.view = opts ? viewOf(opts.view) : null;
            this.detail = num(opts, 'detail', 0);
        }
        // The pseudo-element an event was at; none is hit-tested here.
        get pseudoTarget() { return null; }
        initUIEvent(type, bubbles = false, cancelable = false, view = null, detail = 0) {
            view = viewOf(view);
            if (!reinit(this, arguments, 'initUIEvent')) return;
            this.view = view;
            this.detail = detail | 0;
        }
    }

    class MouseEvent extends UIEvent {
        constructor(type, opts = undefined) {
            super(type, opts);
            this.screenX = num(opts, 'screenX', 0);
            this.screenY = num(opts, 'screenY', 0);
            this.clientX = num(opts, 'clientX', 0);
            this.clientY = num(opts, 'clientY', 0);
            this.pageX = num(opts, 'pageX', this.clientX);
            this.pageY = num(opts, 'pageY', this.clientY);
            this.offsetX = num(opts, 'offsetX', 0);
            this.offsetY = num(opts, 'offsetY', 0);
            this.x = this.clientX;
            this.y = this.clientY;
            this.movementX = num(opts, 'movementX', 0);
            this.movementY = num(opts, 'movementY', 0);
            this.button = num(opts, 'button', 0);
            this.buttons = num(opts, 'buttons', 0);
            this.ctrlKey = flag(opts, 'ctrlKey');
            this.shiftKey = flag(opts, 'shiftKey');
            this.altKey = flag(opts, 'altKey');
            this.metaKey = flag(opts, 'metaKey');
            this.relatedTarget = ref(opts, 'relatedTarget');
            keepModifiers(this, opts);
        }
        initMouseEvent(type, bubbles = false, cancelable = false, view = null, detail = 0, screenX = 0, screenY = 0,
                       clientX = 0, clientY = 0, ctrlKey = false, altKey = false, shiftKey = false, metaKey = false,
                       button = 0, relatedTarget = null) {
            view = viewOf(view);
            if (!reinit(this, arguments, 'initMouseEvent')) return;
            this.view = view;
            this.detail = detail | 0;
            this.screenX = screenX | 0;
            this.screenY = screenY | 0;
            this.clientX = this.pageX = this.x = clientX | 0;
            this.clientY = this.pageY = this.y = clientY | 0;
            this.ctrlKey = !!ctrlKey;
            this.altKey = !!altKey;
            this.shiftKey = !!shiftKey;
            this.metaKey = !!metaKey;
            this.button = (button << 16) >> 16;
            this.relatedTarget = relatedTarget === undefined ? null : relatedTarget;
        }
    }
    MouseEvent.prototype.getModifierState = modifierState;

    class KeyboardEvent extends UIEvent {
        constructor(type, opts = undefined) {
            super(type, opts);
            this.key = str(opts, 'key', '');
            this.code = str(opts, 'code', '');
            this.location = num(opts, 'location', 0);
            this.ctrlKey = flag(opts, 'ctrlKey');
            this.shiftKey = flag(opts, 'shiftKey');
            this.altKey = flag(opts, 'altKey');
            this.metaKey = flag(opts, 'metaKey');
            this.repeat = flag(opts, 'repeat');
            this.isComposing = flag(opts, 'isComposing');
            // Legacy members, still read by code that predates `key`.
            this.keyCode = num(opts, 'keyCode', 0);
            this.charCode = num(opts, 'charCode', 0);
            this.which = num(opts, 'which', this.keyCode);
            keepModifiers(this, opts);
        }
        initKeyboardEvent(type, bubbles = false, cancelable = false, view = null, key = '', location = 0,
                          ctrlKey = false, altKey = false, shiftKey = false, metaKey = false) {
            view = viewOf(view);
            if (!reinit(this, arguments, 'initKeyboardEvent')) return;
            this.view = view;
            this.key = String(key);
            this.location = location >>> 0;
            this.ctrlKey = !!ctrlKey;
            this.altKey = !!altKey;
            this.shiftKey = !!shiftKey;
            this.metaKey = !!metaKey;
        }
    }
    KeyboardEvent.prototype.getModifierState = modifierState;
    const LOCATIONS = ['STANDARD', 'LEFT', 'RIGHT', 'NUMPAD'];
    for (let i = 0; i < LOCATIONS.length; i++) {
        const desc = { value: i, writable: false, enumerable: true, configurable: false };
        Object.defineProperty(KeyboardEvent, 'DOM_KEY_LOCATION_' + LOCATIONS[i], desc);
        Object.defineProperty(KeyboardEvent.prototype, 'DOM_KEY_LOCATION_' + LOCATIONS[i], desc);
    }

    class InputEvent extends UIEvent {
        constructor(type, opts = undefined) {
            super(type, opts);
            this.data = (opts && opts.data !== undefined) ? opts.data : null;
            this.inputType = str(opts, 'inputType', '');
            this.isComposing = flag(opts, 'isComposing');
            this.dataTransfer = ref(opts, 'dataTransfer');
            if (opts && opts.targetRanges) hide(this, RANGES, Array.from(opts.targetRanges));
        }
        getTargetRanges() { return this[RANGES] === undefined ? [] : this[RANGES].slice(); }
    }

    class FocusEvent extends UIEvent {
        constructor(type, opts = undefined) {
            super(type, opts);
            this.relatedTarget = ref(opts, 'relatedTarget');
        }
    }

    class WheelEvent extends MouseEvent {
        constructor(type, opts) {
            super(type, opts);
            this.deltaX = num(opts, 'deltaX', 0);
            this.deltaY = num(opts, 'deltaY', 0);
            this.deltaZ = num(opts, 'deltaZ', 0);
            this.deltaMode = num(opts, 'deltaMode', 0);
        }
    }
    WheelEvent.DOM_DELTA_PIXEL = 0;
    WheelEvent.DOM_DELTA_LINE = 1;
    WheelEvent.DOM_DELTA_PAGE = 2;

    class PointerEvent extends MouseEvent {
        constructor(type, opts) {
            super(type, opts);
            this.pointerId = num(opts, 'pointerId', 0);
            this.width = num(opts, 'width', 1);
            this.height = num(opts, 'height', 1);
            this.pressure = num(opts, 'pressure', 0);
            this.tangentialPressure = num(opts, 'tangentialPressure', 0);
            this.tiltX = num(opts, 'tiltX', 0);
            this.tiltY = num(opts, 'tiltY', 0);
            this.twist = num(opts, 'twist', 0);
            this.pointerType = str(opts, 'pointerType', '');
            this.isPrimary = flag(opts, 'isPrimary');
        }
        getCoalescedEvents() { return [this]; }
        getPredictedEvents() { return []; }
    }

    class DragEvent extends MouseEvent {
        constructor(type, opts) {
            super(type, opts);
            this.dataTransfer = ref(opts, 'dataTransfer');
        }
    }

    class CompositionEvent extends UIEvent {
        constructor(type, opts = undefined) {
            super(type, opts);
            this.data = str(opts, 'data', '');
        }
        initCompositionEvent(type, bubbles = false, cancelable = false, view = null, data = '') {
            view = viewOf(view);
            if (!reinit(this, arguments, 'initCompositionEvent')) return;
            this.view = view;
            this.data = String(data);
        }
    }

    // Only document.createEvent makes these two.
    class TextEvent extends UIEvent {
        constructor() {
            throw new TypeError('Illegal constructor');
        }
        initTextEvent(type, bubbles = false, cancelable = false, view = null, data = 'undefined') {
            view = viewOf(view);
            if (!reinit(this, arguments, 'initTextEvent')) return;
            this.view = view;
            this.data = String(data);
        }
    }

    const RETURN_VALUE = Symbol('returnValue');
    class BeforeUnloadEvent extends Event {
        constructor() {
            throw new TypeError('Illegal constructor');
        }
        // Text to ask the user with, unlike Event's: setting it cancels nothing.
        get returnValue() { return this[RETURN_VALUE] === undefined ? '' : this[RETURN_VALUE]; }
        set returnValue(text) { hide(this, RETURN_VALUE, String(text)); }
    }

    // Constructed by pages alone: no motion sensor is read.
    class DeviceMotionEvent extends Event {
        constructor(type, opts = undefined) {
            super(type, opts);
            const axes = (v, keys) => {
                if (v === undefined || v === null) return null;
                const out = {};
                for (const k of keys) out[k] = v[k] === undefined || v[k] === null ? null : +v[k];
                return out;
            };
            this.acceleration = axes(opts && opts.acceleration, ['x', 'y', 'z']);
            this.accelerationIncludingGravity = axes(opts && opts.accelerationIncludingGravity, ['x', 'y', 'z']);
            this.rotationRate = axes(opts && opts.rotationRate, ['alpha', 'beta', 'gamma']);
            this.interval = num(opts, 'interval', 0);
        }
    }

    class DeviceOrientationEvent extends Event {
        constructor(type, opts = undefined) {
            super(type, opts);
            this.alpha = num(opts, 'alpha', null);
            this.beta = num(opts, 'beta', null);
            this.gamma = num(opts, 'gamma', null);
            this.absolute = flag(opts, 'absolute');
        }
    }

    class AnimationEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            this.animationName = str(opts, 'animationName', '');
            this.elapsedTime = num(opts, 'elapsedTime', 0);
            this.pseudoElement = str(opts, 'pseudoElement', '');
        }
    }

    // An Animation's finish, cancel and remove (host_web_animations.cpp).
    class AnimationPlaybackEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            this.currentTime = ref(opts, 'currentTime');
            this.timelineTime = ref(opts, 'timelineTime');
        }
    }

    class TransitionEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            this.propertyName = str(opts, 'propertyName', '');
            this.elapsedTime = num(opts, 'elapsedTime', 0);
            this.pseudoElement = str(opts, 'pseudoElement', '');
        }
    }

    class ClipboardEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            this.clipboardData = ref(opts, 'clipboardData');
        }
    }

    class SubmitEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            this.submitter = ref(opts, 'submitter');
        }
    }

    class ToggleEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            this.oldState = str(opts, 'oldState', '');
            this.newState = str(opts, 'newState', '');
            this.source = sourceOf(opts, 'ToggleEvent');
        }
    }

    class CommandEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            const command = opts ? opts.command : undefined;
            this.command = command === undefined ? '' : String(command);
            this.source = sourceOf(opts, 'CommandEvent');
        }
    }

    class SnapEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            this.snapTargetBlock = ref(opts, 'snapTargetBlock');
            this.snapTargetInline = ref(opts, 'snapTargetInline');
        }
    }

    class ErrorEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            this.message = str(opts, 'message', '');
            this.filename = str(opts, 'filename', '');
            this.lineno = num(opts, 'lineno', 0);
            this.colno = num(opts, 'colno', 0);
            this.error = (opts && opts.error !== undefined) ? opts.error : null;
        }
    }

    class HashChangeEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            this.oldURL = str(opts, 'oldURL', '');
            this.newURL = str(opts, 'newURL', '');
        }
    }

    class PopStateEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            this.state = (opts && opts.state !== undefined) ? opts.state : null;
            this.hasUAVisualTransition = flag(opts, 'hasUAVisualTransition');
        }
    }

    class FormDataEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            const formData = opts ? opts.formData : undefined;
            if (typeof g.FormData !== 'function' || !(formData instanceof g.FormData)) {
                throw new TypeError('FormDataEvent: the `formData` member is required, and is a FormData');
            }
            this.formData = formData;
        }
    }

    class ProgressEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            this.lengthComputable = flag(opts, 'lengthComputable');
            this.loaded = num(opts, 'loaded', 0);
            this.total = num(opts, 'total', 0);
        }
    }

    class PromiseRejectionEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            if (!opts || !('promise' in opts)) {
                throw new TypeError('PromiseRejectionEvent: the `promise` member is required');
            }
            this.promise = opts.promise;
            this.reason = (opts.reason !== undefined) ? opts.reason : undefined;
        }
    }

    // ---- DOMException legacy codes ------------------------------------
    //
    // The 25 `*_ERR` constants DOM Level 1 defined and the DOM standard still
    // requires, plus the `code` a caught exception is checked against. The
    // DOMException on globalThis is brokit's two-field stand-in (abort.js),
    // which carries no legacy table; without these, code that branches on
    // `e.code === DOMException.NOT_FOUND_ERR` reads
    // `undefined === undefined` — true for every exception, which is worse
    // than throwing.
    //
    // `code` is derived from `name` on the prototype rather than stored per
    // instance, so it is right for an exception brokit threw, one a sibling
    // library threw, and one an app constructed itself.
    const DOMEx = g.DOMException;
    if (typeof DOMEx === 'function' && DOMEx.INDEX_SIZE_ERR === undefined) {
        const CODES = [
            ['INDEX_SIZE_ERR', 1, 'IndexSizeError'],
            ['DOMSTRING_SIZE_ERR', 2, null],
            ['HIERARCHY_REQUEST_ERR', 3, 'HierarchyRequestError'],
            ['WRONG_DOCUMENT_ERR', 4, 'WrongDocumentError'],
            ['INVALID_CHARACTER_ERR', 5, 'InvalidCharacterError'],
            ['NO_DATA_ALLOWED_ERR', 6, null],
            ['NO_MODIFICATION_ALLOWED_ERR', 7, 'NoModificationAllowedError'],
            ['NOT_FOUND_ERR', 8, 'NotFoundError'],
            ['NOT_SUPPORTED_ERR', 9, 'NotSupportedError'],
            ['INUSE_ATTRIBUTE_ERR', 10, 'InUseAttributeError'],
            ['INVALID_STATE_ERR', 11, 'InvalidStateError'],
            ['SYNTAX_ERR', 12, 'SyntaxError'],
            ['INVALID_MODIFICATION_ERR', 13, 'InvalidModificationError'],
            ['NAMESPACE_ERR', 14, 'NamespaceError'],
            ['INVALID_ACCESS_ERR', 15, 'InvalidAccessError'],
            ['VALIDATION_ERR', 16, null],
            ['TYPE_MISMATCH_ERR', 17, 'TypeMismatchError'],
            ['SECURITY_ERR', 18, 'SecurityError'],
            ['NETWORK_ERR', 19, 'NetworkError'],
            ['ABORT_ERR', 20, 'AbortError'],
            ['URL_MISMATCH_ERR', 21, 'URLMismatchError'],
            ['QUOTA_EXCEEDED_ERR', 22, 'QuotaExceededError'],
            ['TIMEOUT_ERR', 23, 'TimeoutError'],
            ['INVALID_NODE_TYPE_ERR', 24, 'InvalidNodeTypeError'],
            ['DATA_CLONE_ERR', 25, 'DataCloneError'],
        ];
        const byName = Object.create(null);
        for (let i = 0; i < CODES.length; i++) {
            const entry = CODES[i];
            const desc = { value: entry[1], writable: false, enumerable: false,
                           configurable: false };
            Object.defineProperty(DOMEx, entry[0], desc);
            if (DOMEx.prototype) Object.defineProperty(DOMEx.prototype, entry[0], desc);
            if (entry[2]) byName[entry[2]] = entry[1];
        }
        if (DOMEx.prototype && DOMEx.prototype.code === undefined) {
            Object.defineProperty(DOMEx.prototype, 'code', {
                get: function () {
                    const n = byName[this.name];
                    return n === undefined ? 0 : n;
                },
                enumerable: false, configurable: true,
            });
        }
    }

    class StorageEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            this.key = (opts && opts.key !== undefined) ? opts.key : null;
            this.oldValue = (opts && opts.oldValue !== undefined) ? opts.oldValue : null;
            this.newValue = (opts && opts.newValue !== undefined) ? opts.newValue : null;
            this.url = str(opts, 'url', '');
            this.storageArea = ref(opts, 'storageArea');
        }
        initStorageEvent(type, bubbles = false, cancelable = false, key = null, oldValue = null, newValue = null,
                         url = '', storageArea = null) {
            if (!reinit(this, arguments, 'initStorageEvent')) return;
            this.key = key;
            this.oldValue = oldValue;
            this.newValue = newValue;
            this.url = String(url);
            this.storageArea = storageArea;
        }
    }

    // CSSOM View 4.2: a MediaQueryList's change (host_matchmedia.cpp).
    class MediaQueryListEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            this.media = str(opts, 'media', '');
            this.matches = flag(opts, 'matches');
        }
    }

    // A text track came or went (js/text_tracks.js).
    class TrackEvent extends Event {
        constructor(type, opts) {
            super(type, opts);
            Object.defineProperty(this, 'track', { value: ref(opts, 'track'), enumerable: true });
        }
    }

    g.TrackEvent = TrackEvent;
    g.UIEvent = UIEvent;
    g.MouseEvent = MouseEvent;
    g.KeyboardEvent = KeyboardEvent;
    g.InputEvent = InputEvent;
    g.FocusEvent = FocusEvent;
    g.WheelEvent = WheelEvent;
    g.PointerEvent = PointerEvent;
    g.DragEvent = DragEvent;
    g.CompositionEvent = CompositionEvent;
    g.TextEvent = TextEvent;
    g.BeforeUnloadEvent = BeforeUnloadEvent;
    g.DeviceMotionEvent = DeviceMotionEvent;
    g.DeviceOrientationEvent = DeviceOrientationEvent;
    g.AnimationEvent = AnimationEvent;
    g.AnimationPlaybackEvent = AnimationPlaybackEvent;
    g.TransitionEvent = TransitionEvent;
    g.ClipboardEvent = ClipboardEvent;
    g.SubmitEvent = SubmitEvent;
    g.ToggleEvent = ToggleEvent;
    g.CommandEvent = CommandEvent;
    g.SnapEvent = SnapEvent;
    g.ErrorEvent = ErrorEvent;
    g.HashChangeEvent = HashChangeEvent;
    g.PopStateEvent = PopStateEvent;
    g.FormDataEvent = FormDataEvent;
    g.ProgressEvent = ProgressEvent;
    g.PromiseRejectionEvent = PromiseRejectionEvent;
    g.StorageEvent = StorageEvent;
    g.MediaQueryListEvent = MediaQueryListEvent;

    if (typeof g.TouchEvent === 'function' && g.TouchEvent.prototype) {
        Object.setPrototypeOf(g.TouchEvent.prototype, UIEvent.prototype);
        Object.setPrototypeOf(g.TouchEvent, UIEvent);
    }
    if (typeof g.GestureEvent === 'function' && g.GestureEvent.prototype) {
        Object.setPrototypeOf(g.GestureEvent.prototype, UIEvent.prototype);
        Object.setPrototypeOf(g.GestureEvent, UIEvent);
    }
})();
