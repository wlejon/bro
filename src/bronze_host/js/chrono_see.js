// chrono_see.js: bro.chrono.see, a motion drawn small for an agent's eye
// (docs/acuity.md): one question per image, every take in the image it is
// compared in, one uniform zoom (never a stretched axis), parts enlarged
// alone when their quality is the question, and the image kept within the
// 4,784-patch budget so it arrives unscaled. docs/chrono-api.js is the
// contract; docs/chrono.md says how it reads. Runs after chrono.js.
//
// Forms:
//   trace: per take, the head, withers and hip as bold paths at true
//          proportion, the hip dotted at equal moments; the body's outline
//          once; flights dark on the ground line and slides as streaks under
//          it; then a clock of its own: when each foot was down, and when all
//          were up.
//   back:  per take, the back alone (hip to shoulders) at 8 equal moments of
//          one stride, side by side, enlarged, each turned so its
//          hip-to-shoulder line lies level: what is left is the bend.
(function () {
    'use strict';

    const W = 1400, PAD = 30, PATCH = 28, BUDGET = 4784, ROW = 11;
    const PATHS = [['head', '#111'], ['withers', '#2e6fd8'], ['hip', '#e67e22']];
    // A foot's colour: front red, hind green, middle amber, a biped's grey;
    // the far side paler.
    const FOOT = { front: ['#b03a2e', '#e6739f'], hind: ['#1e8449', '#17a589'], middle: ['#9a7d0a', '#d4ac0d'], '': ['#34495e', '#7f8c8d'] };

    function chainsOf(segs) {
        const out = [];
        for (let i = 0; i < segs.length; i++) {
            const s = segs[i], p = segs[i - 1];
            if (!p || Math.abs(p[2] - s[0]) > 1e-6 || Math.abs(p[3] - s[1]) > 1e-6) out.push({ start: i, n: 0 });
            out[out.length - 1].n++;
        }
        return out;
    }
    const footColour = (name) => {
        const place = /F/.test(name) ? 'front' : /H/.test(name) ? 'hind' : /M/.test(name) ? 'middle' : '';
        return FOOT[place][name.startsWith('R') ? 1 : 0];
    };
    // The sample nearest t in a time-ordered list, by bisection.
    function nearest(list, t, timeOf) {
        let lo = 0, hi = list.length - 1;
        while (hi - lo > 1) { const mid = (lo + hi) >> 1; if (timeOf(list[mid]) < t) lo = mid; else hi = mid; }
        return Math.abs(timeOf(list[lo]) - t) <= Math.abs(timeOf(list[hi]) - t) ? list[lo] : list[hi];
    }
    const pointAt = (pts, t) => nearest(pts, t, (p) => p[0]);
    const frameAt = (r, t) => nearest(r.frames, t, (f) => f.t);
    const downAt = (r, t) => r.feet.some((f) => f.stance.some(([a, b]) => t >= a - 1e-9 && t <= b + 1e-9));
    // The spans in [t0, t1] with every foot up, found at 1/240 s.
    function airOf(r, t0, t1) {
        const out = [];
        let from = null;
        for (let t = t0; t <= t1 + 1e-9; t += 1 / 240) {
            const up = !downAt(r, t);
            if (up && from === null) from = t;
            if (!up && from !== null) { out.push([from, t]); from = null; }
        }
        if (from !== null) out.push([from, t1]);
        return out;
    }

    function canvas(H) {
        const cv = document.createElement('canvas'); cv.width = W; cv.height = H;
        const g = cv.getContext('2d');
        g.fillStyle = '#fff'; g.fillRect(0, 0, W, H); g.lineCap = 'round'; g.lineJoin = 'round';
        g.text = (s, x, y, px, c, bold) => { g.font = `${bold ? 'bold ' : ''}${px}px sans-serif`; g.fillStyle = c || '#222'; g.fillText(s, x, y); };
        return g;
    }
    const maxH = () => Math.floor(BUDGET / Math.ceil(W / PATCH)) * PATCH;

    function trace(takes, opts, title) {
        const ks = takes.map(({ r, stride }) => {
            const hip = r.points.hip, t0 = hip[0][0], tEnd = hip[hip.length - 1][0];
            const win = opts.whole ? tEnd - t0 : Math.min(tEnd - t0, (opts.strides || 2) * stride);
            const x0 = hip[0][1], x1 = pointAt(hip, t0 + win)[1];
            let top = -Infinity, ground = Infinity, back = 0, front = 0;
            for (const s of r.frames[0].segs) { top = Math.max(top, s[1], s[3]); ground = Math.min(ground, s[1], s[3]); back = Math.max(back, x0 - Math.min(s[0], s[2])); }
            for (const [name] of PATHS) for (const p of r.points[name] || []) if (p[0] <= t0 + win) { top = Math.max(top, p[2]); front = Math.max(front, p[1] - x1); }
            return { r, t0, tEnd: t0 + win, win, x0, x1, top, ground, back, front: front + 0.1 };
        });
        const fixed = (k) => 30 + 2 * ROW + 50 + (k.r.feet.length + 1) * ROW + 24;
        let Z = Math.min(...ks.map((k) => (W - 2 * PAD) / (k.x1 - k.x0 + k.back + k.front)));
        // Within the budget: shrink the zoom (never one axis) until it fits.
        const room = maxH() - 56 - ks.reduce((s, k) => s + fixed(k), 0), tall = ks.reduce((s, k) => s + (k.top - k.ground), 0);
        if (room <= 0) throw new RangeError('bro.chrono.see: too many takes for one image; split them');
        Z = Math.min(Z, room / tall);
        const H = Math.ceil(56 + ks.reduce((s, k) => s + (k.top - k.ground) * Z + fixed(k), 0));
        const g = canvas(H);
        g.text(title, PAD, 24, 17, '#111', true);
        g.text(`each band: one take${ks.length > 1 ? ', all at the same true scale' : ' at true scale'}. Paths: head (black), withers (blue), hip (orange); hip dots at equal moments, far apart = fast.`, PAD, 40, 12, '#444');
        let y = 56;
        for (const k of ks) {
            const r = k.r, gy = y + (k.top - k.ground) * Z + 14;
            const X = (x) => PAD + (x - k.x0 + k.back) * Z, Y = (h) => gy - (h - k.ground) * Z;
            g.text(r.name, PAD, y + 4, 14, '#111', true);
            g.strokeStyle = '#c8c8c8'; g.lineWidth = 3;
            for (const s of r.frames[0].segs) { g.beginPath(); g.moveTo(X(s[0]), Y(s[1])); g.lineTo(X(s[2]), Y(s[3])); g.stroke(); }
            g.strokeStyle = '#999'; g.lineWidth = 2; g.beginPath(); g.moveTo(PAD, gy); g.lineTo(W - PAD, gy); g.stroke();
            const hip = r.points.hip, step = 1 / 240, air = airOf(r, k.t0, k.tEnd);
            g.strokeStyle = '#333'; g.lineWidth = 5; g.lineCap = 'butt';
            for (const [a, b] of air) { g.beginPath(); g.moveTo(X(pointAt(hip, a)[1]) - 1, gy); g.lineTo(X(pointAt(hip, b)[1]) + 1, gy); g.stroke(); }
            g.lineCap = 'round';
            for (const [name, c] of PATHS) {
                const pts = r.points[name]; if (!pts) continue;
                g.strokeStyle = c; g.lineWidth = 3; g.beginPath();
                for (let t = k.t0, first = true; t <= k.tEnd + 1e-9; t += step, first = false) { const p = pointAt(pts, t); if (first) g.moveTo(X(p[1]), Y(p[2])); else g.lineTo(X(p[1]), Y(p[2])); }
                g.stroke();
            }
            g.fillStyle = '#e67e22';
            for (let t = k.t0; t <= k.tEnd + 1e-9; t += 1 / 15) { const p = pointAt(hip, t); g.beginPath(); g.arc(X(p[1]), Y(p[2]), 4, 0, Math.PI * 2); g.fill(); }
            // A foot that slides while down: a streak under the ground line.
            g.lineWidth = 5;
            for (const f of r.feet) for (const [a, b] of f.stance) {
                if (b < k.t0 || a > k.tEnd || !f.track) continue;
                const p = pointAt(f.track, Math.max(a, k.t0)), q = pointAt(f.track, Math.min(b, k.tEnd));
                if (Math.abs(q[1] - p[1]) < 0.03) continue;
                g.strokeStyle = footColour(f.name); g.beginPath(); g.moveTo(X(p[1]), gy + 6); g.lineTo(X(q[1]), gy + 6); g.stroke();
            }
            g.text('dark on the ground line = all feet in the air; a coloured streak under it = a foot sliding while down', PAD + 120, gy + 22, 11, '#555');
            // The clock: its own scale, the same moments as the paths.
            const ty = gy + 44, T = (t) => PAD + ((t - k.t0) / k.win) * (W - 2 * PAD);
            g.text('time, left to right (its own scale, not distance): bars = when each foot was on the ground; AIR = all feet off', PAD + 120, ty, 11, '#555');
            g.lineCap = 'butt'; g.lineWidth = 7;
            r.feet.forEach((f, i) => {
                const ry = ty + 14 + i * ROW, c = footColour(f.name);
                g.text(f.name, 4, ry + 4, 10, c);
                g.strokeStyle = c;
                for (const [a, b] of f.stance) { const a1 = Math.max(a, k.t0), b1 = Math.min(b, k.tEnd); if (b1 > a1) { g.beginPath(); g.moveTo(T(a1), ry); g.lineTo(T(b1), ry); g.stroke(); } }
            });
            const ay = ty + 14 + r.feet.length * ROW;
            g.text('AIR', 4, ay + 4, 10, '#333'); g.strokeStyle = '#333';
            for (const [a, b] of air) { g.beginPath(); g.moveTo(T(a), ay); g.lineTo(Math.max(T(b), T(a) + 1), ay); g.stroke(); }
            g.lineCap = 'round';
            y += (k.top - k.ground) * Z + fixed(k);
        }
        return { g, H };
    }

    // The back: the spine from the hip up to the joint before the neck.
    function backOf(r) {
        const names = r.spine || [], n = names.findIndex((s, i) => i > 0 && /neck|head|skull/i.test(s));
        const joints = n > 1 ? n : 2;   // hip and the next joint at least
        if (joints < 2 || chainsOf(r.frames[0].segs)[0].n < joints - 1) throw new RangeError(`bro.chrono.see: run ${r.name} has no back to draw`);
        return joints;
    }
    function back(takes, title) {
        const N = 8, ks = takes.map(({ r, stride }) => {
            const joints = backOf(r), t0 = r.feet[0] && r.feet[0].stance.length > 1 ? r.feet[0].stance[1][0] : r.frames[0].t;
            const backs = Array.from({ length: N }, (_, i) => {
                const s = frameAt(r, t0 + (stride * i) / N).segs, pts = [[s[0][0], s[0][1]]];
                for (let j = 0; j < joints - 1; j++) pts.push([s[j][2], s[j][3]]);
                const p = pts[0], c = pts[pts.length - 1], ang = Math.atan2(c[1] - p[1], c[0] - p[0]);
                const ca = Math.cos(-ang), sa = Math.sin(-ang);
                return pts.map(([x, y]) => [(x - p[0]) * ca - (y - p[1]) * sa, (x - p[0]) * sa + (y - p[1]) * ca]);
            });
            return { r, backs, L: Math.max(...backs.map((b) => b[b.length - 1][0])) };
        });
        const cellW = (W - 2 * PAD) / N, Zb = Math.min(...ks.map((k) => (cellW - 30) / k.L)), rowH = 110;
        const H = Math.ceil(70 + ks.length * (rowH + 30));
        if (H > maxH()) throw new RangeError('bro.chrono.see: too many takes for one image; split them');
        const g = canvas(H);
        g.text(title, PAD, 24, 17, '#111', true);
        g.text(`each take: its back alone (hip at left, shoulders at right), enlarged${ks.length > 1 ? ' the same for all' : ''}, at 8 equal moments through one stride, each turned so the`, PAD, 40, 12, '#444');
        g.text('thin hip-to-shoulder line lies level: the blue back above the line = arched up, below = sagging.', PAD, 55, 12, '#444');
        let y = 70;
        for (const k of ks) {
            g.text(k.r.name, PAD, y + 14, 14, '#111', true);
            k.backs.forEach((b, i) => {
                const x0 = PAD + i * cellW + 15, cy = y + 30 + rowH / 2;
                g.text(String(i + 1), x0, y + 34, 12, '#666');
                g.strokeStyle = '#999'; g.lineWidth = 1.5; g.beginPath(); g.moveTo(x0, cy); g.lineTo(x0 + b[b.length - 1][0] * Zb, cy); g.stroke();
                g.strokeStyle = '#2e6fd8'; g.lineWidth = 6; g.beginPath();
                b.forEach(([x, h], j) => { if (j) g.lineTo(x0 + x * Zb, cy - h * Zb); else g.moveTo(x0 + x * Zb, cy - h * Zb); });
                g.stroke();
            });
            y += rowH + 30;
        }
        return { g, H };
    }

    function see(tr, opts) {
        opts = opts || {};
        const chrono = globalThis.__bro_chrono;
        if (!tr || !Array.isArray(tr.runs) || !tr.runs.length) throw new TypeError('bro.chrono.see: a trace with runs');
        const form = opts.form || 'trace';
        if (form !== 'trace' && form !== 'back') throw new RangeError(`bro.chrono.see: no form "${form}" (trace, back)`);
        const takes = tr.runs.map((run) => {
            // Only frames with a body drawn in them (a recorder's first
            // sample can hold none).
            const r = Object.assign({}, run, { frames: (run.frames || []).filter((f) => f.segs && f.segs.length) });
            if (!r.points || !r.points.hip || !r.frames.length) throw new RangeError(`bro.chrono.see: run ${r.name} has no hip or no frames`);
            const m = chrono.measure({ runs: [r] }).runs[0];
            return { r, stride: m.pace && m.pace.stride ? m.pace.stride : 0.5 };
        });
        const title = opts.title || tr.title || 'motion';
        const { g, H } = form === 'back' ? back(takes, title) : trace(takes, opts, title);
        const img = g.getImageData(0, 0, W, H);
        if (opts.path) globalThis.bro.image.encodePngFile(opts.path, img.data, W, H, 4);
        return { width: W, height: H, data: img.data, patches: Math.ceil(W / PATCH) * Math.ceil(H / PATCH) };
    }

    globalThis.__bro_chrono.see = see;
})();
