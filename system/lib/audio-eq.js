// The equalizer graph of the audio settings panel (system/settings/audio.html):
// a canvas drawing a curve's response (bro.audio.output.response) over the
// live output spectrum, with a node per band to drag (frequency and gain),
// wheel over (Q, or a cut's slope) and double-click (add a band on empty
// ground). Classic script: attaches window.EqGraph.
(function() {
    var MIN_HZ = 20, MAX_HZ = 20000;
    var GRID_HZ = [20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000];
    var LABEL_HZ = { 50: '50', 100: '100', 200: '200', 500: '500', 1000: '1k', 2000: '2k', 5000: '5k', 10000: '10k' };
    var GAINLESS = { lowcut: 1, highcut: 1, notch: 1, bandpass: 1 };
    var CHANNEL_COLOR = { both: '#40a0f0', left: '#f0a040', right: '#50d0a0', mid: '#c080f0', side: '#f070a0' };

    function EqGraph(canvas, opts) {
        this.canvas = canvas;
        this.ctx = canvas.getContext('2d');
        this.setSize(opts.width, opts.height);
        this.range = opts.range || 18;            // +- dB shown
        this.editable = opts.editable !== false;
        this.onChange = opts.onChange || function() {};
        this.onSelect = opts.onSelect || function() {};
        this.curve = { on: true, preamp: 0, bands: [] };
        this.selected = -1;
        this.drag = -1;
        this.spectrum = null;
        this.resp = null;
        this.bandResp = null;
        this.padL = 26; this.padB = 14;
        if (this.editable) this.wire();
    }

    EqGraph.prototype.setSize = function(w, h) {
        this.w = Math.max(120, Math.round(w));
        this.h = Math.max(40, Math.round(h));
        this.canvas.width = this.w;
        this.canvas.height = this.h;
        this.canvas.style.setProperty('width', this.w + 'px');
        this.canvas.style.setProperty('height', this.h + 'px');
    };
    // A new size (the panel grew or shrank): redraws at it.
    EqGraph.prototype.resize = function(w, h) {
        if (Math.round(w) === this.w && Math.round(h) === this.h) return;
        this.setSize(w, h);
        this.recompute();
    };

    EqGraph.prototype.x = function(f) {
        var t = Math.log(f / MIN_HZ) / Math.log(MAX_HZ / MIN_HZ);
        return this.padL + t * (this.w - this.padL - 2);
    };
    EqGraph.prototype.freqAt = function(x) {
        var t = (x - this.padL) / (this.w - this.padL - 2);
        return MIN_HZ * Math.pow(MAX_HZ / MIN_HZ, Math.max(0, Math.min(1, t)));
    };
    EqGraph.prototype.y = function(db) {
        var t = 0.5 - db / (2 * this.range);
        return 2 + Math.max(0, Math.min(1, t)) * (this.h - this.padB - 4);
    };
    EqGraph.prototype.gainAt = function(y) {
        var t = (y - 2) / (this.h - this.padB - 4);
        return (0.5 - t) * 2 * this.range;
    };

    // A new curve (from the settings); recomputes the response.
    EqGraph.prototype.setCurve = function(curve) {
        this.curve = { on: curve.on !== false, preamp: curve.preamp || 0, bands: (curve.bands || []).slice() };
        if (this.selected >= this.curve.bands.length) this.selected = this.curve.bands.length - 1;
        this.recompute();
    };

    EqGraph.prototype.recompute = function() {
        var bins = Math.floor((this.w - this.padL) / 2);
        try {
            this.resp = bro.audio.output.response({ on: true, preamp: this.curve.preamp, bands: this.curve.bands }, bins);
            var b = this.curve.bands[this.selected];
            this.bandResp = b ? bro.audio.output.response({ on: true, bands: [b] }, bins) : null;
        } catch (e) {
            this.resp = null;
            this.bandResp = null;
        }
        this.draw();
    };

    EqGraph.prototype.setSpectrum = function(spec) {
        this.spectrum = spec;
        this.draw();
    };

    EqGraph.prototype.select = function(i) {
        this.selected = i;
        this.recompute();
        this.onSelect(i);
    };

    EqGraph.prototype.nodePos = function(b) {
        var g = GAINLESS[b.type] ? 0 : (b.gain || 0);
        return { x: this.x(b.freq || 1000), y: this.y(g) };
    };

    EqGraph.prototype.hit = function(mx, my) {
        var best = -1, bestD = 100;
        for (var i = 0; i < this.curve.bands.length; i++) {
            var p = this.nodePos(this.curve.bands[i]);
            var d = (p.x - mx) * (p.x - mx) + (p.y - my) * (p.y - my);
            if (d < bestD) { bestD = d; best = i; }
        }
        return best;
    };

    EqGraph.prototype.local = function(e) {
        var r = this.canvas.getBoundingClientRect();
        return { x: e.clientX - r.left, y: e.clientY - r.top };
    };

    EqGraph.prototype.changed = function(final) {
        this.recompute();
        this.onChange(this.curve, final);
    };

    EqGraph.prototype.wire = function() {
        var self = this;
        var c = this.canvas;
        c.addEventListener('mousedown', function(e) {
            var p = self.local(e);
            var i = self.hit(p.x, p.y);
            if (i >= 0) { self.drag = i; self.select(i); }
        });
        c.addEventListener('mousemove', function(e) {
            if (self.drag < 0) return;
            var p = self.local(e);
            var b = self.curve.bands[self.drag];
            b.freq = Math.round(Math.max(MIN_HZ, Math.min(MAX_HZ, self.freqAt(p.x))) * 10) / 10;
            if (!GAINLESS[b.type]) b.gain = Math.round(Math.max(-self.range, Math.min(self.range, self.gainAt(p.y))) * 10) / 10;
            self.changed(false);
        });
        function end() {
            if (self.drag < 0) return;
            self.drag = -1;
            self.changed(true);
        }
        c.addEventListener('mouseup', end);
        c.addEventListener('mouseleave', end);
        c.addEventListener('wheel', function(e) {
            var p = self.local(e);
            var i = self.hit(p.x, p.y);
            if (i < 0) i = self.selected;
            if (i < 0) return;
            var b = self.curve.bands[i];
            var up = e.deltaY < 0;
            if (b.type === 'lowcut' || b.type === 'highcut') {
                var slopes = [6, 12, 18, 24, 36, 48];
                var k = slopes.indexOf(b.slope || 12);
                b.slope = slopes[Math.max(0, Math.min(slopes.length - 1, (k < 0 ? 1 : k) + (up ? 1 : -1)))];
            } else {
                b.q = Math.round(Math.max(0.1, Math.min(40, (b.q || 0.707) * (up ? 1.12 : 1 / 1.12))) * 1000) / 1000;
            }
            if (i !== self.selected) self.select(i);
            self.changed(true);
            if (e.preventDefault) e.preventDefault();
        });
        c.addEventListener('dblclick', function(e) {
            var p = self.local(e);
            if (self.hit(p.x, p.y) >= 0 || self.curve.bands.length >= 24) return;
            self.curve.bands.push({ type: 'bell', freq: Math.round(self.freqAt(p.x)),
                                    gain: Math.round(self.gainAt(p.y) * 10) / 10, q: 1, channel: 'both', on: true });
            self.selected = self.curve.bands.length - 1;
            self.changed(true);
            self.onSelect(self.selected);
        });
    };

    EqGraph.prototype.path = function(resp, values, offset) {
        var g = this.ctx;
        g.beginPath();
        for (var i = 0; i < resp.freqs.length; i++) {
            var x = this.x(resp.freqs[i]), y = this.y(values[i] + (offset || 0));
            if (i === 0) g.moveTo(x, y); else g.lineTo(x, y);
        }
    };

    EqGraph.prototype.draw = function() {
        var g = this.ctx, w = this.w, h = this.h;
        var top = 2, bottom = h - this.padB - 2;
        g.fillStyle = '#121416';
        g.fillRect(0, 0, w, h);

        // Spectrum: its own scale, -90..-6 dBFS over the plot's height.
        if (this.spectrum && this.spectrum.length) {
            var n = this.spectrum.length;
            g.beginPath();
            g.moveTo(this.padL, bottom);
            for (var s = 0; s < n; s++) {
                var f = MIN_HZ * Math.pow(MAX_HZ / MIN_HZ, (s + 0.5) / n);
                var t = Math.max(0, Math.min(1, (this.spectrum[s] + 90) / 84));
                g.lineTo(this.x(f), bottom - t * (bottom - top));
            }
            g.lineTo(w - 2, bottom);
            g.closePath();
            g.fillStyle = 'rgba(120, 140, 170, 0.16)';
            g.fill();
        }

        // Grid.
        g.lineWidth = 1;
        g.font = '10px system-ui, sans-serif';
        g.textBaseline = 'middle';
        for (var gi = 0; gi < GRID_HZ.length; gi++) {
            var gx = Math.round(this.x(GRID_HZ[gi])) + 0.5;
            g.strokeStyle = GRID_HZ[gi] === 1000 ? '#2c3238' : '#20252a';
            g.beginPath(); g.moveTo(gx, top); g.lineTo(gx, bottom); g.stroke();
            var lbl = LABEL_HZ[GRID_HZ[gi]];
            if (lbl) {
                g.fillStyle = '#5a636c';
                g.textAlign = 'center';
                g.fillText(lbl, gx, h - 7);
            }
        }
        // dB lines at least 18 px apart; the edges unlabelled (they clip).
        var steps = [3, 6, 12, 24];
        var pxPerDb = (bottom - top) / (2 * this.range), step = 24;
        for (var si = 0; si < steps.length; si++) if (steps[si] * pxPerDb >= 18) { step = steps[si]; break; }
        for (var db = -Math.floor(this.range / step) * step; db <= this.range; db += step) {
            var gy = Math.round(this.y(db)) + 0.5;
            g.strokeStyle = db === 0 ? '#3a424a' : '#20252a';
            g.beginPath(); g.moveTo(this.padL, gy); g.lineTo(w - 2, gy); g.stroke();
            if (gy - top < 6 || bottom - gy < 6) continue;
            g.fillStyle = '#5a636c';
            g.textAlign = 'right';
            g.fillText((db > 0 ? '+' : '') + db, this.padL - 4, gy);
        }

        var off = !this.curve.on;
        // The selected band alone, as a soft fill to the zero line.
        if (this.bandResp && this.selected >= 0) {
            var sb = this.curve.bands[this.selected];
            this.path(this.bandResp, this.bandResp.left);
            g.lineTo(this.x(MAX_HZ), this.y(0));
            g.lineTo(this.x(this.bandResp.freqs[0]), this.y(0));
            g.closePath();
            g.fillStyle = off || sb.on === false ? 'rgba(140,140,140,0.10)' : 'rgba(64,160,240,0.14)';
            g.fill();
        }

        // The whole curve; a second line where the ears differ.
        if (this.resp) {
            var differs = false;
            for (var k = 0; k < this.resp.left.length; k++)
                if (Math.abs(this.resp.left[k] - this.resp.right[k]) > 0.05) { differs = true; break; }
            if (!off && !differs) {   // a soft fill between the curve and 0 dB
                this.path(this.resp, this.resp.left);
                g.lineTo(this.x(this.resp.freqs[this.resp.freqs.length - 1]), this.y(0));
                g.lineTo(this.x(this.resp.freqs[0]), this.y(0));
                g.closePath();
                g.fillStyle = 'rgba(232, 238, 244, 0.07)';
                g.fill();
            }
            g.lineWidth = 2;
            g.strokeStyle = off ? '#5a636c' : (differs ? CHANNEL_COLOR.left : '#e8eef4');
            this.path(this.resp, this.resp.left);
            g.stroke();
            if (differs) {
                g.strokeStyle = off ? '#4a535c' : CHANNEL_COLOR.right;
                this.path(this.resp, this.resp.right);
                g.stroke();
            }
            g.lineWidth = 1;
        }

        // Nodes.
        g.textAlign = 'center';
        g.font = 'bold 10px system-ui, sans-serif';
        for (var i = 0; i < this.curve.bands.length; i++) {
            var b = this.curve.bands[i];
            var p = this.nodePos(b);
            var color = CHANNEL_COLOR[b.channel || 'both'] || CHANNEL_COLOR.both;
            var dim = off || b.on === false;
            var r = i === this.selected ? 8 : 6.5;
            g.beginPath();
            g.arc(p.x, p.y, r, 0, Math.PI * 2);
            g.fillStyle = dim ? '#2a2e33' : (i === this.selected ? color : '#1b2a38');
            g.fill();
            g.lineWidth = 1.5;
            g.strokeStyle = dim ? '#5a636c' : color;
            g.stroke();
            g.lineWidth = 1;
            if (this.editable) {
                g.fillStyle = i === this.selected && !dim ? '#0d1013' : (dim ? '#7a838c' : '#d8e4ee');
                g.fillText(String(i + 1), p.x, p.y + 0.5);
            }
        }
        if (this.editable && this.curve.bands.length === 0) {
            g.fillStyle = '#5a636c';
            g.textAlign = 'center';
            g.font = '12px system-ui, sans-serif';
            g.fillText('Double-click to add a band', (this.padL + w) / 2, this.y(0) - 14);
        }
    };

    window.EqGraph = EqGraph;
})();
