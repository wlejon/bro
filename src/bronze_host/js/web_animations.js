// Reading what script hands the Web Animations API: keyframes in either of
// their forms (Web Animations §6.6.3, "process a keyframes argument") and the
// effect timing dictionaries. Every read, conversion and exception here is
// one a page can see, in the order it can see it.
//
// `__bro_web_animations` (host_keyframes.cpp) has `cssName(name)`: the CSS
// property an animatable property's script name stands for, else undefined.
// This module puts on it what the bindings call:
//
//   keyframes(source)      [unusedEasings, frame, frame, ...], each frame
//                          [offset, easing, composite, name, value, ...]
//                          with the offset as given (null where it was not)
//   timing(options, kind)  the members given, converted; kind is 'timing'
//                          (updateTiming), 'effect' or 'animate'
//   easing(text)           an easing's text with its CSS escapes and comments
//                          read
(function () {
    'use strict';

    const hooks = __bro_web_animations;
    const COMPOSITES = ['replace', 'add', 'accumulate', 'auto'];

    function easingText(value) {
        return String(value)
            .replace(/\/\*[\s\S]*?\*\//g, ' ')
            .replace(/\\([0-9a-fA-F]{1,6})\s?/g, (_, hex) => String.fromCodePoint(parseInt(hex, 16)))
            .trim()
            .toLowerCase();
    }

    function compositeText(value) {
        const text = String(value);
        if (!COMPOSITES.includes(text)) throw new TypeError(`'${text}' is not a composite operation`);
        return text;
    }

    // An offset is a number, null, or text or an object the host reads (a
    // percentage, a calc(), a place on a named timeline range).
    function offsetValue(value) {
        if (value === undefined || value === null) return null;
        if (typeof value === 'string' || (typeof value === 'object' && value !== null)) return value;
        const n = +value;
        if (!Number.isFinite(n)) throw new TypeError('A keyframe offset must be a finite number');
        return n;
    }

    function isObject(v) {
        return (typeof v === 'object' && v !== null) || typeof v === 'function';
    }

    // The iterator method of an object, or undefined where it has none.
    function iteratorMethod(v) {
        if (!isObject(v)) return undefined;
        const method = v[Symbol.iterator];
        if (method === undefined || method === null) return undefined;
        if (typeof method !== 'function') throw new TypeError('Symbol.iterator is not a function');
        return method;
    }

    function iterate(source, method, take) {
        const iterator = method.call(source);
        if (!isObject(iterator)) throw new TypeError('The iterator is not an object');
        const next = iterator.next;
        for (;;) {
            const step = next.call(iterator);
            if (!isObject(step)) throw new TypeError('The iterator result is not an object');
            if (step.done) return;
            take(step.value);
        }
    }

    // `T or sequence<T>`, as a list.
    function listOf(value, convert) {
        const out = [];
        const method = iteratorMethod(value);
        if (method) iterate(value, method, (v) => { out.push(convert(v)); });
        else out.push(convert(value));
        return out;
    }

    // [script name, CSS name] of the animatable properties an object has of
    // its own, by code point.
    function propertiesOf(source) {
        const out = [];
        for (const key of Object.keys(source)) {
            if (key === 'offset' || key === 'easing' || key === 'composite') continue;
            const css = hooks.cssName(key);
            if (css !== undefined) out.push([key, css]);
        }
        out.sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0));
        return out;
    }

    function sequence(source, method) {
        const frames = [];
        iterate(source, method, (item) => {
            if (item === undefined || item === null) {
                frames.push([null, 'linear', 'auto']);
                return;
            }
            if (!isObject(item)) throw new TypeError('A keyframe must be an object');
            const composite = item.composite;
            const compositeOf = composite === undefined ? 'auto' : compositeText(composite);
            const easing = item.easing;
            const easingOf = easing === undefined ? 'linear' : String(easing);
            const frame = [offsetValue(item.offset), easingOf, compositeOf];
            for (const [key, css] of propertiesOf(item)) {
                const value = item[key];
                // (A keyframe holds one value of a property, not a list.)
                if (value === undefined || Array.isArray(value)) continue;
                frame.push(css, String(value));
            }
            frames.push(frame);
        });
        for (const frame of frames) frame[1] = easingText(frame[1]);
        frames.unshift([]);
        return frames;
    }

    function indexed(source) {
        const composite = source.composite;
        const composites = composite === undefined ? [] : listOf(composite, compositeText);
        const easing = source.easing;
        const easings = easing === undefined ? [] : listOf(easing, String);
        const offset = source.offset;
        const offsets = offset === undefined || offset === null ? [] : listOf(offset, offsetValue);

        // Each property's values are spread over [0, 1]; those that fall
        // together make one keyframe.
        const at = new Map();
        for (const [key, css] of propertiesOf(source)) {
            const given = source[key];
            if (given === undefined) continue;
            const values = listOf(given, String);
            for (let k = 0; k < values.length; k++) {
                const place = values.length === 1 ? 1 : k / (values.length - 1);
                let frame = at.get(place);
                if (!frame) at.set(place, frame = [null, 'linear', 'auto']);
                frame.push(css, values[k]);
            }
        }
        const frames = [...at.keys()].sort((a, b) => a - b).map((place) => at.get(place));
        for (let i = 0; i < frames.length; i++) {
            if (i < offsets.length) frames[i][0] = offsets[i];
            if (easings.length) frames[i][1] = easingText(easings[i % easings.length]);
            if (composites.length) frames[i][2] = composites[i % composites.length];
        }
        frames.unshift(easings.slice(at.size).map(easingText));
        return frames;
    }

    hooks.keyframes = function (source) {
        if (source === null || source === undefined) return [[]];
        if (!isObject(source)) throw new TypeError('Keyframes must be an object, an iterable or null');
        const method = iteratorMethod(source);
        return method ? sequence(source, method) : indexed(source);
    };

    hooks.easing = easingText;

    function finite(value, name, least) {
        const n = +value;
        if (!Number.isFinite(n) || n < least) throw new TypeError(`${name} must be a finite number${least === 0 ? ' of at least 0' : ''}`);
        return n;
    }

    function oneOf(value, name, allowed) {
        const text = String(value);
        if (!allowed.includes(text)) throw new TypeError(`'${text}' is not a value of ${name}`);
        return text;
    }

    function durationOf(value) {
        if (typeof value === 'number') {
            if (!(value >= 0)) throw new TypeError('duration must be a number of at least 0, or \'auto\'');
            return value;
        }
        if (String(value) !== 'auto') throw new TypeError('duration must be a number or \'auto\'');
        return 'auto';
    }

    hooks.timing = function (options, kind) {
        const out = {};
        if (options === undefined || options === null) return out;
        if (typeof options === 'number' && kind !== 'timing') {
            out.duration = durationOf(options);
            return out;
        }
        if (!isObject(options)) throw new TypeError('The timing must be an object or a number');
        const read = (name, convert) => {
            const value = options[name];
            if (value !== undefined) out[name] = convert(value);
        };
        read('delay', (v) => finite(v, 'delay', -Infinity));
        read('direction', (v) => oneOf(v, 'direction', ['normal', 'reverse', 'alternate', 'alternate-reverse']));
        read('duration', durationOf);
        read('easing', easingText);
        read('endDelay', (v) => finite(v, 'endDelay', -Infinity));
        read('fill', (v) => oneOf(v, 'fill', ['none', 'forwards', 'backwards', 'both', 'auto']));
        read('iterationStart', (v) => finite(v, 'iterationStart', 0));
        read('iterations', (v) => {
            const n = +v;
            if (!(n >= 0)) throw new TypeError('iterations must be a number of at least 0');
            return n;
        });
        if (kind === 'timing') return out;
        read('composite', (v) => oneOf(v, 'composite', ['replace', 'add', 'accumulate']));
        read('iterationComposite', (v) => oneOf(v, 'iterationComposite', ['replace', 'accumulate']));
        read('pseudoElement', (v) => (v === null ? null : String(v)));
        if (kind === 'animate') read('id', String);
        return out;
    };
})();
