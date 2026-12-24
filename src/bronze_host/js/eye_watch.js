// bro.eye.watch (docs/eye-api.js): values looked at once a frame, and what of
// them went wrong, when, and which line wrote it. host_eye_watch.cpp calls it
// with `setSampler`, which has a function called at the end of every frame.

(function () {
    const g = globalThis;
    const MAX_FRAMES = 36000;
    const MAX_CHANNELS = 256;
    const active = new Set();

    const isVectorLike = (v) => v !== null && typeof v === 'object';
    const show = (v) => typeof v === 'number'
        ? (Number.isInteger(v) ? String(v) : String(Number(v.toPrecision(5))))
        : typeof v === 'string' ? JSON.stringify(v.length > 40 ? v.slice(0, 39) + '…' : v) : String(v);

    function median(list) {
        if (!list.length) return 0;
        const s = list.slice().sort((a, b) => a - b);
        return s[s.length >> 1];
    }

    // The page's line that is writing: the first of the stack past `skip` of
    // this file's own frames.
    function writerSite(skip) {
        const lines = String(new Error().stack).split('\n').filter((l) => /^\s*at /.test(l));
        const line = lines[skip];
        return line ? line.replace(/^\s*at /, '').trim() : 'the engine';
    }

    // Puts an accessor over obj[key] that notes who changes it. Returns what
    // takes it away again.
    function tap(obj, key, label, note) {
        const own = Object.getOwnPropertyDescriptor(obj, key);
        let from = own;
        for (let p = Object.getPrototypeOf(obj); !from && p; p = Object.getPrototypeOf(p)) from = Object.getOwnPropertyDescriptor(p, key);
        if (own && !own.configurable) throw new TypeError("bro.eye.watch: '" + label + "' cannot be watched for writes (it is not configurable); give a function that reads it");
        const accessor = from && (from.get || from.set);
        let value = accessor ? undefined : obj[key];
        const get = accessor ? () => (from.get ? from.get.call(obj) : undefined) : () => value;
        const set = (v) => {
            const before = get();
            if (accessor) { if (from.set) from.set.call(obj, v); } else value = v;
            if (!Object.is(before, get())) note(writerSite(2), before, v);
        };
        try {
            Object.defineProperty(obj, key, { get, set, configurable: true, enumerable: from ? from.enumerable : true });
        } catch (e) {
            throw new TypeError("bro.eye.watch: '" + label + "' cannot be watched for writes (" + e.message + '); give a function that reads it');
        }
        return () => {
            if (accessor || !own) delete obj[key];
            if (own) Object.defineProperty(obj, key, accessor ? own : { ...own, value });
            else if (!accessor) obj[key] = value;
        };
    }

    function spark(values) {
        const bars = '▁▂▃▄▅▆▇█', width = Math.min(60, values.length);
        const cells = [];
        for (let c = 0; c < width; c++) {
            const a = Math.floor(c * values.length / width), b = Math.max(a + 1, Math.floor((c + 1) * values.length / width));
            let lo = Infinity, hi = -Infinity, bad = false;
            for (let i = a; i < b; i++) {
                if (!Number.isFinite(values[i])) { bad = true; continue; }
                lo = Math.min(lo, values[i]); hi = Math.max(hi, values[i]);
            }
            cells.push(bad ? null : [lo, hi]);
        }
        const good = cells.filter(Boolean);
        const lo = Math.min(...good.map((c) => c[0])), hi = Math.max(...good.map((c) => c[1]));
        // The end of the cell that is further from the one before, so a spike stays in.
        let last = good.length ? good[0][0] : 0;
        return cells.map((c) => {
            if (!c) return '!';
            last = Math.abs(c[1] - last) >= Math.abs(c[0] - last) ? c[1] : c[0];
            return hi > lo ? bars[Math.min(7, Math.floor((last - lo) / (hi - lo) * 8))] : bars[0];
        }).join('');
    }

    // ---- what went wrong with one channel ---------------------------------------

    function findJumps(v, range, add) {
        const n = v.length, d = new Float64Array(n);
        for (let i = 1; i < n; i++) d[i] = Math.abs(v[i] - v[i - 1]);
        const at = [];
        for (let i = 2; i < n; i++) {
            if (!(d[i] > range * 0.02)) continue;
            const before = [], after = [];
            for (let k = Math.max(1, i - 8); k < i; k++) if (Number.isFinite(d[k])) before.push(d[k]);
            for (let k = i + 1; k < Math.min(n, i + 9); k++) if (Number.isFinite(d[k])) after.push(d[k]);
            // Something that moves, going much further in one frame than in
            // those around it. (One that rests on both sides made a step.)
            const usual = Math.max(median(before), median(after));
            if (usual > 0 && d[i] > usual * 10) at.push(i);
        }
        if (!at.length) return;
        const steps = at.map((i) => v[i] - v[i - 1]);
        const same = at.length > 2 && steps.every((s) => Math.abs(s - steps[0]) < Math.abs(steps[0]) * 0.1) && Math.abs(steps[0]) > range * 0.8;
        const i = at.reduce((best, k) => (same || d[k] <= d[best] * 1.0001 ? best : k), at[0]);
        add(same ? 'wraps' : 'jump', i,
            'goes from ' + show(v[i - 1]) + ' to ' + show(v[i]) + ' in one frame' +
            (same ? ', and by the same again ' + (at.length - 1) + ' times: it wraps around'
                : ', ' + Math.round(d[i] / Math.max(1e-12, neighbourStep(d, i))) + ' times the steps around it' +
                  (at.length > 1 ? '; ' + at.length + ' such jumps, at frames ' + at.slice(0, 6).join(', ') + (at.length > 6 ? ' …' : '') : '')),
            { from: v[i - 1], to: v[i], frames: at });
    }

    function neighbourStep(d, i) {
        const near = [];
        for (let k = Math.max(1, i - 8); k < Math.min(d.length, i + 9); k++) if (k !== i && d[k] > 0) near.push(d[k]);
        return median(near);
    }

    function findChatter(v, range, add) {
        let run = 0, sum = 0, best = 0, bestEnd = 0, bestSize = 0;
        for (let i = 2; i < v.length; i++) {
            const a = v[i - 1] - v[i - 2], b = v[i] - v[i - 1];
            if (a * b < 0 && Math.abs(b) > range * 0.01) { run++; sum += Math.abs(b); } else { run = 0; sum = 0; }
            if (run > best) { best = run; bestEnd = i; bestSize = sum / run; }
        }
        if (best < 12) return;
        const start = bestEnd - best;
        add('chatter', start, 'goes back and forth every frame, by ' + show(bestSize) + ', for ' + (best + 1) + ' frames',
            { from: v[start - 1], to: v[start], frames: [start, bestEnd] });
    }

    function findRunaway(v, add) {
        let end = v.length - 1;
        while (end > 0 && !Number.isFinite(v[end])) end--;
        let start = end;
        while (start > 0 && Math.abs(v[start]) > Math.abs(v[start - 1]) * 1.03 && v[start - 1] !== 0) start--;
        const grown = Math.abs(v[end]) / Math.abs(v[start]);
        if (end - start < 10 || !(grown > 1000)) return;
        add('runaway', start, 'grows without end from here: ' + show(v[start]) + ' to ' + show(v[end]) + ' in ' + (end - start) +
            ' frames, ' + show(Math.pow(grown, 1 / (end - start))) + ' times larger each frame', { from: v[start], to: v[end], frames: [start, end] });
    }

    function findStop(v, add) {
        let last = v.length - 1;
        while (last > 0 && v[last] === v[last - 1]) last--;
        const still = v.length - 1 - last;
        if (last < 30 || still < 30) return;
        let moved = 0;
        for (let i = last - 29; i <= last; i++) if (v[i] !== v[i - 1]) moved++;
        if (moved >= 27) add('stops', last, 'changes every frame until here, then stays at ' + show(v[last]) + ' for the other ' + still + ' frames', { from: v[last - 1], to: v[last], frames: [last] });
    }

    // ---- the report --------------------------------------------------------------

    function describe(w) {
        const findings = [], channels = [];
        for (const c of w.channels.values()) {
            const v = c.values, n = v.length;
            const out = { name: c.name, kind: typeof c.first, first: c.first, last: v[n - 1], since: c.since, changes: c.changes.length < 1000 ? c.changes.length : c.changed };
            const add = (kind, i, message, more) => {
                const frame = i + c.since;
                const f = { kind, channel: c.name, frame, time: w.times[frame], message, ...more };
                f.frames = (more.frames || [i]).map((k) => k + c.since);
                const by = c.writes.get(frame);
                if (by) f.by = by.at;
                findings.push(f);
            };
            if (v.every((x) => typeof x === 'number')) {
                const good = v.filter(Number.isFinite);
                out.min = good.length ? Math.min(...sparse(good)) : NaN;
                out.max = good.length ? Math.max(...sparse(good)) : NaN;
                out.spark = spark(v);
                const bad = v.findIndex((x) => !Number.isFinite(x));
                if (bad >= 0) add('not-finite', bad, 'becomes ' + v[bad] + (bad ? '; it was ' + show(v[bad - 1]) : ', from the start'), { from: bad ? v[bad - 1] : undefined, to: v[bad] });
                const range = out.max - out.min;
                if (range > 0) {
                    findRunaway(v, add);
                    if (!findings.some((f) => f.channel === c.name && f.kind === 'runaway')) {
                        findChatter(v, range, add);
                        if (!findings.some((f) => f.channel === c.name && f.kind === 'chatter')) findJumps(v, range, add);
                        findStop(v, add);
                    }
                }
            } else if (v.some((x) => typeof x !== typeof c.first)) {
                const i = v.findIndex((x) => typeof x !== typeof c.first);
                add('type', i, 'becomes ' + show(v[i]) + ' (' + typeof v[i] + '); it was ' + show(v[i - 1]) + ' (' + typeof v[i - 1] + ')', { from: v[i - 1], to: v[i] });
            }
            // A state, or a number that takes steps: each change, up to 20.
            if (c.changed && c.changed <= 20) {
                out.steps = c.changes.map(([frame, from, to]) => {
                    const by = c.writes.get(frame);
                    return by ? { frame, from, to, by: by.at } : { frame, from, to };
                });
            }
            if (c.sites) {
                out.writers = [...c.sites].map(([at, count]) => ({ at, count })).sort((a, b) => b.count - a.count);
            }
            channels.push(out);
        }
        findings.sort((a, b) => a.frame - b.frame);
        // What else took a step, or went wrong, as it did.
        for (const f of findings) {
            const near = [];
            for (const c of w.channels.values()) {
                if (c.name === f.channel || c.changed > 20) continue;
                for (const [frame, from, to] of c.changes) if (frame === f.frame || frame === f.frame - 1) near.push(c.name + ' ' + show(from) + ' → ' + show(to));
            }
            for (const o of findings) if (o !== f && (o.frame === f.frame || o.frame === f.frame - 1)) near.push(o.channel + ' ' + o.kind);
            f.alongside = near;
        }
        const frames = w.times.length;
        const seconds = frames > 1 ? (w.times[frames - 1] - w.times[0]) / 1000 : 0;
        return { frames, seconds, findings, channels, text: write(frames, seconds, findings, channels) };
    }

    // Enough of a long list for Math.min's arguments, its extremes kept.
    function sparse(list) {
        if (list.length < 5000) return list;
        let lo = list[0], hi = list[0];
        for (const x of list) { if (x < lo) lo = x; if (x > hi) hi = x; }
        return [lo, hi];
    }

    function write(frames, seconds, findings, channels) {
        const out = [frames + ' frames, ' + seconds.toFixed(2) + ' s; ' + (findings.length ? findings.length + (findings.length > 1 ? ' things' : ' thing') + ' to look at, in the order they came' : 'nothing went wrong')];
        for (const f of findings) {
            out.push('  frame ' + f.frame + '  ' + f.channel + '  ' + f.kind + ': ' + f.message + (f.by ? '\n      written at ' + f.by : '') +
                (f.alongside.length ? '\n      with it: ' + f.alongside.slice(0, 6).join('; ') : ''));
        }
        const width = Math.max(4, ...channels.map((c) => c.name.length));
        for (const c of channels) {
            let line = '  ' + c.name.padEnd(width) + '  ';
            if (!c.changes) line += 'stays ' + show(c.first);
            else if (c.spark && !c.steps) line += c.spark + '  ' + show(c.min) + ' .. ' + show(c.max) + ', ends ' + show(c.last);
            else if (c.steps) line += show(c.first) + c.steps.map((s) => ' → ' + show(s.to) + ' @' + s.frame).join('');
            else line += c.changes + ' changes, ends ' + show(c.last);
            out.push(line);
            for (const s of (c.writers || []).slice(0, 3)) out.push('  ' + ''.padEnd(width) + '    ' + s.count + '× ' + s.at);
        }
        return out.join('\n');
    }

    // ---- watching ------------------------------------------------------------------

    function sampleInto(w, name, value) {
        let c = w.channels.get(name);
        const frame = w.times.length - 1;
        if (!c) {
            if (w.channels.size >= MAX_CHANNELS) return;
            c = { name, since: frame, first: value, values: [], changes: [], changed: 0, writes: new Map(), sites: null };
            w.channels.set(name, c);
        } else if (!Object.is(c.values[c.values.length - 1], value)) {
            c.changed++;
            if (c.changes.length < 1000) c.changes.push([frame, c.values[c.values.length - 1], value]);
        }
        const tapOf = w.taps.get(name);
        if (tapOf) {
            c.sites = tapOf.sites;
            if (tapOf.last) { c.writes.set(frame, tapOf.last); tapOf.last = null; }
        }
        c.values.push(value);
    }

    function takeValue(w, name, value) {
        if (typeof value === 'bigint') value = Number(value);
        if (!isVectorLike(value)) { sampleInto(w, name, typeof value === 'function' ? 'function' : value); return; }
        // A vector, an array or a plain record: each of its numbers, flags and names.
        const keys = typeof value.length === 'number' ? Array.from({ length: Math.min(64, value.length) }, (_, i) => i)
            : Object.keys(value).length ? Object.keys(value) : ['x', 'y', 'z', 'w'].filter((k) => k in value);
        for (const k of keys) {
            const v = value[k];
            if (typeof v === 'number' || typeof v === 'boolean' || typeof v === 'string') sampleInto(w, name + '.' + k, v);
        }
    }

    function sampleAll() {
        const now = g.performance.now();
        for (const w of [...active]) {
            if (w.times.length >= MAX_FRAMES) continue;
            w.times.push(now);
            for (const [name, read] of w.reads) {
                let value;
                try { value = read(); } catch (e) { value = 'threw: ' + (e && e.message); }
                takeValue(w, name, value);
            }
        }
    }

    g.__bro_eye_watch = function (what, setSampler) {
        if (!isVectorLike(what) || Array.isArray(what)) throw new TypeError("bro.eye.watch({ name: () => value, other: [object, 'property'] }): it takes an object of names");
        const w = { times: [], reads: [], channels: new Map(), taps: new Map() };
        const undo = [];
        const release = () => { while (undo.length) undo.pop()(); };
        try {
            for (const name of Object.keys(what)) {
                const src = what[name];
                if (typeof src === 'function') { w.reads.push([name, src]); continue; }
                if (Array.isArray(src) && src.length === 2 && isVectorLike(src[0]) && (typeof src[1] === 'string' || typeof src[1] === 'number')) {
                    const [obj, key] = src;
                    if (!(key in obj)) throw new TypeError("bro.eye.watch: '" + name + "' has no property '" + key + "'");
                    const t = { sites: new Map(), last: null };
                    undo.push(tap(obj, key, name, (at, from, to) => {
                        t.sites.set(at, (t.sites.get(at) || 0) + 1);
                        t.last = { at, from, to };
                    }));
                    w.taps.set(name, t);
                    w.reads.push([name, () => obj[key]]);
                    continue;
                }
                if (isVectorLike(src)) { w.reads.push([name, () => src]); continue; }
                throw new TypeError("bro.eye.watch: '" + name + "' is " + show(src) + ", a value and not where to read one: give () => value, or [object, 'property']");
            }
        } catch (e) { release(); throw e; }
        active.add(w);
        setSampler(sampleAll);
        return {
            report: () => describe(w),
            stop: () => {
                release();
                active.delete(w);
                if (!active.size) setSampler(undefined);
                return describe(w);
            },
        };
    };
})();
