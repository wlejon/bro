// bro.cad.part (docs/cad-api.js): a part as named steps over parameters. Each step
// is a function of the parameters and of the solid so far; which parameters it read
// is seen as it runs, so that a change runs again from the first step it matters to.

(function () {
    const { N, Solid } = globalThis.__bro_cad_js;

    class CadPart {
        constructor(name, params) {
            this.name = name;
            this._params = { ...params };
            this._steps = [];
        }

        // ---- parameters ----

        // The parameters as they are read; `reads` takes down which.
        _reader(reads) {
            const part = this, busy = [];
            const value = (key) => {
                if (!(key in part._params)) throw new RangeError(`CadPart '${part.name}': there is no parameter '${key}'; there are ${Object.keys(part._params).join(', ')}`);
                if (reads) reads.add(key);
                const v = part._params[key];
                if (typeof v !== 'function') return v;
                // One worked out from others.
                if (busy.includes(key)) throw new Error(`CadPart '${part.name}': the parameters ${[...busy, key].join(' -> ')} go round in a circle`);
                busy.push(key);
                try {
                    return v(view);
                } finally {
                    busy.pop();
                }
            };
            const view = new Proxy({}, {
                get: (_, key) => (typeof key === 'string' ? value(key) : undefined),
                has: (_, key) => key in part._params,
                ownKeys: () => Object.keys(part._params),
                getOwnPropertyDescriptor: (_, key) => (key in part._params ? { enumerable: true, configurable: true, value: value(key) } : undefined),
                set: () => { throw new TypeError('CadPart: a step does not change parameters; part.set does'); },
            });
            return view;
        }
        /** The parameters' values, those worked out from others too. */
        get params() {
            return { ...this._reader(null) };
        }
        set(values) {
            const changed = Object.keys(values).filter((k) => values[k] !== this._params[k]);
            Object.assign(this._params, values);
            const i = this._steps.findIndex((s) => s.reads && changed.some((k) => s.reads.has(k)));
            if (i >= 0) this._from(i);
            return this;
        }

        // ---- steps ----

        _from(i) {
            for (const s of this._steps.slice(i)) s.solid = s.reads = s.error = null;
        }
        _at(name) {
            const i = this._steps.findIndex((s) => s.name === name);
            if (i < 0) throw new RangeError(`CadPart '${this.name}': there is no step '${name}'; there are ${this._steps.map((s) => s.name).join(', ')}`);
            return i;
        }
        step(name, make, options) {
            if (typeof name !== 'string' || !name || /[:\s]/.test(name)) throw new TypeError("CadPart.step: a name is needed, without ':' and spaces: faces are tagged by it");
            if (typeof make !== 'function') throw new TypeError('CadPart.step: a function (params, solid) => solid is needed');
            if (this._steps.some((s) => s.name === name)) throw new RangeError(`CadPart '${this.name}': there is a step '${name}' already; use replace`);
            const o = options || {}, at = o.before ? this._at(o.before) : o.after ? this._at(o.after) + 1 : this._steps.length;
            this._steps.splice(at, 0, { name, make, on: true, solid: null, reads: null, error: null });
            this._from(at);
            return this;
        }
        replace(name, make) {
            const i = this._at(name);
            this._steps[i].make = make;
            this._from(i);
            return this;
        }
        remove(name) {
            const i = this._at(name);
            this._steps.splice(i, 1);
            this._from(i);
            return this;
        }
        suppress(name, off) {
            const i = this._at(name);
            this._steps[i].on = off === false;
            this._from(i);
            return this;
        }
        move(name, before) {
            const i = this._at(name), [s] = this._steps.splice(i, 1), to = before ? this._at(before) : this._steps.length;
            this._steps.splice(to, 0, s);
            this._from(Math.min(i, to));
            return this;
        }

        _run(until) {
            let solid = null;
            for (const s of this._steps.slice(0, until)) {
                if (!s.on) continue;
                if (!s.solid) {
                    if (s.error) throw s.error;
                    s.reads = new Set();
                    try {
                        let made = s.make(this._reader(s.reads), solid);
                        if (made && !(made instanceof Solid) && made.solid instanceof Solid) made = made.solid;
                        if (!(made instanceof Solid)) throw new TypeError('it gave no solid');
                        s.solid = N.tagged(made, s.name);
                    } catch (e) {
                        s.error = new Error(`CadPart '${this.name}', step '${s.name}': ${e && e.message ? e.message : e}`);
                        s.error.step = s.name;
                        throw s.error;
                    }
                }
                solid = s.solid;
            }
            return solid;
        }
        /** The part, made again where something changed. */
        get solid() {
            const s = this._run(this._steps.length);
            if (!s) throw new Error(`CadPart '${this.name}': it has no steps`);
            return s;
        }
        /** As it is after a step. */
        after(name) {
            return this._run(this._at(name) + 1);
        }
        /** What each step does and whether it worked; the part is made first. */
        get steps() {
            let failed = null;
            try {
                this._run(this._steps.length);
            } catch (e) {
                failed = e;
            }
            return this._steps.map((s) => ({
                name: s.name, on: s.on, ok: !s.on || !!s.solid, error: s.error && failed ? s.error.message : null, reads: s.reads ? [...s.reads] : [],
                exact: s.solid ? s.solid.exact : null, volume: s.solid ? s.solid.volume : null,
            }));
        }
    }

    globalThis.bro.cad.part = (name, params) => (typeof name === 'string' ? new CadPart(name, params || {}) : new CadPart('part', name || {}));
    globalThis.bro.cad.CadPart = CadPart;
})();
