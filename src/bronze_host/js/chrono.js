// chrono.js: bro.chrono, a motion over time drawn as one image a reader can
// judge (weight, rhythm, contacts) plus the numbers behind it. docs/chrono-api.js
// is the contract; docs/chrono.md is how to read the image.
//
// A trace is { title, runs: [run] }; a run is
//   { name, standHeight, standHip,                       m (optional)
//     spine: [bone, ...]                                   the first chain's bones
//     frames: [{ t, segs: [[x0, y0, x1, y1, far], ...] }]  side-view stick figure
//     points: { name: [[t, x, y], ...] }                   tracked points
//     feet:   [{ name, track: [[t, x, y], ...], stance: [[t0, t1], ...] }]
//     curves: { name: { unit, values: [[t, v], ...], guide?: { value, label } } } }
// Side view: x forward along the ground, y up, metres; time in seconds.
(function () {
    'use strict';

    const RUN_COLOURS = ['#1f5fbf', '#e8600c', '#2a9d3a', '#9b3fb5'];
    // Fore feet reds, hind feet greens; left darker, right lighter.
    // Left dark, right light; fore red, middle amber, hind (and a biped's L/R) green.
    const LEG_COLOURS = { LF: '#c0151b', RF: '#f06aa8', LM: '#8a5a00', RM: '#f0b429', LH: '#1d7a2e', RH: '#36c2b4', L: '#1d7a2e', R: '#36c2b4' };
    const MORE_LEGS = ['#8a5a00', '#d9a400', '#5a4a9a', '#9a8ad8'];
    const PT_COLOURS = { head: '#222222', withers: '#1f77b4', hip: '#ff7f0e' };
    const AIR = 'in the air: how far from falling freely';
    const G = 9.81;

    const legColour = (f, k) => LEG_COLOURS[f.name] || MORE_LEGS[k % MORE_LEGS.length];

    // ---- measuring -------------------------------------------------------------

    // Spans where no foot is down, from the run's sample times.
    function flightsOf(run) {
        const out = [], ts = run.frames.map((f) => f.t);
        let start = null;
        for (const t of ts) {
            const down = run.feet.some((f) => f.stance.some(([a, b]) => t >= a && t <= b));
            if (!down && start === null) start = t;
            if (down && start !== null) { out.push([start, t]); start = null; }
        }
        if (start !== null) out.push([start, ts[ts.length - 1]]);
        return out;
    }

    // How far (cm) a foot moved along the ground from touchdown to lift-off.
    function slideOf(foot, a, b) {
        const p = foot.track.filter(([t]) => t >= a && t <= b);
        return p.length > 1 ? Math.abs(p[p.length - 1][1] - p[0][1]) * 100 : 0;
    }

    // The lowest the foot's tracked point is while down in any of a run's
    // stances: its height when planted (the point is a joint, not the sole).
    function groundOf(run) {
        let g = Infinity;
        for (const f of run.feet) for (const [t, , y] of f.track) if (f.stance.some(([a, b]) => t >= a && t <= b)) g = Math.min(g, y);
        return Number.isFinite(g) ? g : 0;
    }

    // A stance, measured: its slide; `lift`, the closest its foot came to the
    // ground while counted down (cm above the run's planted height: a foot that
    // never got near it carried nothing); whether the window cut it; whether it
    // is a single sample (a touch, not a stance).
    function stanceOf(run, foot, a, b, ground) {
        const ts = run.frames, t0 = ts[0].t, t1 = ts[ts.length - 1].t, dt = ts.length > 1 ? ts[1].t - ts[0].t : 0;
        let lift = Infinity;
        for (const [t, , y] of foot.track) if (t >= a && t <= b) lift = Math.min(lift, (y - ground) * 100);
        return { t0: a, t1: b, slide: slideOf(foot, a, b), lift: Number.isFinite(lift) ? lift : 0, cut: a <= t0 + dt / 2 || b >= t1 - dt / 2, touch: b - a < dt / 2 };
    }
    const AIRBORNE_FOOT = 2;   // cm: counted down but never within this of where feet plant: not on the ground

    // "body": the trunk's middle, halfway from hip to withers, when there is no
    // point of that name. A trunk turning about its middle moves its ends with
    // the turn: the hip sinks as fores lift the body and the withers as hinds do,
    // so only the middle shows what the legs push.
    function pointOf(run, point) {
        const name = point || defaultPoint(run);
        if (run.points[name]) return run.points[name];
        const h = run.points.hip, w = run.points.withers;
        if (name !== 'body' || !h || !w) return undefined;
        return h.map((q, j) => [q[0], (q[1] + w[j][1]) / 2, (q[2] + w[j][2]) / 2]);
    }
    function defaultPoint(run) { return run.points.body || (run.points.hip && run.points.withers) ? 'body' : 'hip'; }

    // A point's vertical acceleration (g) by central differences of its height.
    function accelerationOf(run, point) {
        const p = pointOf(run, point);
        if (!p || p.length < 3) return [];
        const out = [];
        for (let j = 1; j + 1 < p.length; j++) {
            const dt = (p[j + 1][0] - p[j - 1][0]) / 2;
            out.push([p[j][0], (p[j + 1][2] - 2 * p[j][2] + p[j - 1][2]) / (dt * dt) / G]);
        }
        return out;
    }

    function addAcceleration(run, point) {
        const name = point || defaultPoint(run);
        run.curves[`${name} vertical acceleration`] = {
            unit: 'g', values: accelerationOf(run, name),
            guide: { value: -1, label: '-1 g: falling freely (dashed, in flight)' },
        };
        return run;
    }

    // A guide's lane, airborne only: how far the curve is from its guide.
    // A flight's samples whose differences reach only airborne samples: not its
    // first (a) nor its last (just before b, the first down), whose central
    // differences straddle a lift-off or a touchdown.
    function airOf(curve, flights) {
        const v = curve.values, dt = v.length > 1 ? (v[v.length - 1][0] - v[0][0]) / (v.length - 1) : 0;
        return {
            unit: curve.unit, derived: true,
            note: 'above 0: falls slower than free fall (floats; something holds it up); below 0: pulled down harder',
            values: curve.values.map(([t, v]) => [t, flights.some(([a, b]) => t > a + dt / 2 && t < b - 1.5 * dt) ? v - curve.guide.value : NaN]),
        };
    }

    const stats = (values) => {
        const v = values.map((x) => x[1]).filter(Number.isFinite);
        if (!v.length) return null;
        let min = Infinity, max = -Infinity, sum = 0;
        for (const x of v) { if (x < min) min = x; if (x > max) max = x; sum += x; }
        return { min, max, mean: sum / v.length };
    };

    // The order feet come down in over one stride, from the first touchdown in
    // the window: "RH LH LF RF"; feet down within a sample of each other
    // together, "LF+RH".
    function orderOf(feet, t0, dt) {
        const downs = [];
        for (const f of feet) for (const s of f.stances) if (s.t0 > t0 + dt / 2 && !s.touch) downs.push([s.t0, f.name]);
        downs.sort((a, b) => a[0] - b[0]);
        const seen = new Set(), groups = [];
        for (const [t, name] of downs) {
            if (seen.has(name)) break;
            seen.add(name);
            const last = groups[groups.length - 1];
            if (last && t - last.t <= dt * 1.5) last.names.push(name); else groups.push({ t, names: [name] });
        }
        return groups.length ? { from: groups[0].t, order: groups.map((gr) => gr.names.join('+')).join(' ') } : null;
    }

    // How fast it goes (m/s, the hip's way along the ground over the take) and
    // its stride: the mean time between one foot's touchdowns, and the ground
    // covered in it.
    function paceOf(r, feet, dt) {
        const h = r.points.hip || r.points.withers;
        if (!h || h.length < 2) return null;
        const dur = h[h.length - 1][0] - h[0][0];
        const speed = dur > 0 ? Math.abs(h[h.length - 1][1] - h[0][1]) / dur : 0;
        const gaps = [];
        for (const f of feet) {
            const t0s = f.stances.filter((s) => !s.touch && s.t0 > r.frames[0].t + dt / 2).map((s) => s.t0);
            for (let j = 1; j < t0s.length; j++) gaps.push(t0s[j] - t0s[j - 1]);
        }
        const stride = gaps.length ? gaps.reduce((a, b) => a + b, 0) / gaps.length : null;
        return { speed, stride, strideLength: stride === null ? null : speed * stride };
    }

    function measure(trace) {
        return {
            title: trace.title || 'motion',
            runs: trace.runs.map((r) => {
                const flights = flightsOf(r), dur = r.frames[r.frames.length - 1].t, ground = groundOf(r);
                const curves = {};
                for (const name of Object.keys(r.curves)) {
                    const c = r.curves[name], s = stats(c.values);
                    if (s) curves[name] = Object.assign({ unit: c.unit }, s);
                    if (c.guide) {
                        const a = stats(airOf(c, flights).values);
                        if (a) curves[`${AIR} (${c.guide.value} ${c.unit})`] = Object.assign({ unit: c.unit }, a);
                    }
                }
                const feet = r.feet.map((f) => ({
                    name: f.name,
                    down: f.stance.reduce((s, [a, b]) => s + b - a, 0) / dur,
                    stances: f.stance.map(([a, b]) => stanceOf(r, f, a, b, ground)),
                }));
                const dt = r.frames.length > 1 ? r.frames[1].t - r.frames[0].t : 0;
                return {
                    name: r.name, duration: dur, samples: r.frames.length, flights,
                    airborne: flights.reduce((s, [a, b]) => s + b - a, 0) / dur,
                    feet, footfallOrder: orderOf(feet, r.frames[0].t, dt), pace: paceOf(r, feet, dt),
                    curves,
                };
            }),
        };
    }

    function paceText(p) {
        return `going ${p.speed.toFixed(1)} m/s` + (p.stride ? `, a stride every ${p.stride.toFixed(2)} s (${(1 / p.stride).toFixed(1)} a second) covering ${p.strideLength.toFixed(1)} m` : '');
    }

    function describe(m) {
        const lines = [];
        for (const r of m.runs) {
            lines.push(`${r.name}: ${r.samples} samples over ${r.duration.toFixed(2)} s`);
            if (r.pace) lines.push(`  ${paceText(r.pace)}`);
            lines.push(r.flights.length
                ? `  airborne ${(100 * r.airborne).toFixed(0)}% of the time, in ${r.flights.length} flights: ${r.flights.map(([a, b]) => `${a.toFixed(3)}-${b.toFixed(3)}`).join(', ')} s`
                : '  never airborne: some foot is always down');
            if (r.footfallOrder) lines.push(`  feet come down in the order ${r.footfallOrder.order} (from ${r.footfallOrder.from.toFixed(3)} s)`);
            for (const f of r.feet) {
                const one = (s) => {
                    let d = `${s.t0.toFixed(3)}-${s.t1.toFixed(3)} s ` + (s.touch ? 'a single-sample touch' : `slides ${s.slide.toFixed(1)} cm`);
                    if (s.lift > AIRBORNE_FOOT) d += `, never within ${s.lift.toFixed(1)} cm of the ground while counted down`;
                    if (s.cut) d += ' (cut by the window)';
                    return d;
                };
                lines.push(`  ${f.name}: down ${(100 * f.down).toFixed(0)}%; stances ${f.stances.length ? f.stances.map(one).join('; ') : 'none'}`);
            }
            for (const name of Object.keys(r.curves)) {
                const c = r.curves[name];
                lines.push(`  ${name}: ${c.min.toFixed(2)} .. ${c.max.toFixed(2)} ${c.unit} (swing ${(c.max - c.min).toFixed(2)}, mean ${c.mean.toFixed(2)})`);
            }
        }
        return lines.join('\n');
    }

    // ---- recording a creature -------------------------------------------------

    // Samples a bro.creature Creature as it is posed, into a run. Bones are named
    // as the creature's rig names them; the side view follows beside it (below),
    // and each frame also holds the moment from above.
    function recorder(creature, o) {
        if (!creature || typeof creature.boneWorld !== 'function') throw new TypeError('bro.chrono.recorder: a Creature is required');
        o = o || {};
        const pts = o.points || { head: 'head', withers: 'chest', hip: 'pelvis' };
        const legs = o.legs || [];
        const chains = o.chains || [];
        const yaw = creature.yaw || 0, fx = Math.sin(yaw), fz = Math.cos(yaw);
        const bone = (n) => {
            const m = creature.boneWorld(n);
            if (!m) throw new RangeError(`bro.chrono.recorder: no bone ${n}`);
            return m;
        };
        const x0 = creature.x * fx + creature.z * fz, l0 = creature.x * fz - creature.z * fx;
        // The side view follows it, as a camera tracking alongside would: each
        // sample looks along the way it faces then, and lays its travel out as
        // the distance its root has gone over the ground (its path unrolled),
        // so a turn neither foreshortens it nor slows it in this view.
        const view = { hx: fx, hz: fz, rx: creature.x, rz: creature.z, s: 0 };
        const follow = () => {
            const y = creature.yaw || 0, rx = creature.x, rz = creature.z;
            view.s += Math.hypot(rx - view.rx, rz - view.rz);
            Object.assign(view, { hx: Math.sin(y), hz: Math.cos(y), rx, rz });
        };
        const side = (n) => { const m = bone(n); return [view.s + (m[12] - view.rx) * view.hx + (m[14] - view.rz) * view.hz, m[13]]; };
        // From above: along the way it first faced, and across it (+ = to its
        // left as it first faced).
        const above = (n) => { const m = bone(n); return [m[12] * fx + m[14] * fz - x0, m[12] * fz - m[14] * fx - l0]; };
        const standWithers = pts.withers ? bone(pts.withers)[13] : undefined;
        const standHip = pts.hip ? bone(pts.hip)[13] : undefined;
        // The back's bend at its middle bone: the turn from hip→middle to
        // middle→shoulders, + = arched (rounded up), from standing.
        const spine = o.spine === undefined ? ['pelvis', 'loin', 'chest'] : o.spine;
        const hasSpine = !!spine && spine.every((n) => creature.boneWorld(n));
        const bendNow = () => {
            const [p, l, c] = spine.map(side);
            return (Math.atan2(l[1] - p[1], l[0] - p[0]) - Math.atan2(c[1] - l[1], c[0] - l[0])) * 180 / Math.PI;
        };
        const standBend = hasSpine ? bendNow() : 0;
        const run = {
            name: o.name || 'take', standHeight: standWithers, standHip, spine: (chains[0] || []).slice(),
            frames: [], points: {}, feet: legs.map((l) => ({ name: l.name, track: [], stance: [] })), curves: {},
        };
        for (const k of Object.keys(pts)) run.points[k] = [];
        const curve = (name, unit) => (run.curves[name] = run.curves[name] || { unit, values: [] }).values;
        const down = legs.map(() => null);
        let lastT = null;
        return {
            sample(t) {
                follow();
                const segs = [];
                const chain = (names, far) => { for (let j = 1; j < names.length; j++) segs.push([...side(names[j - 1]), ...side(names[j]), far ? 1 : 0]); };
                for (const c of chains) chain(c, false);
                for (const l of legs) chain(l.chain, l.far);
                // From above: the first chain's bones (the spine) and each foot.
                const top = { spine: (chains[0] || []).map(above), feet: legs.map((l) => above(l.chain[l.chain.length - 1])) };
                // From behind, as the side view follows it: across the way it
                // faces now (+ = its left, from its root) and height.
                const behind = (n) => { const m = bone(n); return [(m[12] - view.rx) * view.hz - (m[14] - view.rz) * view.hx, m[13]]; };
                const back = { spine: (chains[0] || []).map(behind), feet: legs.map((l) => behind(l.chain[l.chain.length - 1])) };
                run.frames.push({ t, segs, top, back });
                for (const k of Object.keys(pts)) run.points[k].push([t, ...side(pts[k])]);
                legs.forEach((l, k) => {
                    // (At its toe, where the leg gives one, turning with its foot's bone.)
                    const m = bone(l.chain[l.chain.length - 1]), o = l.toe || [0, 0, 0];
                    const wx = m[12] + m[0] * o[0] + m[4] * o[1] + m[8] * o[2], wy = m[13] + m[1] * o[0] + m[5] * o[1] + m[9] * o[2], wz = m[14] + m[2] * o[0] + m[6] * o[1] + m[10] * o[2];
                    run.feet[k].track.push([t, view.s + (wx - view.rx) * view.hx + (wz - view.rz) * view.hz, wy]);
                    const st = !creature.feet[l.foot].lifted;
                    if (st && down[k] === null) down[k] = t;
                    // A stance runs to the last sample its foot is down.
                    if (!st && down[k] !== null) { run.feet[k].stance.push([down[k], lastT]); down[k] = null; }
                });
                if (pts.withers) curve('withers height above standing', 'cm').push([t, 100 * (bone(pts.withers)[13] - standWithers)]);
                if (pts.hip) curve('hip height above standing', 'cm').push([t, 100 * (bone(pts.hip)[13] - standHip)]);
                if (pts.head && pts.withers) curve('head above withers', 'cm').push([t, 100 * (bone(pts.head)[13] - bone(pts.withers)[13])]);
                if (pts.hip && pts.withers) {
                    const a = side(pts.hip), b = side(pts.withers);
                    curve('body pitch, nose up', 'deg').push([t, Math.atan2(b[1] - a[1], b[0] - a[0]) * 180 / Math.PI]);
                }
                if (hasSpine) curve('back bend from standing, arched up', 'deg').push([t, bendNow() - standBend]);
                if (typeof creature.bob === 'number') curve("rig: gait's rise and fall (bob)", 'cm').push([t, 100 * creature.bob]);
                if (typeof creature.dipped === 'number') curve('rig: let down for its feet to reach (dipped)', 'cm').push([t, -100 * creature.dipped]);
                lastT = t;
                return this;
            },
            run() {
                const out = JSON.parse(JSON.stringify(run));
                out.feet.forEach((f, k) => { if (down[k] !== null) f.stance.push([down[k], lastT]); });
                if (pts.hip && out.points.hip.length > 2) addAcceleration(out);
                return out;
            },
        };
    }

    // ---- drawing ---------------------------------------------------------------

    function niceStep(x) {
        const p = Math.pow(10, Math.floor(Math.log10(x))), n = x / p;
        return (n < 1.5 ? 1 : n < 3.5 ? 2 : n < 7.5 ? 5 : 10) * p;
    }
    const fmt = (v) => (Math.abs(v) >= 10 ? v.toFixed(0) : Math.abs(v) >= 1 ? v.toFixed(1) : v.toFixed(2));

    function sameCurves(cs) {
        if (cs.some((c) => !c)) return false;
        const key = (t) => Math.round(t * 1e4);
        const m0 = new Map(cs[0].values.map(([t, v]) => [key(t), v]));
        let shared = 0;
        for (const c of cs.slice(1)) for (const [t, v] of c.values) {
            if (!m0.has(key(t))) continue;
            const u = m0.get(key(t));
            if (Number.isNaN(u) && Number.isNaN(v)) continue;
            if (!(Math.abs(u - v) < 1e-6)) return false;
            shared++;
        }
        return shared > 10;
    }

    function render(trace, opts) {
        opts = opts || {};
        if (!trace || !Array.isArray(trace.runs) || !trace.runs.length) throw new TypeError('bro.chrono.render: trace.runs must be a non-empty array');
        const doc = globalThis.document;
        if (!doc) throw new Error('bro.chrono.render: needs a document (a page or bro-headless)');
        const W = opts.width || 1600, pad = 20;
        // Each run's side view measured from where it starts, so takes recorded
        // apart (far along the ground from one another) still share the view.
        const runs = trace.runs.map((r) => {
            if (!r.frames || !r.frames.length) throw new RangeError(`bro.chrono.render: run ${r.name} has no frames`);
            let x0 = Infinity;
            for (const s of r.frames[0].segs) x0 = Math.min(x0, s[0], s[2]);
            if (!Number.isFinite(x0)) x0 = 0;
            const mv = (p) => [p[0], p[1] - x0, p[2]];
            const points = {};
            for (const k of Object.keys(r.points)) points[k] = r.points[k].map(mv);
            return Object.assign({}, r, {
                curves: Object.assign({}, r.curves), points,
                frames: r.frames.map((f) => ({ t: f.t, segs: f.segs.map((s) => [s[0] - x0, s[1], s[2] - x0, s[3], s[4]]) })),
                feet: r.feet.map((f) => Object.assign({}, f, { track: f.track.map(mv) })),
            });
        });
        const measured = measure(trace);
        const flights = runs.map(flightsOf);
        runs.forEach((r, ri) => {
            for (const name of Object.keys(r.curves)) {
                const c = r.curves[name];
                if (c.guide && !c.derived) r.curves[`${AIR} (${c.guide.value} ${c.unit})`] = airOf(c, flights[ri]);
            }
        });
        const tMax = Math.max(...runs.map((r) => r.frames[r.frames.length - 1].t));
        const sampleDt = runs[0].frames.length > 1 ? runs[0].frames[1].t - runs[0].frames[0].t : 1 / 60;
        const dotDt = opts.dotDt || 1 / 60;
        const onDot = (t) => Math.abs(t / dotDt - Math.round(t / dotDt)) < 1e-6 + sampleDt / dotDt / 2;
        const sideH = opts.sideHeight || 300, fallRowH = 18, curveH = 130;
        // Each derived lane right under the curve it comes from.
        const curveNames = [];
        for (const n of new Set(runs.flatMap((r) => Object.keys(r.curves)))) {
            if (runs.some((r) => r.curves[n] && r.curves[n].derived)) continue;
            curveNames.push(n);
            const withGuide = runs.find((r) => r.curves[n] && r.curves[n].guide);
            if (withGuide) curveNames.push(`${AIR} (${withGuide.curves[n].guide.value} ${withGuide.curves[n].unit})`);
        }
        const maxFeet = Math.max(...runs.map((r) => r.feet.length));
        const H = 50 + runs.length * (sideH + 40) + runs.length * (maxFeet * fallRowH + 50) + curveNames.length * (curveH + 34) + 120;
        const cv = doc.createElement('canvas');
        cv.width = W; cv.height = H;
        const g = cv.getContext('2d');
        g.fillStyle = '#fff'; g.fillRect(0, 0, W, H);
        const text = (s, x, y, o) => {
            o = o || {};
            g.fillStyle = o.colour || '#000';
            g.font = `${o.bold ? 'bold ' : ''}${o.size || 14}px sans-serif`;
            g.textAlign = o.align || 'left'; g.fillText(s, x, y); g.textAlign = 'left';
        };
        const line = (x0, y0, x1, y1) => { g.beginPath(); g.moveTo(x0, y0); g.lineTo(x1, y1); g.stroke(); };
        text(trace.title || 'motion', pad, 30, { size: 20, bold: true });
        let y = 50;
        const tx0 = pad + 120, tx1 = W - pad, tX = (t) => tx0 + (t / tMax) * (tx1 - tx0);
        const timeLabels = (yy, size, colour) => {
            const ts = niceStep(tMax / 8);
            for (let t = 0; t <= tMax + 1e-9; t += ts) text(`${fmt(t)} s`, tX(t), yy, { size, colour, align: 'center' });
        };

        // 1. Side view per run: figures spread along the ground as it goes, each
        // tagged with its time; trails with a dot every dotDt; feet big while down.
        const extent = (r) => {
            let xmin = Infinity, xmax = -Infinity, ymax = 0.01;
            for (const f of r.frames) for (const s of f.segs) {
                xmin = Math.min(xmin, s[0], s[2]); xmax = Math.max(xmax, s[0], s[2]); ymax = Math.max(ymax, s[1], s[3]);
            }
            return { xmin, xmax, ymax };
        };
        const all = runs.map(extent);
        const shared = { xmin: Math.min(...all.map((e) => e.xmin)), xmax: Math.max(...all.map((e) => e.xmax)), ymax: Math.max(...all.map((e) => e.ymax)) };
        runs.forEach((r, ri) => {
            const e = opts.ownSize ? all[ri] : shared;
            const scale = Math.min((W - 2 * pad) / Math.max(1e-6, e.xmax - e.xmin), (sideH - 64) / e.ymax);
            const ox = pad - e.xmin * scale, gy = y + sideH - 20;
            const P = (x, yy) => [ox + x * scale, gy - yy * scale];
            text(`${r.name}: side view as it goes${opts.ownSize ? ' (drawn to its own size)' : ''}`, pad, y + 14, { bold: true, colour: RUN_COLOURS[ri % 4] });
            const pace = measured.runs[ri].pace;
            if (pace) text(paceText(pace), W - pad, y + 14, { size: 12, bold: true, align: 'right', colour: '#222' });
            text(`a dot every ${Math.round(1000 * dotDt)} ms (spacing = speed); feet: big dots while down; far legs faint`, pad + 520, y + 14, { size: 12, colour: '#555' });
            g.strokeStyle = '#888'; g.lineWidth = 1; line(pad, gy + 0.5, W - pad, gy + 0.5);
            const m = scale, mx = W - pad - m - 34;
            g.strokeStyle = '#000'; g.lineWidth = 2;
            line(mx, gy + 12, mx + m, gy + 12); line(mx, gy + 8, mx, gy + 16); line(mx + m, gy + 8, mx + m, gy + 16);
            text('1 m', mx + m + 6, gy + 16, { size: 11 });
            [[r.standHeight, PT_COLOURS.withers, 'withers standing'], [r.standHip, PT_COLOURS.hip, 'hip standing']].forEach(([h, colour, label], k) => {
                if (!(h > 0)) return;
                g.strokeStyle = colour + '88'; g.lineWidth = 1; g.setLineDash([6, 6]);
                const sy = P(0, h)[1]; line(pad, sy, W - pad, sy); g.setLineDash([]);
                text(label, W - pad - 4 - k * 110, sy - 4, { size: 11, colour, align: 'right' });
            });
            const span = (f) => { let a = Infinity, b = -Infinity; for (const s of f.segs) { a = Math.min(a, s[0], s[2]); b = Math.max(b, s[0], s[2]); } return [a, b]; };
            const s0 = span(r.frames[0]), figLen = s0[1] - s0[0];
            let lastX = -Infinity;
            for (const f of r.frames) {
                if (!f.segs.length) continue;
                const x = span(f)[0];
                if (x < lastX + (opts.figureGap || 0.75) * figLen) continue;
                lastX = x;
                g.lineWidth = 2;
                for (const s of f.segs) { g.strokeStyle = s[4] ? 'rgba(0,0,0,0.13)' : 'rgba(0,0,0,0.42)'; line(...P(s[0], s[1]), ...P(s[2], s[3])); }
                let top = Infinity;
                for (const s of f.segs) top = Math.min(top, P(s[0], s[1])[1], P(s[2], s[3])[1]);
                text(`t=${f.t.toFixed(2)}`, P(x, 0)[0], Math.max(y + 32, top - 6), { size: 10, colour: '#777' });
            }
            for (const name of Object.keys(r.points)) {
                const pts = r.points[name];
                g.strokeStyle = PT_COLOURS[name] || '#555'; g.fillStyle = g.strokeStyle; g.lineWidth = 1.5;
                g.beginPath(); pts.forEach(([, x, yy], k) => { const p = P(x, yy); if (k) g.lineTo(...p); else g.moveTo(...p); }); g.stroke();
                for (const [t, x, yy] of pts) { if (!onDot(t)) continue; const p = P(x, yy); g.beginPath(); g.arc(p[0], p[1], 2.2, 0, 7); g.fill(); }
            }
            r.feet.forEach((f, k) => {
                const colour = legColour(f, k);
                g.strokeStyle = colour + '70'; g.lineWidth = 1;
                g.beginPath(); f.track.forEach(([, x, yy], j) => { const p = P(x, yy); if (j) g.lineTo(...p); else g.moveTo(...p); }); g.stroke();
                g.fillStyle = colour;
                for (const [t, x, yy] of f.track) {
                    if (!f.stance.some(([a, b]) => t >= a && t <= b)) continue;
                    const p = P(x, yy); g.beginPath(); g.arc(p[0], p[1], 4, 0, 7); g.fill();
                }
            });
            y += sideH + 40;
        });

        // 2. Footfalls: a bar per leg while its foot is down, with how far it slid.
        runs.forEach((r, ri) => {
            const order = measured.runs[ri].footfallOrder;
            text(`${r.name}: footfalls`, pad, y + 14, { bold: true, colour: RUN_COLOURS[ri % 4] });
            if (order) text(`feet come down: ${order.order}`, W - pad, y + 14, { size: 12, bold: true, align: 'right', colour: '#222' });
            text('bar = foot down; "slides" = how far the foot moved along the ground from touchdown to lift-off; grey = every foot off the ground; jagged end = cut by the window; outlined = counted down but off the ground', pad + 150, y + 14, { size: 12, colour: '#555' });
            const top = y + 26, h = r.feet.length * fallRowH;
            g.fillStyle = '#e0e0e0';
            for (const [a, b] of flights[ri]) g.fillRect(tX(a), top, Math.max(1, tX(b) - tX(a)), h);
            const runEnd = r.frames[r.frames.length - 1].t;
            r.feet.forEach((f, k) => {
                const yy = top + k * fallRowH, colour = legColour(f, k);
                text(f.name, pad + 80, yy + 13, { size: 13, align: 'right', bold: true, colour });
                measured.runs[ri].feet[k].stances.forEach((s) => {
                    const x0 = tX(s.t0), w = Math.max(3, tX(s.t1) - x0), up = s.lift > AIRBORNE_FOOT;
                    if (up) {
                        // Counted down while its foot is off the ground: an outline, not a bar.
                        g.strokeStyle = colour; g.lineWidth = 2; g.setLineDash([4, 2]);
                        g.strokeRect(x0 + 1, yy + 4, w - 2, fallRowH - 8); g.setLineDash([]);
                    } else { g.fillStyle = colour; g.fillRect(x0, yy + 3, w, fallRowH - 6); }
                    const label = s.touch ? 'touch' : s.cut ? 'cut' : up ? `never within ${s.lift.toFixed(0)} cm of the ground` : `slides ${s.slide.toFixed(1)} cm`;
                    if (w > 80) text(label, x0 + 6, yy + 12, { size: 11, colour: up ? colour : '#fff', bold: true });
                    else if (s.touch || up) text(label, x0 + w + 3, yy + 12, { size: 10, colour, bold: true });
                    g.fillStyle = '#fff';
                    for (const [cut, x, dir] of [[s.cut && s.t0 <= sampleDt / 2, x0, 4], [s.cut && s.t1 >= runEnd - sampleDt / 2, x0 + w, -4]]) {
                        if (!cut) continue;
                        for (let j = 0; j < 3; j++) { g.beginPath(); g.moveTo(x, yy + 3 + 4 * j); g.lineTo(x + dir, yy + 5 + 4 * j); g.lineTo(x, yy + 7 + 4 * j); g.fill(); }
                    }
                });
            });
            g.fillStyle = '#000';
            for (const fr of r.frames) if (onDot(fr.t)) g.fillRect(Math.round(tX(fr.t)), top - 4, 1, 3);
            timeLabels(top + h + 12, 10, '#555');
            y = top + h + 22;
        });

        // 3. Curves: one lane each, runs overlaid on one axis; the first drawn
        // wide and pale under the others, so identical lines both show.
        for (const name of curveNames) {
            const cs = runs.map((r) => r.curves[name]);
            const c0 = cs.find(Boolean), guide = c0.guide;
            const vals = cs.flatMap((c) => (c ? c.values : []).map((v) => v[1])).filter(Number.isFinite);
            let lo, hi;
            if (!vals.length) { lo = -1; hi = 1; }
            else if (guide || c0.derived) {
                // Scaled to most of the values (5th..95th percentile): a few
                // spikes don't flatten it; the clipped are marked with their value.
                const s = vals.slice().sort((a, b) => a - b), q = (p) => s[Math.min(s.length - 1, Math.max(0, Math.round(p * (s.length - 1))))];
                lo = Math.min(q(0.05), guide ? guide.value : 0, 0); hi = Math.max(q(0.95), 0);
            } else {
                lo = Math.min(...vals); hi = Math.max(...vals);
            }
            // Offsets from a guide span at least ±0.5 of their unit: small looks small.
            if (c0.derived) { lo = Math.min(lo, -0.5); hi = Math.max(hi, 0.5); }
            // Any lane spans at least one of its units, so a curve that barely
            // moves (a rig part at rest, 1e-7 cm) draws flat, not magnified.
            if (hi - lo < 1) { const m = (hi + lo) / 2; lo = m - 0.5; hi = m + 0.5; }
            const mg = (hi - lo) * 0.1; lo -= mg; hi += mg;
            const title = `${name} (${c0.unit})`;
            text(title, pad, y + 14, { bold: true });
            if (c0.note) { g.font = 'bold 14px sans-serif'; text(c0.note, pad + g.measureText(title).width + 28, y + 14, { size: 12, colour: '#555' }); }
            const top = y + 24, Y = (v) => top + curveH - ((Math.min(hi, Math.max(lo, v)) - lo) / (hi - lo)) * curveH;
            runs.forEach((r, ri) => {
                g.fillStyle = RUN_COLOURS[ri % 4] + '30';
                const h = curveH / runs.length;
                for (const [a, b] of flights[ri]) g.fillRect(tX(a), top + ri * h, Math.max(1, tX(b) - tX(a)), h);
            });
            // What the lane says about itself, at the right of its title row (out of the curves' way).
            const right = [];
            if (guide) {
                const avgs = runs.map((r) => { const s = r.curves[name] && stats(r.curves[name].values); return `${r.name} ${s ? s.mean.toFixed(2) : '-'}`; });
                right.push(`dashed: ${guide.label.replace(/ \(dashed, in flight\)$/, '')}, in flight`, `average (about 0 when right): ${avgs.join(', ')} ${c0.unit}`);
            }
            if (runs.length > 1 && sameCurves(cs)) right.push('identical in every take');
            if (right.length) text(right.join('   ·   '), W - pad, y + 14, { size: 12, bold: right[right.length - 1] === 'identical in every take', align: 'right', colour: '#222' });
            const step = niceStep((hi - lo) / 4);
            // As many decimals as the step needs, so no two labels read the same.
            const dp = Math.max(0, Math.ceil(-Math.log10(step) - 1e-9));
            for (let v = Math.ceil(lo / step) * step; v <= hi; v += step) {
                g.strokeStyle = Math.abs(v) < step / 1000 ? '#777' : '#ddd'; g.lineWidth = 1;
                line(tx0, Math.round(Y(v)) + 0.5, tx1, Math.round(Y(v)) + 0.5);
                text(Math.abs(v) < step / 1000 ? '0' : v.toFixed(dp), tx0 - 6, Y(v) + 4, { size: 11, colour: '#555', align: 'right' });
            }
            if (guide) runs.forEach((r, ri) => {
                g.strokeStyle = '#000'; g.lineWidth = 2.5; g.setLineDash([6, 3]);
                for (const [a, b] of flights[ri]) line(tX(a), Y(guide.value), tX(b), Y(guide.value));
                g.setLineDash([]);
            });
            const marks = [];
            runs.forEach((r, ri) => {
                const c = r.curves[name]; if (!c) return;
                const colour = RUN_COLOURS[ri % 4], wide = ri === 0 && runs.length > 1;
                g.strokeStyle = wide ? colour + '99' : colour; g.lineWidth = wide ? 5 : 2;
                g.beginPath(); let pen = false;
                for (const [t, v] of c.values) {
                    if (!Number.isFinite(v)) { pen = false; continue; }
                    if (pen) g.lineTo(tX(t), Y(v)); else g.moveTo(tX(t), Y(v));
                    pen = true;
                }
                g.stroke();
                g.fillStyle = colour;
                // A run of clipped samples (one side, gaps under 20 ms) is one mark,
                // at its extreme and labelled with it.
                let ex = null;
                for (const [t, v] of c.values) {
                    if (!Number.isFinite(v)) continue;
                    if (v > hi || v < lo) {
                        const up = v > hi;
                        if (ex && ex.up === up && t - ex.last < 0.02) { ex.last = t; if (up ? v > ex.v : v < ex.v) { ex.t = t; ex.v = v; } }
                        else { ex = { up, t, v, last: t, ri, colour }; marks.push(ex); }
                    } else if (onDot(t)) { g.beginPath(); g.arc(tX(t), Y(v), 1.8, 0, 7); g.fill(); }
                }
            });
            // Drawn after every take's curve, so no curve covers a label.
            for (const { up, t, v, ri, colour } of marks) {
                const yy = up ? top : top + curveH;
                g.fillStyle = colour;
                g.beginPath(); g.moveTo(tX(t) - 5, yy + (up ? 8 : -8)); g.lineTo(tX(t) + 5, yy + (up ? 8 : -8)); g.lineTo(tX(t), yy); g.fill();
                // On a white patch, clear of the triangle, so its sign reads.
                const label = `${v > 0 ? '+' : '−'}${fmt(Math.abs(v))}`, ly = yy + (up ? 9 + 11 * ri : -2 - 11 * ri);
                g.font = 'bold 10px sans-serif';
                g.fillStyle = 'rgba(255,255,255,0.9)'; g.fillRect(tX(t) + 7, ly - 9, g.measureText(label).width + 3, 11);
                text(label, tX(t) + 8, ly, { size: 10, colour, bold: true });
            }
            y = top + curveH + 10;
        }
        g.strokeStyle = '#000'; g.lineWidth = 1; line(tx0, y, tx1, y);
        { const ts = niceStep(tMax / 8); g.fillStyle = '#000'; for (let t = 0; t <= tMax + 1e-9; t += ts) g.fillRect(Math.round(tX(t)), y, 1, 6); }
        timeLabels(y + 20, 12, '#000');
        if (runs.length > 1) {
            // A swatch drawn as its lines are (the first wide and pale), then its name.
            let lx = tx0;
            runs.forEach((r, ri) => {
                g.fillStyle = RUN_COLOURS[ri % 4] + (ri === 0 ? '99' : ''); g.fillRect(lx, y + 40, 30, ri === 0 ? 5 : 2);
                text(r.name, lx + 38, y + 46, { size: 15, bold: true, colour: RUN_COLOURS[ri % 4] });
                g.font = 'bold 15px sans-serif'; lx += 38 + g.measureText(r.name).width + 40;
            });
        }
        const img = g.getImageData(0, 0, W, H);
        if (opts.path) globalThis.bro.image.encodePngFile(opts.path, img.data, W, H, 4);
        return { width: W, height: H, data: img.data, measure: measured, text: describe(measured) };
    }

    globalThis.__bro_chrono = { render, measure, describe, recorder, accelerationOf, addAcceleration, flightsOf };
})();
