// Plots of the audio settings panel (system/settings/audio.html), on canvas:
// HistoryPlot (the last seconds of loudness in and out and each dynamics
// stage's gain), TransferPlot (night mode's law with where the sound is now),
// and AudiogramEditor (hearing compensation per ear, drawn as an audiogram).
// Classic script: attaches window.AudioPlots.
(function() {
    var FONT = '10px system-ui, sans-serif';
    var BG = '#141619', GRID = '#22262b', GRID_STRONG = '#30363d', TEXT = '#6b737c';

    function sizeCanvas(c, w, h) {
        c.width = Math.max(40, Math.round(w));
        c.height = Math.max(30, Math.round(h));
        c.style.setProperty('width', c.width + 'px');
        c.style.setProperty('height', c.height + 'px');
    }

    // A dashed line by hand (short strokes), so it does not depend on setLineDash.
    function dashed(g, x0, y0, x1, y1, on, off) {
        var dx = x1 - x0, dy = y1 - y0, len = Math.sqrt(dx * dx + dy * dy);
        if (len < 1) return;
        var ux = dx / len, uy = dy / len;
        g.beginPath();
        for (var d = 0; d < len; d += on + off) {
            var e = Math.min(len, d + on);
            g.moveTo(x0 + ux * d, y0 + uy * d);
            g.lineTo(x0 + ux * e, y0 + uy * e);
        }
        g.stroke();
    }

    // ── HistoryPlot ───────────────────────────────────────────────────────
    // Two lanes over the same seconds: loudness (LUFS) above, gains (dB)
    // below. push(meters) once per tick.
    var TRACES = [
        { key: 'in', label: 'Loudness in', color: '#7d8791', lane: 0 },
        { key: 'out', label: 'out', color: '#e8eef4', lane: 0 },
        { key: 'night', label: 'Night mode', color: '#f0a050', lane: 1 },
        { key: 'lev', label: 'Leveller', color: '#4cc38a', lane: 1 },
        { key: 'lim', label: 'Limiter', color: '#ff6b6b', lane: 1 }
    ];

    function HistoryPlot(canvas, opts) {
        this.canvas = canvas;
        this.g = canvas.getContext('2d');
        this.seconds = opts.seconds || 10;
        this.perSecond = opts.perSecond || 20;
        this.n = this.seconds * this.perSecond;
        this.data = {};
        for (var i = 0; i < TRACES.length; i++) this.data[TRACES[i].key] = [];
        this.resize(opts.width, opts.height);
    }
    HistoryPlot.TRACES = TRACES;
    HistoryPlot.prototype.resize = function(w, h) {
        sizeCanvas(this.canvas, w, h);
        this.w = this.canvas.width;
        this.h = this.canvas.height;
        this.draw();
    };
    // Take a tick's meters; draws only when `draw` (its tab is showing).
    HistoryPlot.prototype.push = function(m, draw) {
        var v = {
            'in': m.active ? m.loudnessIn : -120, out: m.active ? m.loudness : -120,
            night: m.nightMode ? m.nightMode.gain : 0, lev: m.leveller || 0, lim: m.limiter || 0
        };
        for (var k in v) {
            var a = this.data[k];
            a.push(v[k]);
            if (a.length > this.n) a.shift();
        }
        if (draw) this.draw();
    };
    HistoryPlot.prototype.draw = function() {
        var g = this.g, w = this.w, h = this.h;
        var padL = 34, padR = 6, top = 18, split = Math.round(top + (h - top - 14) * 0.6), bottom = h - 14;
        g.fillStyle = BG;
        g.fillRect(0, 0, w, h);
        g.font = FONT;
        g.textBaseline = 'middle';
        var self = this;
        function x(i, len) { return padL + (w - padL - padR) * (i + self.n - len) / (self.n - 1); }
        function yLoud(v) { var t = Math.max(0, Math.min(1, (v + 60) / 60)); return split - 4 - t * (split - 4 - top); }
        function yGain(v) { var t = Math.max(-1, Math.min(1, v / 18)); return (split + 6 + bottom) / 2 - t * (bottom - split - 6) / 2; }

        // Grid: loudness every 12, gains at -12, 0, +12; seconds along.
        g.lineWidth = 1;
        g.textAlign = 'right';
        [-48, -36, -24, -12].forEach(function(v) {
            var y = Math.round(yLoud(v)) + 0.5;
            g.strokeStyle = GRID;
            g.beginPath(); g.moveTo(padL, y); g.lineTo(w - padR, y); g.stroke();
            g.fillStyle = TEXT;
            g.fillText(String(v), padL - 5, y);
        });
        [-12, 0, 12].forEach(function(v) {
            var y = Math.round(yGain(v)) + 0.5;
            g.strokeStyle = v === 0 ? GRID_STRONG : GRID;
            g.beginPath(); g.moveTo(padL, y); g.lineTo(w - padR, y); g.stroke();
            g.fillStyle = TEXT;
            g.fillText((v > 0 ? '+' : '') + v, padL - 5, y);
        });
        g.textAlign = 'center';
        for (var s = 0; s <= this.seconds; s += 2) {
            var sx = Math.round(padL + (w - padL - padR) * (1 - s / this.seconds)) + 0.5;
            g.strokeStyle = GRID;
            g.beginPath(); g.moveTo(sx, top); g.lineTo(sx, bottom); g.stroke();
            g.fillStyle = TEXT;
            g.fillText(s === 0 ? 'now' : '-' + s + ' s', sx, h - 6);
        }
        g.textAlign = 'left';
        g.fillStyle = TEXT;
        g.fillText('LUFS', 2, top - 8);
        g.fillText('dB', 2, split + 4);

        // Traces: the in loudness under, the rest over.
        for (var t = 0; t < TRACES.length; t++) {
            var tr = TRACES[t], a = this.data[tr.key];
            if (a.length < 2) continue;
            g.strokeStyle = tr.color;
            g.lineWidth = tr.key === 'out' ? 2 : 1.5;
            g.beginPath();
            var started = false;
            for (var i = 0; i < a.length; i++) {
                var v = a[i];
                if (tr.lane === 0 && v < -69) { started = false; continue; }   // silence: a gap
                var px = x(i, a.length), py = tr.lane === 0 ? yLoud(v) : yGain(v);
                if (!started) { g.moveTo(px, py); started = true; } else g.lineTo(px, py);
            }
            g.stroke();
        }
        g.lineWidth = 1;

        // Legend across the top.
        var lx = padL;
        for (var k = 0; k < TRACES.length; k++) {
            g.fillStyle = TRACES[k].color;
            g.fillRect(lx, top - 11, 10, 3);
            g.fillStyle = '#a7adb4';
            g.fillText(TRACES[k].label, lx + 14, top - 9);
            lx += 22 + g.measureText(TRACES[k].label).width;
        }
    };

    // ── TransferPlot ──────────────────────────────────────────────────────
    // Night mode's law: a moment's level in (across) against out (up), the
    // mix's running level marked, a dot where the sound is now.
    function TransferPlot(canvas, opts) {
        this.canvas = canvas;
        this.g = canvas.getContext('2d');
        this.curve = null;
        this.ref = -30;
        this.now = null;
        this.on = true;
        this.resize(opts.width, opts.height);
    }
    TransferPlot.prototype.resize = function(w, h) {
        sizeCanvas(this.canvas, w, h);
        this.w = this.canvas.width;
        this.h = this.canvas.height;
        this.draw();
    };
    // The law against a mix at refDb (bro.audio.output.nightCurve).
    TransferPlot.prototype.recompute = function(refDb) {
        if (refDb !== undefined) this.ref = refDb;
        try { this.curve = bro.audio.output.nightCurve(this.ref, -80, 0, 81); } catch (e) { this.curve = null; }
        this.draw();
    };
    // The moment now: {level, reference, gain} from meters().nightMode.
    TransferPlot.prototype.setNow = function(nm) {
        var live = nm && nm.reference > -119;
        if (live && Math.abs(nm.reference - this.ref) > 0.5) { this.now = nm; this.recompute(nm.reference); return; }
        this.now = live ? nm : null;
        this.draw();
    };
    TransferPlot.prototype.draw = function() {
        var g = this.g, w = this.w, h = this.h;
        var padL = 30, padB = 18, top = 6, right = w - 6, bottom = h - padB;
        function px(db) { return padL + (right - padL) * (db + 80) / 80; }
        function py(db) { return bottom - (bottom - top) * Math.max(0, Math.min(1, (db + 80) / 80)); }
        g.fillStyle = BG;
        g.fillRect(0, 0, w, h);
        g.font = FONT;
        g.textBaseline = 'middle';
        g.lineWidth = 1;
        for (var v = -80; v <= 0; v += 20) {
            var gx = Math.round(px(v)) + 0.5, gy = Math.round(py(v)) + 0.5;
            g.strokeStyle = GRID;
            g.beginPath(); g.moveTo(gx, top); g.lineTo(gx, bottom); g.stroke();
            g.beginPath(); g.moveTo(padL, gy); g.lineTo(right, gy); g.stroke();
            g.fillStyle = TEXT;
            g.textAlign = 'center';
            g.fillText(String(v), gx, h - 8);
            g.textAlign = 'right';
            if (v > -80) g.fillText(String(v), padL - 4, gy);
        }
        // Unchanged, for comparison.
        g.strokeStyle = '#3a414a';
        dashed(g, px(-80), py(-80), px(0), py(0), 4, 4);
        // The mix's level.
        var rx = Math.round(px(this.ref)) + 0.5;
        g.strokeStyle = '#4a5562';
        dashed(g, rx, top, rx, bottom, 2, 3);
        g.fillStyle = '#8b939c';
        g.textAlign = 'left';
        g.fillText('mix', rx + 3, top + 8);
        // The law.
        if (this.curve) {
            g.strokeStyle = this.on ? '#f0a050' : '#5a636c';
            g.lineWidth = 2;
            g.beginPath();
            for (var i = 0; i < this.curve.levels.length; i++) {
                var lv = this.curve.levels[i], o = lv + this.curve.gains[i];
                if (i === 0) g.moveTo(px(lv), py(o)); else g.lineTo(px(lv), py(o));
            }
            g.stroke();
            g.lineWidth = 1;
        }
        // Now.
        if (this.now && this.on && this.now.level > -80) {
            var nx = px(this.now.level), ny = py(this.now.level + this.now.gain);
            g.beginPath();
            g.arc(nx, ny, 5, 0, Math.PI * 2);
            g.fillStyle = '#ffffff';
            g.fill();
        }
        g.fillStyle = TEXT;
        g.textAlign = 'left';
        g.fillText('out', 2, top + 4);
        g.textAlign = 'right';
        g.fillText('in (dBFS)', right, bottom - 8);
    };

    // ── AudiogramEditor ───────────────────────────────────────────────────
    // Each ear's compensation at the audiogram frequencies, drawn as an
    // audiogram is: more down where you hear less, O for the right ear and X
    // for the left. Drag a mark up or down; click a column to place the
    // active ear's mark there. opts.onChange(ear, index, value, final).
    var EAR_COLOR = { left: '#5aa9ff', right: '#ff6b6b' };
    var MIN_DB = -12, MAX_DB = 24;

    function AudiogramEditor(canvas, opts) {
        this.canvas = canvas;
        this.g = canvas.getContext('2d');
        this.hz = opts.hz;
        this.values = { left: [], right: [] };
        this.measured = null;
        this.active = 'both';
        this.on = true;
        this.onChange = opts.onChange || function() {};
        this.drag = null;
        this.resize(opts.width, opts.height);
        this.wire();
    }
    AudiogramEditor.prototype.resize = function(w, h) {
        sizeCanvas(this.canvas, w, h);
        this.w = this.canvas.width;
        this.h = this.canvas.height;
        this.draw();
    };
    AudiogramEditor.prototype.layout = function() {
        return { padL: 34, right: this.w - 14, top: 22, bottom: this.h - 8 };
    };
    // Octave spacing, as audiograms are drawn (3 and 6 kHz fall between).
    AudiogramEditor.prototype.x = function(i) {
        var L = this.layout();
        var span = Math.log(this.hz[this.hz.length - 1] / this.hz[0]) / Math.LN2;
        return L.padL + 10 + (L.right - L.padL - 20) * (Math.log(this.hz[i] / this.hz[0]) / Math.LN2) / span;
    };
    AudiogramEditor.prototype.y = function(db) {
        var L = this.layout();
        return L.top + (L.bottom - L.top) * (Math.max(MIN_DB, Math.min(MAX_DB, db)) - MIN_DB) / (MAX_DB - MIN_DB);
    };
    AudiogramEditor.prototype.dbAt = function(y) {
        var L = this.layout();
        var v = MIN_DB + (y - L.top) / (L.bottom - L.top) * (MAX_DB - MIN_DB);
        return Math.round(Math.max(MIN_DB, Math.min(MAX_DB, v)) * 2) / 2;
    };
    AudiogramEditor.prototype.set = function(left, right) {
        this.values = { left: left.slice(), right: right.slice() };
        this.draw();
    };
    AudiogramEditor.prototype.setMeasured = function(m) { this.measured = m; this.draw(); };
    AudiogramEditor.prototype.ears = function() {
        return this.active === 'both' ? ['left', 'right'] : [this.active];
    };
    AudiogramEditor.prototype.local = function(e) {
        var r = this.canvas.getBoundingClientRect();
        return { x: e.clientX - r.left, y: e.clientY - r.top };
    };
    AudiogramEditor.prototype.column = function(x) {
        var best = -1, bestD = 1e9;
        for (var i = 0; i < this.hz.length; i++) {
            var d = Math.abs(this.x(i) - x);
            if (d < bestD) { bestD = d; best = i; }
        }
        return bestD < 22 ? best : -1;
    };
    AudiogramEditor.prototype.put = function(i, y, final) {
        var v = this.dbAt(y), ears = this.ears();
        for (var k = 0; k < ears.length; k++) {
            this.values[ears[k]][i] = v;
            this.onChange(ears[k], i, v, final);
        }
        this.draw();
    };
    AudiogramEditor.prototype.wire = function() {
        var self = this;
        this.canvas.addEventListener('mousedown', function(e) {
            var p = self.local(e), i = self.column(p.x);
            if (i < 0) return;
            self.drag = i;
            self.put(i, p.y, false);
        });
        this.canvas.addEventListener('mousemove', function(e) {
            if (self.drag === null) return;
            self.put(self.drag, self.local(e).y, false);
        });
        var end = function(e) {
            if (self.drag === null) return;
            self.put(self.drag, self.local(e).y, true);
            self.drag = null;
        };
        this.canvas.addEventListener('mouseup', end);
        this.canvas.addEventListener('mouseleave', end);
    };
    AudiogramEditor.prototype.mark = function(ear, x, y, dim) {
        var g = this.g;
        g.strokeStyle = dim ? '#4a525b' : EAR_COLOR[ear];
        g.lineWidth = 2;
        g.beginPath();
        if (ear === 'right') g.arc(x, y, 5.5, 0, Math.PI * 2);
        else { g.moveTo(x - 5, y - 5); g.lineTo(x + 5, y + 5); g.moveTo(x + 5, y - 5); g.lineTo(x - 5, y + 5); }
        g.stroke();
        g.lineWidth = 1;
    };
    AudiogramEditor.prototype.draw = function() {
        var g = this.g, w = this.w, h = this.h, L = this.layout(), self = this;
        g.fillStyle = BG;
        g.fillRect(0, 0, w, h);
        g.font = FONT;
        g.textBaseline = 'middle';
        // Rows every 6 dB; 0 (as heard, nothing changed) stronger.
        for (var db = MIN_DB; db <= MAX_DB; db += 6) {
            var gy = Math.round(this.y(db)) + 0.5;
            g.strokeStyle = db === 0 ? GRID_STRONG : GRID;
            g.beginPath(); g.moveTo(L.padL, gy); g.lineTo(L.right, gy); g.stroke();
            g.fillStyle = TEXT;
            g.textAlign = 'right';
            g.fillText((db > 0 ? '+' : '') + db, L.padL - 5, gy);
        }
        g.textAlign = 'center';
        for (var i = 0; i < this.hz.length; i++) {
            var gx = Math.round(this.x(i)) + 0.5;
            g.strokeStyle = GRID;
            g.beginPath(); g.moveTo(gx, L.top); g.lineTo(gx, L.bottom); g.stroke();
            g.fillStyle = '#8b939c';
            var f = this.hz[i];
            g.fillText(f >= 1000 ? (f / 1000) + 'k' : String(f), gx, 9);
        }
        // A test's thresholds, faint, behind.
        if (this.measured) {
            ['left', 'right'].forEach(function(ear) {
                var m = self.measured[ear];
                if (!m) return;
                for (var j = 0; j < m.length; j++) if (m[j] !== null && m[j] !== undefined) self.mark(ear, self.x(j), self.y(m[j]), true);
            });
        }
        // Each ear: a line through its marks, the inactive ear dimmer.
        ['left', 'right'].forEach(function(ear) {
            var v = self.values[ear];
            var dim = !self.on || (self.active !== 'both' && self.active !== ear);
            g.strokeStyle = dim ? '#3a414a' : EAR_COLOR[ear];
            g.lineWidth = 1.5;
            g.beginPath();
            for (var j = 0; j < self.hz.length; j++) {
                var x = self.x(j), y = self.y(v[j] || 0);
                if (j === 0) g.moveTo(x, y); else g.lineTo(x, y);
            }
            g.stroke();
            for (var k = 0; k < self.hz.length; k++) self.mark(ear, self.x(k), self.y(v[k] || 0), dim);
        });
    };

    window.AudioPlots = { HistoryPlot: HistoryPlot, TransferPlot: TransferPlot, AudiogramEditor: AudiogramEditor };
})();
