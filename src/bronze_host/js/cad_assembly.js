// bro.cad.assembly (docs/cad-api.js): parts put together with joints that have a
// range, moved through it, checked for clashes, and handed to bro.dynamics. The last
// of the cad modules.

(function () {
    const { N, RAD, solidOf, direction, dot, cross, sub, add, len, turn, moved, num, isNum } = globalThis.__bro_cad_js;

    // Places: { x, y, z: where the axes go, t: how far the origin does }.
    const STILL = { x: [1, 0, 0], y: [0, 1, 0], z: [0, 0, 1], t: [0, 0, 0] };
    const dir = (m, v) => add(add([m.x[0] * v[0], m.x[1] * v[0], m.x[2] * v[0]], m.y, v[1]), m.z, v[2]);
    const point = (m, v) => add(dir(m, v), m.t);
    const after = (a, b) => ({ x: dir(a, b.x), y: dir(a, b.y), z: dir(a, b.z), t: point(a, b.t) });
    const turnedAbout = (k, a, o) => {
        const m = { x: turn(STILL.x, k, a), y: turn(STILL.y, k, a), z: turn(STILL.z, k, a) };
        return { ...m, t: sub(o, dir({ ...m, t: STILL.t }, o)) };
    };
    const quaternion = (m) => {
        const t = m.x[0] + m.y[1] + m.z[2];
        let q;
        if (t > 0) q = [m.y[2] - m.z[1], m.z[0] - m.x[2], m.x[1] - m.y[0], 1 + t];
        else if (m.x[0] > m.y[1] && m.x[0] > m.z[2]) q = [1 + m.x[0] - m.y[1] - m.z[2], m.x[1] + m.y[0], m.x[2] + m.z[0], m.y[2] - m.z[1]];
        else if (m.y[1] > m.z[2]) q = [m.x[1] + m.y[0], 1 + m.y[1] - m.x[0] - m.z[2], m.y[2] + m.z[1], m.z[0] - m.x[2]];
        else q = [m.x[2] + m.z[0], m.y[2] + m.z[1], 1 + m.z[2] - m.x[0] - m.y[1], m.x[1] - m.y[0]];
        const l = Math.hypot(...q);
        return q.map((v) => v / l);
    };
    const KINDS = { fixed: 'weld', hinge: 'hinge', slider: 'slider', ball: 'ball' };

    class CadAssembly {
        constructor(name) {
            this.name = name || 'assembly';
            this._parts = new Map();
            this._joints = new Map();
        }
        add(name, solid, options) {
            if (this._parts.has(name)) throw new RangeError(`CadAssembly: there is a part '${name}' already`);
            const o = options || {};
            let place = STILL;
            if (o.rotate) place = turnedAbout(direction(o.rotate[0]), o.rotate[1] * RAD, [0, 0, 0]);
            if (o.at) place = { ...place, t: o.at.slice() };
            this._parts.set(name, { name, source: solid, place, color: o.color, density: num(o.density, 1000) });
            return this;
        }
        _part(name) {
            const p = this._parts.get(name);
            if (!p) throw new RangeError(`CadAssembly: there is no part '${name}'; there are ${[...this._parts.keys()].join(', ')}`);
            return p;
        }
        joint(name, options) {
            const o = options || {}, kind = o.kind || 'fixed';
            if (this._joints.has(name)) throw new RangeError(`CadAssembly: there is a joint '${name}' already`);
            if (!KINDS[kind]) throw new RangeError(`CadAssembly.joint: '${kind}' is not one of ${Object.keys(KINDS).join(', ')}`);
            this._part(o.a);
            this._part(o.b);
            if ([...this._joints.values()].some((j) => j.b === o.b)) throw new RangeError(`CadAssembly.joint: '${o.b}' hangs on another joint already; the parts make a tree`);
            for (let p = o.a; p; p = this._above(p)) if (p === o.b) throw new RangeError(`CadAssembly.joint: '${o.b}' would hang on itself`);
            const min = num(o.min, -Infinity), max = num(o.max, Infinity);
            this._joints.set(name, { name, kind, a: o.a, b: o.b, origin: (o.origin || [0, 0, 0]).slice(), axis: direction(o.axis || 'z'), min, max, value: Math.min(Math.max(0, min), max) });
            return this;
        }
        _above(part) {
            for (const j of this._joints.values()) if (j.b === part) return j.a;
            return null;
        }
        get parts() { return [...this._parts.keys()]; }
        get joints() { return [...this._joints.values()].map((j) => ({ ...j, origin: j.origin.slice(), axis: j.axis.slice() })); }
        // Degrees for a hinge, millimetres for a slider.
        set(name, value) {
            const j = this._joints.get(name);
            if (!j) throw new RangeError(`CadAssembly: there is no joint '${name}'`);
            if (j.kind !== 'hinge' && j.kind !== 'slider') throw new TypeError(`CadAssembly.set: a ${j.kind} joint has no value`);
            if (!isNum(value) || value < j.min - 1e-9 || value > j.max + 1e-9) throw new RangeError(`CadAssembly.set: '${name}' goes from ${j.min} to ${j.max}, not to ${value}`);
            j.value = value;
            return this;
        }
        // Where a part is, with what it hangs on moved.
        _place(name) {
            let m = this._part(name).place;
            for (let part = name; part;) {
                const j = [...this._joints.values()].find((k) => k.b === part);
                if (!j) break;
                if (j.kind === 'hinge' && j.value) m = after(turnedAbout(j.axis, j.value * RAD, j.origin), m);
                if (j.kind === 'slider' && j.value) m = after({ ...STILL, t: j.axis.map((v) => v * j.value) }, m);
                part = j.a;
            }
            return m;
        }
        solid(name) {
            const p = this._part(name), m = this._place(name), s = solidOf(p.source);
            return m === STILL ? s : moved(s, m.x, m.y, m.z, m.t);
        }
        /** Every part where it is: { name, solid, color }. */
        placed() {
            return this.parts.map((name) => ({ name, solid: this.solid(name), color: this._part(name).color }));
        }
        // For a STEP file: the parts as they were drawn, each with its place now.
        _nodes() {
            const place = (m) => [...m.x, ...m.y, ...m.z, ...m.t];
            return [{ name: this.name, parent: -1, place: place(STILL), solids: [] }, ...this.parts.map((name) => ({ name, parent: 0, place: place(this._place(name)), solids: [solidOf(this._part(name).source)] }))];
        }

        // ---- checks ----

        clashes(options) {
            const o = options || {}, least = num(o.volume, 1e-3), gap = num(o.clearance, 0), all = this.placed(), out = [];
            const linked = (a, b) => [...this._joints.values()].some((j) => (j.a === a && j.b === b) || (j.a === b && j.b === a));
            for (let i = 0; i < all.length; i++)
                for (let k = i + 1; k < all.length; k++) {
                    const c = N.clash(all[i].solid, all[k].solid), joined = linked(all[i].name, all[k].name);
                    if (c.volume > least) out.push({ a: all[i].name, b: all[k].name, volume: c.volume, center: c.center, distance: 0, joined });
                    else if (gap > 0 && !joined) {
                        const d = N.apart(all[i].solid, all[k].solid);
                        if (d.distance < gap) out.push({ a: all[i].name, b: all[k].name, volume: 0, center: d.a, distance: d.distance, joined });
                    }
                }
            return out;
        }
        /** Through a joint's range, the others as they are: where there are clashes. */
        sweep(name, options) {
            const o = options || {}, j = this._joints.get(name);
            if (!j) throw new RangeError(`CadAssembly: there is no joint '${name}'`);
            const from = num(o.from, j.min), to = num(o.to, j.max), n = Math.max(1, Math.round(num(o.steps, 12))), was = j.value, out = [];
            if (!isNum(from) || !isNum(to)) throw new RangeError(`CadAssembly.sweep: '${name}' has no range; give from and to`);
            try {
                for (let i = 0; i <= n; i++) {
                    this.set(name, from + ((to - from) * i) / n);
                    const c = this.clashes(o);
                    if (c.length) out.push({ value: j.value, clashes: c });
                }
            } finally {
                j.value = was;
            }
            return { ok: !out.length, at: out };
        }
        mass() {
            let mass = 0, c = [0, 0, 0];
            const parts = this.parts.map((name) => {
                const m = this.solid(name).mass(this._part(name).density);
                mass += m.mass;
                c = add(c, m.center, m.mass);
                return { name, mass: m.mass, volume: m.volume, center: m.center };
            });
            return { mass, center: mass ? c.map((v) => v / mass) : c, parts };
        }

        // ---- handed on ----

        /**
         * Bodies and joints in a world of bro.dynamics: metres, the convex hull of each
         * part as its shape (or the boxes given; the box about it when it is too thin
         * for a hull), z up turned to y up unless `up` is 'z'.
         */
        toDynamics(world, options) {
            const o = options || {}, k = num(o.scale, 0.001), bodies = {}, joints = {};
            const lay = o.up === 'z' ? STILL : turnedAbout([1, 0, 0], -Math.PI / 2, [0, 0, 0]);
            const base = { ...lay, t: o.position || [0, 0, 0] };
            const fixed = new Set(o.fixed ? [].concat(o.fixed) : []);
            for (const name of this.parts) {
                const p = this._part(name), s = solidOf(p.source), m = after(lay, this._place(name)), c = s.center;
                // About its centre of mass, which a body turns about.
                const at = point(m, c), position = add(base.t, at, k);
                const kg = s.mass(p.density).mass / 1000, common = { position, rotation: quaternion(m), mass: fixed.has(name) ? 0 : kg, friction: num(o.friction, 0.5), ...((o.bodies && o.bodies[name]) || {}) };
                const boxed = (boxes) => {
                    const vol = boxes.reduce((v, b) => v + b.size[0] * b.size[1] * b.size[2], 0);
                    return world.addCompound({ ...common, parts: boxes.map((b) => ({ center: sub(b.center, c).map((v) => v * k), half: b.size.map((v) => (v * k) / 2), mass: common.mass * ((b.size[0] * b.size[1] * b.size[2]) / vol) })) });
                };
                if (o.boxes && o.boxes[name]) {
                    bodies[name] = boxed(o.boxes[name]);
                } else {
                    const pts = s.mesh({ chord: len(s.bounds.size) / 200 }).positions, hull = new Float32Array(pts.length);
                    for (let i = 0; i < pts.length; i++) hull[i] = (pts[i] - c[i % 3]) * k;
                    try {
                        bodies[name] = world.addHull({ ...common, points: hull });
                    } catch (e) {
                        // The solver makes no hull of what is thinner than some 5 mm, but it does make a box.
                        const { min, max } = s.bounds;
                        bodies[name] = boxed([{ center: min.map((v, i) => (v + max[i]) / 2), size: sub(max, min) }]);
                    }
                }
            }
            for (const j of this._joints.values()) {
                // The joint stands on what it hangs on.
                const above = this._place(j.a), rest = this._part(j.a).place, on = after(lay, after(above, inverse(rest)));
                const spec = { kind: KINDS[j.kind], a: bodies[j.a], b: bodies[j.b], anchor: add(base.t, point(on, j.origin), k), axis: dir(on, j.axis), ...((o.joints && o.joints[j.name]) || {}) };
                const unit = j.kind === 'hinge' ? RAD : k;
                if ((j.kind === 'hinge' || j.kind === 'slider') && (isNum(j.min) || isNum(j.max))) {
                    // Its travel counts from where it is now.
                    spec.lower = isNum(j.min) ? (j.min - j.value) * unit : -1e4;
                    spec.upper = isNum(j.max) ? (j.max - j.value) * unit : 1e4;
                }
                joints[j.name] = world.addJoint(spec);
            }
            return { bodies, joints };
        }
        /** Every part shown in a scene, by name. */
        show(scene, options) {
            const out = {};
            for (const p of this.placed()) out[p.name] = globalThis.bro.cad.show(scene, p.solid, { ...options, ...(p.color ? { color: p.color } : {}) });
            return out;
        }
    }
    const inverse = (m) => {
        const r = { x: [m.x[0], m.y[0], m.z[0]], y: [m.x[1], m.y[1], m.z[1]], z: [m.x[2], m.y[2], m.z[2]], t: [0, 0, 0] };
        const t = dir(r, m.t);
        return { ...r, t: [-t[0], -t[1], -t[2]] };
    };

    globalThis.bro.cad.assembly = (name) => new CadAssembly(name);
    globalThis.bro.cad.CadAssembly = CadAssembly;
    delete globalThis.__bro_cad_js;
})();
