// chrono_strobe.js: bro.chrono.strobe, a motion drawn as the body itself at
// true scale, with no numbers to read: where it travelled beside a person, a
// film strip of evenly timed moments, when each foot is down, and the paths
// its head, shoulders, hips and feet trace. docs/chrono-api.js is the contract;
// docs/chrono.md says how it reads. Runs after chrono.js and adds `strobe` to it.
//
// A run is chrono.js's (recorder().run()). The strobe reads its frames (the
// first chain is the spine, hip first, the head at its end; then a tail, if
// any; then one chain per foot, in the order of run.feet), its points.hip,
// its feet's stances and its standHeight.
(function () {
    'use strict';

    const W = 1600, PAD = 30, PER_ROW = 4, PERSON = 1.75;
    const FORE = '#1e8449', HIND = '#8e44ad', MID = '#b9770e', LEG = '#566573';
    // A leg's own colour drawn in the body: dark near side, pale far side.
    const LIMB = { front: ['#145a32', '#a9cfb6'], hind: ['#5b2c6f', '#cdb3d8'], middle: ['#7e5109', '#e5c48f'], '': ['#2c3e50', '#bfc9ca'] };
    const BODY = '#333', BODY_FAR = '#b5b5b5';

    // Chains back from the flat segment list: a new chain wherever a segment
    // does not start where the last ended.
    function chainsOf(segs) {
        const out = [];
        for (let i = 0; i < segs.length; i++) {
            const s = segs[i], p = segs[i - 1];
            if (!p || Math.abs(p[2] - s[0]) > 1e-6 || Math.abs(p[3] - s[1]) > 1e-6) out.push({ start: i, n: 0, far: !!s[4] });
            out[out.length - 1].n++;
        }
        return out;
    }

    function legsOf(r) {
        const chains = chainsOf(r.frames[0].segs), first = chains.length - r.feet.length;
        // Front (F) green, hind (H) purple, middle (M) amber; a leg named by
        // side alone (a biped's L, R) is grey.
        return r.feet.map((foot, i) => {
            const c = chains[first + i], place = /F/.test(foot.name) ? 'front' : /H/.test(foot.name) ? 'hind' : /M/.test(foot.name) ? 'middle' : '';
            const side = foot.name.startsWith('R') ? 'far' : 'near';
            const colour = { front: FORE, hind: HIND, middle: MID }[place] || LEG;
            return { c, foot, place, far: c.far, colour, label: `${place ? place + ' ' : ''}foot, ${side} side` };
        });
    }
    const downAt = (foot, t) => foot.stance.some(([a, b]) => t >= a - 1e-9 && t <= b + 1e-9);

    function strobe(trace, opts) {
        opts = opts || {};
        const chrono = globalThis.__bro_chrono;
        if (!trace || !Array.isArray(trace.runs) || !trace.runs.length) throw new TypeError('bro.chrono.strobe: a trace with runs');
        const whole = !!opts.whole;
        const FRAMES = opts.frames || (whole ? 16 : 12);

        // Each take: its span, its ground, and its camera: a steady glide at
        // its mean speed, or (whole) its hip's travel smoothed over half a
        // second, so a start or a stop shows as the body moving in frame.
        const rows = trace.runs.map((r) => {
            if (!r.points.hip || !r.frames.length) throw new RangeError(`bro.chrono.strobe: run ${r.name} has no hip or no frames`);
            const m = chrono.measure({ runs: [r] }).runs[0];
            const stride = m.pace && m.pace.stride ? m.pace.stride : 0.5;
            const t0 = r.frames[0].t, dur = r.frames[r.frames.length - 1].t - t0;
            const span = whole ? dur : Math.min(stride, dur);
            const H = r.standHeight || 1;
            let ground = Infinity;
            for (const f of r.frames) for (const s of f.segs) ground = Math.min(ground, s[1], s[3]);
            const hip = r.points.hip, hx0 = hip[0][1], x0 = r.frames[0].segs[0][0];
            const v = dur > 0 ? (hip[hip.length - 1][1] - hx0) / dur : 0;
            const smooth = (t) => { let s = 0, n = 0; for (const [ht, hx] of hip) if (Math.abs(ht - t) <= 0.25) { s += hx; n++; } return n ? s / n : hx0; };
            const cam = whole ? (t) => x0 + smooth(t) - hx0 : (t) => x0 + v * (t - t0);
            const at = (t) => { let best = r.frames[0]; for (const f of r.frames) if (Math.abs(f.t - t) < Math.abs(best.t - t)) best = f; return best; };
            const hipAt = (t) => hip.reduce((b, p) => (Math.abs(p[0] - t) < Math.abs(b[0] - t) ? p : b));
            let bl = 0, bt = 0;
            for (const f of r.frames) for (const s of f.segs) {
                bl = Math.max(bl, Math.abs(s[0] - cam(f.t)) + 0.3 * H, Math.abs(s[2] - cam(f.t)) + 0.3 * H);
                bt = Math.max(bt, s[1] - ground + 0.2 * H, s[3] - ground + 0.2 * H);
            }
            return { r, t0, dur, span, H, ground, cam, at, hipAt, bl, bt, legs: legsOf(r) };
        });

        // Sizes: the travelling strip at one scale for every take (true
        // relative size, beside a person); the film strip and the paths at
        // each take's own size, as large as they fit.
        const bodyLen = Math.max(...rows.map((k) => k.bl)), bodyTop = Math.max(...rows.map((k) => k.bt));
        const cellW = (W - 2 * PAD) / PER_ROW, stripRows = Math.ceil(FRAMES / PER_ROW);
        const scale = Math.min((cellW - 16) / (2 * bodyLen), 240 / bodyTop);
        const stripH = bodyTop * scale + 36;
        const pathH = bodyTop * Math.min(2 * scale, (W - 2 * PAD) / (3 * bodyLen)) + 50;
        for (const k of rows) {
            k.SS = Math.min((cellW - 16) / (2 * k.bl), (stripH - 36) / k.bt);
            k.PS = Math.min((W - 2 * PAD) / (3 * k.bl), (pathH - 40) / k.bt);
        }
        const WIN = (k) => (whole ? k.span : Math.min(0.5, k.dur));
        // The foot bars of every take on one clock: a shorter take or a
        // quicker stride is a shorter bar.
        const CLOCK = Math.max(...rows.map((k) => k.span));
        let travel = 0;
        for (const k of rows) travel = Math.max(travel, Math.abs(k.cam(k.t0 + WIN(k)) - k.cam(k.t0)) + 2 * bodyLen);
        const TS = Math.min(scale, (W - 2 * PAD - 120) / travel, 220 / Math.max(PERSON, bodyTop));
        const travelH = Math.max(PERSON + 0.1, bodyTop) * TS + 40;
        const titleH = 56, rowGap = 40, barsH = 22 + Math.max(...rows.map((k) => k.legs.length)) * 16 + 26;
        const COMPARE_H = 300;
        // A person jogging rises and falls about this much (m) each step.
        const JOG = 0.09;
        // From above (runs recorded with it): one scale for every take, each
        // from where its back started.
        const hasAbove = rows.every((k) => k.r.frames[0].top && k.r.frames[0].top.spine.length > 1);
        const ABOVE_H = hasAbove ? 340 : 0, AB = { s: 1, a0: 0, l0: 0 };
        // From behind: a panel at the right of the view from above, at one
        // true scale for every take (the tallest fits).
        const BEHIND_W = hasAbove && rows.every((k) => k.r.frames[0].back) ? 300 : 0;
        const BEHIND_S = BEHIND_W ? Math.min(...rows.map((k) => (ABOVE_H - 34 - 54) / k.bt)) : 1;
        if (hasAbove) {
            let amin = Infinity, amax = -Infinity, lmin = Infinity, lmax = -Infinity;
            for (const k of rows) {
                const o = k.r.frames[0].top.spine[0];
                for (const f of k.r.frames) {
                    if (f.t < k.t0 - 1e-9 || f.t > k.t0 + k.span + 1e-9) continue;
                    for (const p of [...f.top.spine, ...f.top.feet]) {
                        amin = Math.min(amin, p[0] - o[0]); amax = Math.max(amax, p[0] - o[0]);
                        lmin = Math.min(lmin, p[1] - o[1]); lmax = Math.max(lmax, p[1] - o[1]);
                    }
                }
                k.ao = o;
            }
            AB.s = Math.min((W - 2 * PAD - 120 - BEHIND_W - 20) / Math.max(PERSON, amax - amin), (ABOVE_H - 60) / Math.max(0.5, lmax - lmin));
            AB.a0 = amin; AB.l0 = (lmin + lmax) / 2;
        }
        const Htot = Math.ceil(titleH + 24 + COMPARE_H + 30 + rows.length * (24 + travelH + 24 + stripRows * stripH + barsH + 24 + pathH + ABOVE_H + rowGap) + 20);

        const cv = document.createElement('canvas');
        cv.width = W; cv.height = Htot;
        const g = cv.getContext('2d');
        g.fillStyle = '#fff'; g.fillRect(0, 0, W, Htot);
        const text = (s, x, y, size, colour, bold) => { g.font = `${bold ? 'bold ' : ''}${size || 15}px sans-serif`; g.fillStyle = colour || '#222'; g.fillText(s, x, y); };
        const line = (a, b, c, d) => { g.beginPath(); g.moveTo(a, b); g.lineTo(c, d); g.stroke(); };
        text(trace.title || 'motion', PAD, 34, 20, '#111', true);

        // The body as a thick, round-ended silhouette: trunk deep, neck and
        // head thinner, tail and legs thin, far legs behind. `solid` tints the
        // legs (front green, hind purple) and draws the spine inside the trunk.
        function drawBody(f, P, k, near, far, sc, solid) {
            const segs = f.segs, chains = chainsOf(segs), H = k.H, firstLeg = chains.length - k.r.feet.length;
            const widthOf = (ci, j, n) => {
                if (ci === 0) return j < 2 ? 0.42 * H : j === n - 1 ? 0.13 * H : 0.2 * H;
                if (ci < firstLeg) return Math.max(0.035 * H * (1 - j / n), 0.012 * H);
                return [0.14, 0.09, 0.06, 0.045, 0.04][Math.min(j, 4)] * H;
            };
            const order = chains.map((c, i) => i).sort((a, b) => (chains[b].far ? 1 : 0) - (chains[a].far ? 1 : 0));
            g.lineCap = 'round'; g.lineJoin = 'round';
            for (const ci of order) {
                const c = chains[ci];
                g.strokeStyle = c.far ? far : near;
                if (solid && ci >= firstLeg) {
                    g.strokeStyle = LIMB[k.legs[ci - firstLeg].place][c.far ? 1 : 0];
                }
                for (let j = 0; j < c.n; j++) {
                    const s = segs[c.start + j];
                    g.lineWidth = Math.max(1.5, widthOf(ci, j, c.n) * sc);
                    line(...P(s[0], s[1], f.t), ...P(s[2], s[3], f.t));
                }
            }
            const sp = chains[0], last = segs[sp.start + sp.n - 1];
            g.fillStyle = near; g.beginPath();
            const [hx, hy] = P(last[2], last[3], f.t); g.arc(hx, hy, 0.09 * H * sc, 0, Math.PI * 2); g.fill();
            if (solid) {
                g.strokeStyle = 'rgba(255,255,255,0.75)'; g.lineWidth = Math.max(1.5, 0.03 * H * sc);
                g.beginPath(); g.moveTo(...P(segs[sp.start][0], segs[sp.start][1], f.t));
                for (let j = 0; j < Math.min(2, sp.n); j++) g.lineTo(...P(segs[sp.start + j][2], segs[sp.start + j][3], f.t));
                g.stroke();
            }
        }

        // From above, when the runs were recorded with it: where its back went
        // over the span, at one scale for every take, and where its feet stood.
        // A turn bends the line of backs; a straight run keeps it straight.
        function fromAbove(k, y) {
            const { r, t0, legs } = k, t1 = t0 + k.span;
            text(`${r.name} from above over ${whole ? 'the take' : 'the stride'}, every take at one scale: its back, hip to head, every quarter second (first pale, last dark; dot = head); prints where its feet stood; it starts heading right`, PAD, y + 16, 15, '#222', true);
            const top = y + 24, h = ABOVE_H - 34, base = top + h / 2;
            const P = (a, l) => [PAD + 60 + (a - k.ao[0] - AB.a0) * AB.s, base - (l - k.ao[1] - AB.l0) * AB.s];
            g.strokeStyle = '#999'; g.lineWidth = 3; line(PAD, top + h - 6, PAD + PERSON * AB.s, top + h - 6);
            text('a person, lying down', PAD, top + h - 12, 11, '#777');
            const inSpan = r.frames.filter((f) => f.t >= t0 - 1e-9 && f.t <= t1 + 1e-9);
            for (const l of legs) {
                const i = r.feet.indexOf(l.foot);
                for (const [a, b] of l.foot.stance) {
                    if (b < t0 || a > t1) continue;
                    const f = k.at((Math.max(a, t0) + Math.min(b, t1)) / 2), [px, py] = P(...f.top.feet[i]);
                    g.beginPath(); g.ellipse(px, py, 7, 4, 0, 0, Math.PI * 2);
                    if (l.far) { g.strokeStyle = l.colour; g.lineWidth = 2; g.stroke(); } else { g.fillStyle = l.colour; g.fill(); }
                }
            }
            let next = t0;
            for (const f of inSpan) {
                if (f.t < next - 1e-9) continue;
                next += 0.25;
                const u = k.span > 0 ? (f.t - t0) / k.span : 1, s = f.top.spine;
                g.strokeStyle = `rgba(0,0,0,${0.15 + 0.7 * u})`; g.lineWidth = 3;
                g.beginPath(); s.forEach((p, j) => (j ? g.lineTo(...P(...p)) : g.moveTo(...P(...p)))); g.stroke();
                g.fillStyle = `rgba(192,57,43,${0.2 + 0.8 * u})`; g.beginPath(); g.arc(...P(...s[s.length - 1]), 3.5, 0, Math.PI * 2); g.fill();
            }
            if (BEHIND_W) fromBehind(k, inSpan, top, h);
            return top + h;
        }

        // From behind, as the side view follows it, at true scale (one scale for
        // every take), to the right of the view from above: its hips, shoulders
        // and head every 1/30 s, stacked in place, its feet on the ground. A body
        // that leans tilts the stack; one that sways spreads it side to side.
        function fromBehind(k, inSpan, top, h) {
            const x0 = W - PAD - BEHIND_W, cx = x0 + BEHIND_W / 2, base = top + h - 4;
            const S = BEHIND_S;
            const P = ([c, hgt]) => [cx - c * S, base - (hgt - k.ground) * S];
            g.fillStyle = '#fafafa'; g.fillRect(x0, top, BEHIND_W, h);
            text('from behind (its left on the left):', x0 + 6, top + 14, 12, '#555');
            text('hips, shoulders, head every 1/30 s', x0 + 6, top + 28, 12, '#555');
            g.strokeStyle = '#999'; g.lineWidth = 1; line(x0, base, x0 + BEHIND_W, base);
            g.strokeStyle = 'rgba(40,120,200,0.35)'; g.setLineDash([4, 4]); line(cx, base, cx, top + 34); g.setLineDash([]);
            text('upright', cx + 4, top + 44, 11, 'rgba(40,120,200,0.8)');
            const sp = k.r.frames[0].back.spine.length, idx = { hips: 0, shoulders: Math.min(2, sp - 1), head: sp - 1 };
            const COL = { hips: '#d68910', shoulders: '#2471a3', head: '#c0392b' };
            let next = k.t0;
            for (const f of inSpan) {
                if (f.t < next - 1e-9) continue;
                next += 1 / 30;
                const b = f.back.spine;
                g.strokeStyle = 'rgba(0,0,0,0.12)'; g.lineWidth = 2;
                g.beginPath(); g.moveTo(...P(b[idx.hips])); g.lineTo(...P(b[idx.shoulders])); g.lineTo(...P(b[idx.head])); g.stroke();
                for (const [name, i] of Object.entries(idx)) { g.fillStyle = COL[name]; g.beginPath(); g.arc(...P(b[i]), 2.5, 0, Math.PI * 2); g.fill(); }
                k.legs.forEach((l) => {
                    if (!downAt(l.foot, f.t)) return;
                    const [fx] = P(f.back.feet[k.r.feet.indexOf(l.foot)]);
                    g.fillStyle = l.colour; g.globalAlpha = 0.25; g.fillRect(fx - 3, base - 2, 6, 4); g.globalAlpha = 1;
                });
            }
        }

        let y = compare(titleH);
        for (const k of rows) {
            y = travelling(k, y);
            y = filmStrip(k, y);
            y = footBars(k, y);
            y = paths(k, y);
            if (ABOVE_H) y = fromAbove(k, y);
            y += rowGap;
        }

        // Every take side by side, at one scale, large: its body at its
        // highest in the span (blue) and its lowest (red), by its trunk's
        // middle. How far apart the two are is how far it rises and falls,
        // read across takes without looking further down.
        function compare(y) {
            text(`${rows.length > 1 ? 'every take side by side, at one scale' : 'its rise and fall'}: the body at its highest in ${whole ? 'the take' : 'the stride'} (blue) and lowest (red); further apart = rises and falls more`, PAD, y + 16, 15, '#222', true);
            y += 24;
            const n = rows.length, cw = (W - 2 * PAD) / n;
            const CS = Math.min(...rows.map((k) => Math.min((cw - 20) / (2 * k.bl), COMPARE_H / k.bt)));
            for (let i = 0; i < n; i++) {
                const k = rows[i], sp = chainsOf(k.r.frames[0].segs)[0];
                const mid = (f) => (f.segs[sp.start][1] + f.segs[sp.start + Math.min(1, sp.n - 1)][3]) / 2;
                const inSpan = k.r.frames.filter((f) => f.t >= k.t0 - 1e-9 && f.t <= k.t0 + k.span + 1e-9);
                let hi = inSpan[0], lo = inSpan[0];
                for (const f of inSpan) { if (mid(f) > mid(hi)) hi = f; if (mid(f) < mid(lo)) lo = f; }
                const cx = PAD + cw * (i + 0.5), base = y + COMPARE_H + 10;
                const P = (x, yy, tt) => [cx + (x - k.cam(tt)) * CS, base - (yy - k.ground) * CS];
                g.strokeStyle = '#999'; g.lineWidth = 1; line(PAD + cw * i + 6, base, PAD + cw * (i + 1) - 6, base);
                g.strokeStyle = 'rgba(40,120,200,0.35)'; g.setLineDash([4, 4]);
                const sy = base - (k.H - k.ground) * CS; line(PAD + cw * i + 6, sy, PAD + cw * (i + 1) - 6, sy); g.setLineDash([]);
                drawBody(lo, P, k, 'rgba(192,57,43,0.35)', 'rgba(192,57,43,0.12)', CS, false);
                drawBody(hi, P, k, 'rgba(36,113,163,0.35)', 'rgba(36,113,163,0.12)', CS, false);
                text(k.r.name, PAD + cw * i + 8, y + 14, 15, '#222', true);
                // How far a person jogging rises and falls, at the same size,
                // level with its back: a reference for how much is a lot.
                const jx = PAD + cw * i + 14, jh = JOG * CS;
                g.lineWidth = 3;
                g.strokeStyle = 'rgba(36,113,163,0.8)'; line(jx, sy - jh / 2, jx + 26, sy - jh / 2);
                g.strokeStyle = 'rgba(192,57,43,0.8)'; line(jx, sy + jh / 2, jx + 26, sy + jh / 2);
                g.strokeStyle = '#777'; g.lineWidth = 1; line(jx + 13, sy - jh / 2, jx + 13, sy + jh / 2);
                text('a person jogging', jx, sy + jh / 2 + 14, 11, '#777');
                text('rises and falls this much', jx, sy + jh / 2 + 27, 11, '#777');
            }
            return y + COMPARE_H + 30;
        }

        // Where the body really was every 1/15 s, beside a person 1.75 m tall;
        // the hips as dots above (spreading = speeding up); an arrow for how far
        // a brisk walker gets in the same time.
        function travelling(k, y) {
            const { r, t0 } = k, win = WIN(k);
            text(`${r.name}: as it travels, where its body really was every 1/15 s over ${whole ? 'the whole take' : 'half a second'} (far apart = fast), beside a person for size${whole ? '' : '; every take here over the same half second, at the same scale'}`, PAD, y + 16, 15, '#222', true);
            // A take that turns: its back's path from above leaves its first
            // line by more than half a metre.
            const turns = ABOVE_H && Math.max(...r.frames.filter((f) => f.t >= t0 - 1e-9 && f.t <= t0 + win + 1e-9).map((f) => Math.abs(f.top.spine[0][1] - k.ao[1]))) > 0.5;
            y += 24;
            const base = y + travelH - 16, pc = PAD + 40, ph = PERSON * TS;
            g.strokeStyle = '#999'; g.lineWidth = 1; line(PAD, base, W - PAD, base);
            g.strokeStyle = '#777'; g.lineWidth = Math.max(2, 0.05 * TS); g.lineCap = 'round';
            line(pc, base, pc - 0.12 * ph, base); line(pc - 0.06 * ph, base, pc, base - 0.5 * ph); line(pc + 0.06 * ph, base, pc, base - 0.5 * ph);
            line(pc, base - 0.5 * ph, pc, base - 0.82 * ph); line(pc, base - 0.8 * ph, pc - 0.1 * ph, base - 0.5 * ph); line(pc, base - 0.8 * ph, pc + 0.1 * ph, base - 0.5 * ph);
            g.fillStyle = '#777'; g.beginPath(); g.arc(pc, base - 0.91 * ph, 0.07 * ph, 0, Math.PI * 2); g.fill();
            const startX = pc + 60 + bodyLen * TS, n = Math.max(1, Math.round(win * 15));
            const P = (x, yy) => [startX + (x - k.cam(t0)) * TS, base - (yy - k.ground) * TS];
            for (let j = 0; j <= n; j++) {
                const shade = Math.round(200 - 140 * (j / n));
                drawBody(k.at(t0 + (win * j) / n), P, k, `rgba(${shade},${shade},${shade},0.55)`, `rgba(${shade},${shade},${shade},0.25)`, TS, false);
            }
            text('first: pale, last: dark', W - PAD - 160, base + 14, 12, '#888');
            const dy = base - Math.max(PERSON + 0.05, bodyTop) * TS - 4;
            g.strokeStyle = '#ddd'; g.lineWidth = 1; line(PAD + 100, dy, W - PAD, dy);
            g.fillStyle = '#d68910';
            for (let j = 0; j <= n; j++) { const [x] = P(k.hipAt(t0 + (win * j) / n)[1], 0); g.beginPath(); g.arc(x, dy, 3.5, 0, Math.PI * 2); g.fill(); }
            text('hips every 1/15 s: dots spreading = speeding up, closing = slowing', PAD + 100, dy - 6, 12, '#d68910');
            if (turns) text('it turns (see it from above): this view follows beside it, its path unrolled', PAD + 590, dy - 6, 12, '#c0392b');
            const walk = 1.5 * win * TS, [wx0] = P(r.points.hip[0][1], 0);
            g.strokeStyle = 'rgba(120,120,120,0.6)'; g.lineWidth = 2; g.setLineDash([5, 4]); line(wx0, base + 8, wx0 + walk, base + 8); g.setLineDash([]);
            line(wx0 + walk, base + 8, wx0 + walk - 7, base + 4); line(wx0 + walk, base + 8, wx0 + walk - 7, base + 12);
            text('how far a person walking briskly gets in the same time', wx0 + walk + 8, base + 13, 12, '#777');
            return y + travelH;
        }

        // Evenly timed moments, the camera gliding with it, ground marks
        // passing under; a mark under each planted foot.
        function filmStrip(k, y) {
            const { r, t0, legs } = k, S = k.SS;
            text(whole ? `${r.name}: the whole take, ${FRAMES} moments evenly spaced in time (left to right, top to bottom); the camera follows it smoothly`
                : `${r.name}: one stride, ${FRAMES} moments evenly spaced in time (left to right); the camera glides along with it; drawn to fill the frame (the strip above shows true size)`, PAD, y + 16, 15, '#222', true);
            y += 24;
            for (let n = 0; n < FRAMES; n++) {
                const f = k.at(t0 + (k.span * n) / FRAMES);
                const i = n % PER_ROW, base = y + stripH * (Math.floor(n / PER_ROW) + 1) - 18;
                const cx = PAD + cellW * (i + 0.5), x0 = PAD + cellW * i + 4, x1 = PAD + cellW * (i + 1) - 4, top = base - bodyTop * scale - 2;
                text(String(n + 1), PAD + cellW * i + 6, top, 13, '#888');
                const P = (x, yy, tt) => [cx + (x - k.cam(tt)) * S, base - (yy - k.ground) * S];
                g.strokeStyle = '#999'; g.lineWidth = 1; line(x0, base, x1, base);
                const step = k.H / 2, left = (x0 - cx) / S + k.cam(f.t), right = (x1 - cx) / S + k.cam(f.t);
                for (let m = Math.ceil(left / step) * step; m < right; m += step) { const [mx] = P(m, 0, f.t); line(mx, base, mx, base + 6); }
                g.strokeStyle = 'rgba(40,120,200,0.35)'; g.setLineDash([4, 4]);
                const sy = base - (k.H - k.ground) * S; line(x0, sy, x1, sy); g.setLineDash([]);
                drawBody(f, P, k, BODY, BODY_FAR, S, true);
                let anyDown = false;
                for (const l of legs) {
                    if (!downAt(l.foot, f.t)) continue;
                    anyDown = true;
                    const e = f.segs[l.c.start + l.c.n - 1], [fx] = P(e[2], e[3], f.t);
                    g.beginPath(); g.ellipse(fx, base, 9, 4, 0, 0, Math.PI * 2);
                    if (l.far) { g.strokeStyle = l.colour; g.lineWidth = 2.5; g.stroke(); } else { g.fillStyle = l.colour; g.fill(); }
                }
                if (!anyDown) text('all feet off the ground', PAD + cellW * i + 26, top, 13, '#c0392b', true);
            }
            return y + stripRows * stripH;
        }

        // When each foot is down, under the moments' numbers; shaded where
        // no foot is.
        function footBars(k, y) {
            const { r, t0, legs } = k, lx0 = PAD + 170, lx1 = W - PAD, rowH = 16;
            const tx = (t) => lx0 + (lx1 - lx0) * (t - t0) / CLOCK;
            text(`${r.name}: when each foot is on the ground over ${whole ? 'the take' : 'the stride'} (bar = down; numbers = the moments above)${rows.length > 1 ? `; every take's bars on one clock, so a shorter ${whole ? 'take' : 'stride'} ends sooner` : ''}`, PAD, y + 14, 14, '#222', true);
            const top = y + 22;
            g.strokeStyle = '#ccc'; g.lineWidth = 1; g.strokeRect(lx0, top - 1, tx(t0 + k.span) - lx0, legs.length * rowH + 2);
            g.fillStyle = 'rgba(192,57,43,0.12)';
            for (let t = t0; t < t0 + k.span; t += 1 / 480) if (!legs.some((l) => downAt(l.foot, t))) g.fillRect(tx(t), top, (lx1 - lx0) / (CLOCK * 480) + 0.5, legs.length * rowH);
            legs.forEach((l, li) => {
                text(l.label, PAD, top + li * rowH + 12, 12, l.colour);
                for (const [a, b] of l.foot.stance) {
                    const xa = tx(Math.max(a, t0)), xb = tx(Math.min(b, t0 + k.span));
                    if (xb <= xa) continue;
                    g.globalAlpha = l.far ? 0.45 : 1; g.fillStyle = l.colour; g.fillRect(xa, top + li * rowH + 3, xb - xa, rowH - 6); g.globalAlpha = 1;
                }
            });
            for (let n = 0; n < FRAMES; n++) {
                const x = tx(t0 + (k.span * n) / FRAMES);
                g.fillStyle = '#bbb'; g.fillRect(x, top - 2, 1, legs.length * rowH + 4);
                text(String(n + 1), x - 3, top + legs.length * rowH + 14, 11, '#888');
            }
            text('shaded: all feet off the ground', PAD, top + legs.length * rowH + 14, 11, '#c0392b');
            return y + barsH;
        }

        // The paths of the head, shoulders, hips and feet over a faint pose,
        // the body at its highest and lowest, and the back alone with its tilt
        // taken out (only its bend left).
        function paths(k, y) {
            const { r, t0, legs } = k;
            text(`${r.name}: paths of head, shoulders, hips and feet over ${whole ? 'the take' : 'the stride'}, a dot every 1/60 s; under them its body at its highest (blue) and lowest (red)`, PAD, y + 18, 15, '#222', true);
            y += 24;
            let lx = PAD;
            const key = (s, c) => { g.fillStyle = c; g.fillRect(lx, y + 4, 18, 4); text(s, lx + 24, y + 12, 13, c); g.font = '13px sans-serif'; lx += 24 + g.measureText(s).width + 24; };
            const note = (s, c) => { text(s, lx, y + 12, 13, c); g.font = '13px sans-serif'; lx += g.measureText(s).width + 24; };
            for (const [s, c] of [['head', '#c0392b'], ['shoulders', '#2471a3'], ['hips', '#d68910']]) key(s, c);
            const seen = new Set();
            for (const l of legs) if (!seen.has(l.place)) { seen.add(l.place); key(`${l.place || 'the'} feet`, l.colour); }
            note('far side pale', '#888');
            note('dashed: the height of its back standing still', 'rgba(40,120,200,0.9)');
            const pbase = y + pathH - 20, pcx = W / 2, PS = k.PS;
            const P = (x, yy, tt) => [pcx + (x - k.cam(tt)) * PS, pbase - (yy - k.ground) * PS];
            g.strokeStyle = '#999'; g.lineWidth = 1; line(PAD, pbase, W - PAD, pbase);
            g.strokeStyle = 'rgba(40,120,200,0.35)'; g.setLineDash([4, 4]);
            const sy = pbase - (k.H - k.ground) * PS; line(PAD, sy, W - PAD, sy); g.setLineDash([]);
            const sp = chainsOf(r.frames[0].segs)[0], t1 = t0 + k.span;
            const inSpan = r.frames.filter((f) => f.t >= t0 - 1e-9 && f.t <= t1 + 1e-9);
            const every = (dt, fn) => { let next = t0; for (const f of inSpan) if (f.t >= next - 1e-9) { fn(f); next += dt; } };
            // The body at its highest in the stride (blue) and its lowest (red),
            // by the height of its trunk's middle, at the same size: how far
            // apart the two are is how far it rises and falls.
            {
                const mid = (f) => { const s = f.segs; return (s[sp.start][1] + s[sp.start + Math.min(1, sp.n - 1)][3]) / 2; };
                let hi = inSpan[0], lo = inSpan[0];
                for (const f of inSpan) { if (mid(f) > mid(hi)) hi = f; if (mid(f) < mid(lo)) lo = f; }
                drawBody(lo, P, k, 'rgba(192,57,43,0.22)', 'rgba(192,57,43,0.08)', PS, false);
                drawBody(hi, P, k, 'rgba(36,113,163,0.22)', 'rgba(36,113,163,0.08)', PS, false);
            }
            if (sp.n >= 2) {
                g.lineWidth = 1.5;
                const bx = W - PAD - 260, by = pbase - (pathH - 40) * 0.45;
                let len0 = 0;
                g.strokeStyle = 'rgba(60,60,60,0.45)';
                every(1 / 30, (f) => {
                    const s = f.segs, p = [s[sp.start][0], s[sp.start][1]], m = [s[sp.start][2], s[sp.start][3]], c = [s[sp.start + 1][2], s[sp.start + 1][3]];
                    const ang = Math.atan2(c[1] - p[1], c[0] - p[0]);
                    len0 = len0 || Math.hypot(c[0] - p[0], c[1] - p[1]);
                    const Q = ([x, yy]) => {
                        const dx = x - p[0], dyy = yy - p[1];
                        const u = dx * Math.cos(-ang) - dyy * Math.sin(-ang), v = dx * Math.sin(-ang) + dyy * Math.cos(-ang);
                        return [bx + (u - len0 / 2) * PS, by - v * PS];
                    };
                    g.beginPath(); g.moveTo(...Q(p)); g.lineTo(...Q(m)); g.lineTo(...Q(c)); g.stroke();
                });
                text('its back alone, tilt taken out, same size:', bx - 130, by - 40, 12, '#555');
                text('bowing up = arching, down = hollowing; straight = stiff', bx - 130, by - 25, 12, '#555');
            }
            const pointsOf = (f) => {
                const s = f.segs, out = [
                    ['#c0392b', s[sp.start + sp.n - 1][2], s[sp.start + sp.n - 1][3]],
                    ['#2471a3', s[sp.start + Math.min(1, sp.n - 1)][2], s[sp.start + Math.min(1, sp.n - 1)][3]],
                    ['#d68910', s[sp.start][0], s[sp.start][1]],
                ];
                for (const l of legs) { const e = s[l.c.start + l.c.n - 1]; out.push([l.colour + (l.far ? '66' : ''), e[2], e[3]]); }
                return out;
            };
            const series = inSpan.map((f) => ({ t: f.t, pts: pointsOf(f) }));
            for (let p = 0; p < series[0].pts.length; p++) {
                const c = series[0].pts[p][0];
                g.strokeStyle = c; g.lineWidth = 2; g.beginPath();
                series.forEach((s, i) => { const [px, py] = P(s.pts[p][1], s.pts[p][2], s.t); if (i) g.lineTo(px, py); else g.moveTo(px, py); });
                g.stroke();
                g.fillStyle = c;
                let next = t0;
                for (const s of series) if (s.t >= next - 1e-9) { const [px, py] = P(s.pts[p][1], s.pts[p][2], s.t); g.beginPath(); g.arc(px, py, 2.6, 0, Math.PI * 2); g.fill(); next += 1 / 60; }
            }
            return y + pathH;
        }

        const img = g.getImageData(0, 0, W, Htot);
        if (opts.path) globalThis.bro.image.encodePngFile(opts.path, img.data, W, Htot, 4);
        return { width: W, height: Htot, data: img.data };
    }

    globalThis.__bro_chrono.strobe = strobe;
})();
