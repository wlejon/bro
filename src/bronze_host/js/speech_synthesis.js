// speechSynthesis: the queue of utterances and their events. The voice is
// host_speech_synthesis.cpp's. See docs/speech-synthesis-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_speech;
    if (!native) return;

    const construction = {};

    class SpeechSynthesisVoice {
        #v;
        constructor(key, v) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#v = v;
        }
        get voiceURI() { return this.#v.voiceURI; }
        get name() { return this.#v.name; }
        get lang() { return this.#v.lang; }
        get localService() { return true; }
        get default() { return this.#v.default; }
        get [Symbol.toStringTag]() { return 'SpeechSynthesisVoice'; }
    }

    class SpeechSynthesisEvent extends g.Event {
        #init;
        constructor(type, init) {
            super(type, init);
            if (!init || !(init.utterance instanceof SpeechSynthesisUtterance)) {
                throw new TypeError('SpeechSynthesisEvent: an utterance is needed');
            }
            this.#init = init;
        }
        get utterance() { return this.#init.utterance; }
        get charIndex() { return this.#init.charIndex || 0; }
        get charLength() { return this.#init.charLength || 0; }
        get elapsedTime() { return this.#init.elapsedTime || 0; }
        get name() { return this.#init.name || ''; }
        get [Symbol.toStringTag]() { return 'SpeechSynthesisEvent'; }
    }
    class SpeechSynthesisErrorEvent extends SpeechSynthesisEvent {
        #error;
        constructor(type, init) {
            super(type, init);
            this.#error = String(init.error);
        }
        get error() { return this.#error; }
        get [Symbol.toStringTag]() { return 'SpeechSynthesisErrorEvent'; }
    }

    function handlers(prototype, names) {
        for (const name of names) {
            const held = new WeakMap();  // target -> {handler, listener}
            Object.defineProperty(prototype, 'on' + name, {
                get() { return held.has(this) ? held.get(this).handler : null; },
                set(value) {
                    const handler = typeof value === 'function' ? value : null;
                    const old = held.get(this);
                    if (old && handler) {
                        old.handler = handler;
                    } else if (old) {
                        this.removeEventListener(name, old.listener);
                        held.delete(this);
                    } else if (handler) {
                        const entry = { handler, listener: null };
                        entry.listener = (event) => entry.handler.call(this, event);
                        held.set(this, entry);
                        this.addEventListener(name, entry.listener);
                    }
                },
                enumerable: true, configurable: true,
            });
        }
    }

    function within(value, low, high, what) {
        const n = Number(value);
        if (!Number.isFinite(n)) throw new TypeError(what + ': not a number');
        return Math.min(high, Math.max(low, n));
    }

    class SpeechSynthesisUtterance extends g.EventTarget {
        #text;
        #lang = '';
        #voice = null;
        #volume = 1;
        #rate = 1;
        #pitch = 1;
        constructor(text) {
            super();
            this.#text = text === undefined ? '' : String(text);
        }
        get text() { return this.#text; }
        set text(value) { this.#text = String(value); }
        get lang() { return this.#lang; }
        set lang(value) { this.#lang = String(value); }
        get voice() { return this.#voice; }
        set voice(value) {
            if (value !== null && value !== undefined && !(value instanceof SpeechSynthesisVoice)) {
                throw new TypeError('SpeechSynthesisUtterance.voice: not a SpeechSynthesisVoice');
            }
            this.#voice = value || null;
        }
        get volume() { return this.#volume; }
        set volume(value) { this.#volume = within(value, 0, 1, 'volume'); }
        get rate() { return this.#rate; }
        set rate(value) { this.#rate = within(value, 0.1, 10, 'rate'); }
        get pitch() { return this.#pitch; }
        set pitch(value) { this.#pitch = within(value, 0, 2, 'pitch'); }
        get [Symbol.toStringTag]() { return 'SpeechSynthesisUtterance'; }
    }
    handlers(SpeechSynthesisUtterance.prototype, ['start', 'end', 'error', 'pause', 'resume', 'mark', 'boundary']);

    // ---- the queue ----------------------------------------------------------

    let queue = [];         // {id, utterance, started}: the first is being said
    let running = false;    // ... once native.speak was called for it
    let paused = false;
    let lastId = 0;
    let voices = null;
    let lastIndex = 0;
    let lastTime = 0;

    function fire(entry, type, init) {
        const Class = type === 'error' ? SpeechSynthesisErrorEvent : SpeechSynthesisEvent;
        entry.utterance.dispatchEvent(new Class(type, Object.assign({ utterance: entry.utterance }, init)));
    }

    function next() {
        if (running || paused || !queue.length) return;
        running = true;
        lastIndex = 0;
        lastTime = 0;
        const { id, utterance: u } = queue[0];
        const root = g.document && g.document.documentElement;
        const lang = u.lang || (u.voice ? u.voice.lang : (root && root.getAttribute('lang')) || '');
        native.speak(id, u.text, u.voice ? u.voice.voiceURI : '', lang, u.rate, u.pitch, u.volume);
    }

    function readVoices() {
        const list = native.voices();
        if (list) voices = list.map((v) => new SpeechSynthesisVoice(construction, v));
    }

    native.on((what, id, index, length, seconds) => {
        if (what === 'reset') {
            queue = [];
            running = paused = false;
            native.cancel();
            return;
        }
        if (what === 'voices') {
            readVoices();
            speechSynthesis.dispatchEvent(new g.Event('voiceschanged'));
            return;
        }
        const entry = queue[0];
        if (!entry || entry.id !== id) return;
        if (what === 'start') {
            entry.started = true;
            fire(entry, 'start');
            if (paused && queue[0] === entry) fire(entry, 'pause');
            return;
        }
        if (what === 'word' || what === 'sentence') {
            lastIndex = index;
            lastTime = seconds;
            fire(entry, 'boundary', { name: what, charIndex: index, charLength: length, elapsedTime: seconds });
            return;
        }
        queue.shift();
        running = false;
        if (what === 'end') fire(entry, 'end', { charIndex: entry.utterance.text.length, elapsedTime: seconds });
        else fire(entry, 'error', { error: voices && !voices.length ? 'voice-unavailable' : 'synthesis-failed' });
        next();
    });

    class SpeechSynthesis extends g.EventTarget {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
        }
        get pending() { return queue.length > (running ? 1 : 0); }
        get speaking() { return running; }
        get paused() { return paused; }
        speak(utterance) {
            if (!(utterance instanceof SpeechSynthesisUtterance)) {
                throw new TypeError('speechSynthesis.speak: not a SpeechSynthesisUtterance');
            }
            queue.push({ id: ++lastId, utterance, started: false });
            next();
        }
        cancel() {
            const dropped = queue;
            queue = [];
            running = false;
            native.cancel();
            dropped.forEach((entry) => fire(entry, 'error', { error: entry.started ? 'interrupted' : 'canceled',
                                                             charIndex: entry.started ? lastIndex : 0 }));
        }
        pause() {
            if (paused) return;
            paused = true;
            native.pause(true);
            const entry = queue[0];
            if (entry && entry.started) fire(entry, 'pause', { charIndex: lastIndex, elapsedTime: lastTime });
        }
        resume() {
            if (!paused) return;
            paused = false;
            native.pause(false);
            const entry = queue[0];
            if (entry && entry.started) fire(entry, 'resume', { charIndex: lastIndex, elapsedTime: lastTime });
            next();
        }
        getVoices() {
            if (!voices) readVoices();
            return voices ? voices.slice() : [];
        }
        get [Symbol.toStringTag]() { return 'SpeechSynthesis'; }
    }
    handlers(SpeechSynthesis.prototype, ['voiceschanged']);

    const speechSynthesis = new SpeechSynthesis(construction);
    readVoices();

    Object.defineProperty(g, 'speechSynthesis', { value: speechSynthesis, enumerable: true, configurable: true });
    Object.assign(g, {
        SpeechSynthesis, SpeechSynthesisUtterance, SpeechSynthesisVoice, SpeechSynthesisEvent, SpeechSynthesisErrorEvent,
    });
})();
