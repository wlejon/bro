// bro.lottie (docs/lottie-api.js) over the natives on `__bro_lottie`
// (native_lottie.cpp): animations, what plays them on a canvas, and the
// <bro-lottie> element. Everything that plays shares one frame callback.

(function () {
    const g = globalThis;
    const N = g.__bro_lottie;
    const num = (v, or) => (typeof v === 'number' && !Number.isNaN(v) ? v : or);
    const clamp = (v, a, b) => (v < a ? a : v > b ? b : v);
    const EDGE = 0.001;   // an animation ends before its last frame's number

    // ---- animations -------------------------------------------------------------

    class LottieAnimation {
        constructor(data) {
            this._data = data;
            this._edits = 0;
            this._info = N.info(data);
        }

        get name() { return this._info.name; }
        get width() { return this._info.width; }
        get height() { return this._info.height; }
        get frameRate() { return this._info.frameRate; }
        get totalFrames() { return this._info.lastFrame - this._info.firstFrame; }
        get duration() { return this.totalFrames / this.frameRate; }
        // Frames are counted from 0 here, whatever the file starts at.
        get markers() { return this._info.markers.map((m) => ({ name: m.name, start: m.start - this._info.firstFrame, duration: m.duration })); }
        get layers() { return this._info.layers.slice(); }
        get animations() { return this._info.animations.slice(); }
        get unsupported() { return this._info.unsupported.slice(); }

        parts() { return N.named(this._data); }
        clone() { return new LottieAnimation(N.copy(this._data)); }

        setColor(where, color, paint) { return this._edited(N.setColour(this._data, where, color, paint || '')); }
        swapColor(from, to) { return this._edited(N.swapColour(this._data, from, to)); }
        setText(where, text) { return this._edited(N.setText(this._data, where, String(text))); }
        hide(where) { return this._edited(N.setHidden(this._data, where, true)); }
        show(where) { return this._edited(N.setHidden(this._data, where, false)); }
        _edited(changed) {
            if (changed) this._edits++;
            return changed;
        }

        // A marker's name, or [first, last], as frames.
        _range(segment) {
            const all = this.totalFrames;
            if (segment === undefined || segment === null || segment === '') return [0, all];
            if (typeof segment === 'string') {
                const m = this.markers.find((x) => x.name === segment);
                if (m) return [clamp(m.start, 0, all), m.duration > 0 ? clamp(m.start + m.duration, 0, all) : all];
                const pair = segment.split(/[\s,]+/).map(Number);
                if (pair.length !== 2 || pair.some(Number.isNaN)) {
                    throw new RangeError(`bro.lottie: there is no marker '${segment}'; there are ${this.markers.map((x) => `'${x.name}'`).join(', ') || 'none'}`);
                }
                segment = pair;
            }
            const a = clamp(num(segment[0], 0), 0, all), b = clamp(num(segment[1], all), 0, all);
            return a <= b ? [a, b] : [b, a];
        }

        // Frame `frame` in the box { x, y, width, height } (its own size without one).
        draw(ctx, frame, box) {
            const b = box || {}, w = num(b.width, this.width), h = num(b.height, this.height);
            const at = this._info.firstFrame + clamp(num(frame, 0), 0, this.totalFrames - EDGE);
            const fit = b.fit || 'contain';
            let sx = w / this.width, sy = h / this.height;
            if (fit === 'contain') sx = sy = Math.min(sx, sy);
            else if (fit === 'cover') sx = sy = Math.max(sx, sy);
            else if (fit === 'none') sx = sy = 1;
            else if (fit !== 'fill') throw new TypeError(`bro.lottie: fit is contain, cover, fill or none, not '${fit}'`);
            ctx.save();
            ctx.translate(num(b.x, 0) + (w - this.width * sx) / 2, num(b.y, 0) + (h - this.height * sy) / 2);
            ctx.scale(sx, sy);
            N.draw(ctx, this._data, at);
            ctx.restore();
        }

        play(target, options) { return new LottiePlayer(this, target, options); }
    }

    const isBytes = (v) => v instanceof ArrayBuffer || ArrayBuffer.isView(v);
    const isUrl = (s) => /^(https?|blob|data|bro|file):/i.test(s);

    function open(source, options) {
        const id = (options && options.animation) || '';
        if (source instanceof LottieAnimation) return source;
        if (isBytes(source)) return new LottieAnimation(N.readBytes(source, id));
        if (typeof source === 'string') return new LottieAnimation(/^\s*\{/.test(source) ? N.readBytes(source, id) : N.readFile(source, id));
        if (source && typeof source === 'object') return new LottieAnimation(N.readBytes(JSON.stringify(source), id));
        throw new TypeError('bro.lottie: a path, JSON, an object or bytes are needed');
    }

    async function load(source, options) {
        if (typeof source !== 'string' || !isUrl(source)) return open(source, options);
        const r = await g.fetch(source);
        if (!r.ok) throw new Error(`bro.lottie: '${source}' answered ${r.status}`);
        return open(new Uint8Array(await r.arrayBuffer()), options);
    }

    // ---- players ------------------------------------------------------------------

    const playing = new Set();
    let frame = 0, last = 0;

    function tick(t) {
        frame = 0;
        const step = last ? Math.max(0, t - last) / 1000 : 0;
        last = t;
        for (const p of [...playing]) p._advance(step);
        if (playing.size) wake();
        else last = 0;
    }
    function wake() {
        if (!frame && g.requestAnimationFrame) frame = g.requestAnimationFrame(tick);
    }

    class LottiePlayer {
        constructor(animation, target, options) {
            const o = options || {};
            if (!target) throw new TypeError('bro.lottie: a canvas, or an element to put one in, is needed');
            this.animation = animation;
            this.speed = num(o.speed, 1);
            this.loop = o.loop === undefined ? true : o.loop;
            this.fit = o.fit || 'contain';
            this.background = o.background || null;
            this._range = animation._range(o.segment);
            this._at = this.speed < 0 ? this._range[1] : this._range[0];
            this._loops = 0;
            this._heard = new Map();
            this._seen = true;
            this._redraw = 0;
            this._drawn = '';
            this._own = typeof target.getContext !== 'function';
            if (this._own) this._mount(target);
            else this.canvas = target;
            this._watch();
            if (o.autoplay === false) this._later();
            else this.play();
        }

        // A canvas of the player's own fills the element given.
        _mount(host) {
            const c = g.document.createElement('canvas');
            c.style.cssText = 'display:block;width:100%;height:100%';
            host.appendChild(c);
            this.canvas = c;
            this._fitCanvas();
            if (g.ResizeObserver) {
                this._sizes = new g.ResizeObserver(() => {
                    if (this._fitCanvas()) this.draw();
                });
                this._sizes.observe(c);
            }
        }
        _fitCanvas() {
            const c = this.canvas, r = g.devicePixelRatio || 1;
            const w = Math.max(1, Math.round((c.clientWidth || this.animation.width) * r));
            const h = Math.max(1, Math.round((c.clientHeight || this.animation.height) * r));
            if (c.width === w && c.height === h) return false;
            c.width = w;
            c.height = h;
            this._drawn = '';
            return true;
        }
        // One out of sight keeps time and draws nothing.
        _watch() {
            if (!g.IntersectionObserver || !this.canvas.isConnected) return;
            this._sight = new g.IntersectionObserver((entries) => {
                this._seen = entries[entries.length - 1].isIntersecting;
                if (this._seen) this.draw();
            });
            this._sight.observe(this.canvas);
        }

        get currentFrame() { return this._at; }
        set currentFrame(f) { this.seek(f); }
        get currentTime() { return this._at / this.animation.frameRate; }
        set currentTime(s) { this.seek(s * this.animation.frameRate); }
        get duration() { return (this._range[1] - this._range[0]) / this.animation.frameRate; }
        get paused() { return !playing.has(this); }
        get segment() { return this._range.slice(); }
        set segment(s) {
            this._range = this.animation._range(s);
            this._at = clamp(this._at, this._range[0], this._range[1]);
            this._later();
        }

        play() {
            if (this._closed || !this.paused) return this;
            const [a, b] = this._range;
            if (this.speed >= 0 ? this._at >= b : this._at <= a) this._at = this.speed >= 0 ? a : b;
            this._loops = 0;
            playing.add(this);
            this._later();
            wake();
            return this;
        }
        pause() {
            playing.delete(this);
            return this;
        }
        stop() {
            this.pause();
            return this.seek(this.speed < 0 ? this._range[1] : this._range[0]);
        }
        /** To a frame, or to where a marker starts. */
        seek(to) {
            const f = typeof to === 'string' ? this.animation._range(to)[0] : num(to, 0);
            this._at = clamp(f, 0, this.animation.totalFrames);
            this._later();
            return this;
        }
        /** Plays a marker or [first, last]; `loop` as the option. */
        playSegment(segment, loop) {
            this._range = this.animation._range(segment);
            if (loop !== undefined) this.loop = loop;
            this._at = this.speed < 0 ? this._range[1] : this._range[0];
            this.pause();
            return this.play();
        }

        on(type, fn) {
            if (!this._heard.has(type)) this._heard.set(type, new Set());
            this._heard.get(type).add(fn);
            return () => this._heard.get(type).delete(fn);
        }
        _say(type, detail) {
            const fns = this._heard.get(type);
            if (fns) for (const fn of [...fns]) fn(detail);
        }

        _advance(seconds) {
            const [a, b] = this._range, length = b - a;
            let at = this._at + seconds * this.speed * this.animation.frameRate;
            const over = this.speed >= 0 ? at >= b : at <= a;
            if (over && this.speed !== 0) {
                const turns = length > 0 ? Math.floor((this.speed > 0 ? at - a : b - at) / length) : 1;
                const most = this.loop === true ? Infinity : this.loop === false ? 0 : num(this.loop, 0);
                if (length > 0 && this._loops + turns <= most) {
                    this._loops += turns;
                    at = this.speed > 0 ? a + ((at - a) % length) : b - ((b - at) % length);
                    this._at = at;
                    this._say('loop', this._loops);
                } else {
                    this._at = this.speed > 0 ? b : a;
                    this.pause();
                    this.draw();
                    this._say('complete');
                    return;
                }
            } else {
                this._at = at;
            }
            this.draw();
        }

        _later() {
            if (this._redraw || this._closed) return;
            if (!g.requestAnimationFrame) {
                this.draw();
                return;
            }
            this._redraw = g.requestAnimationFrame(() => {
                this._redraw = 0;
                this.draw();
            });
        }

        /** Draws where it is now; nothing where the canvas has that already. */
        draw() {
            if (this._closed || !this._seen) return;
            const c = this.canvas, still = [this._at, c.width, c.height, this.animation._edits, this.fit, this.background].join();
            if (still === this._drawn) return;
            this._drawn = still;
            const ctx = this._ctx || (this._ctx = c.getContext('2d'));
            ctx.save();
            ctx.setTransform(1, 0, 0, 1, 0, 0);
            ctx.clearRect(0, 0, c.width, c.height);
            if (this.background) {
                ctx.fillStyle = this.background;
                ctx.fillRect(0, 0, c.width, c.height);
            }
            this.animation.draw(ctx, this._at, { width: c.width, height: c.height, fit: this.fit });
            ctx.restore();
            this._say('frame', this._at);
        }

        setColor(...a) { return this._changed(this.animation.setColor(...a)); }
        swapColor(...a) { return this._changed(this.animation.swapColor(...a)); }
        setText(...a) { return this._changed(this.animation.setText(...a)); }
        _changed(n) {
            if (n) this._later();
            return n;
        }

        close() {
            this.pause();
            this._closed = true;
            if (this._redraw) g.cancelAnimationFrame(this._redraw);
            if (this._sizes) this._sizes.disconnect();
            if (this._sight) this._sight.disconnect();
            if (this._own) this.canvas.remove();
        }
    }

    // ---- <bro-lottie> ------------------------------------------------------------------

    function defineElement() {
        class BroLottie extends g.HTMLElement {
            static get observedAttributes() { return ['src', 'animation', 'loop', 'speed', 'segment', 'fit', 'background']; }

            constructor() {
                super();
                this.animation = null;
                this.player = null;
                this._turn = 0;
            }

            connectedCallback() {
                if (!this._box) {
                    this._box = this.attachShadow({ mode: 'closed' });
                    const style = g.document.createElement('style');
                    style.textContent = ':host{display:inline-block}div{width:100%;height:100%}';
                    this._holder = g.document.createElement('div');
                    this._box.append(style, this._holder);
                }
                if (this.animation) this._start();
                else this._load();
            }
            disconnectedCallback() {
                if (!this.player) return;
                this._resume = { at: this.player.currentFrame, paused: this.player.paused };
                this.player.close();
                this.player = null;
            }
            attributeChangedCallback(name, before, now) {
                if (before === now || !this._box) return;
                if (name === 'src' || name === 'animation') {
                    this._load();
                    return;
                }
                const p = this.player;
                if (!p) return;
                if (name === 'loop') p.loop = this._loop();
                else if (name === 'speed') p.speed = num(parseFloat(now), 1);
                else if (name === 'segment') p.segment = now;
                else if (name === 'fit') p.fit = now || 'contain';
                else p.background = now;
                p._later();
            }

            get src() { return this.getAttribute('src') || ''; }
            set src(v) { this.setAttribute('src', v); }
            get autoplay() { return this.hasAttribute('autoplay'); }
            set autoplay(v) { this.toggleAttribute('autoplay', !!v); }
            get loop() { return this.hasAttribute('loop'); }
            set loop(v) { this.toggleAttribute('loop', !!v); }

            _loop() {
                const v = this.getAttribute('loop');
                return v === null ? false : v === '' || v === 'true' ? true : v === 'false' ? false : num(parseFloat(v), true);
            }

            async _load() {
                const turn = ++this._turn, src = this.src;
                if (this.player) this.player.close();
                this.player = null;
                this.animation = null;
                if (!src) return;
                try {
                    const a = await load(src, { animation: this.getAttribute('animation') || '' });
                    if (turn !== this._turn) return;
                    this.animation = a;
                    this._resume = null;
                    if (this.isConnected) this._start();
                    this.dispatchEvent(new g.Event('load'));
                } catch (e) {
                    if (turn !== this._turn) return;
                    const event = new g.Event('error');
                    event.error = e;
                    event.message = e && e.message;
                    this.dispatchEvent(event);
                }
            }

            _start() {
                const a = this.animation;
                // Its own size where the page gives none, as an image has.
                if (!this.style.width && !this.clientWidth) this._holder.style.width = a.width + 'px';
                if (!this.style.height && !this.clientHeight) this._holder.style.height = a.height + 'px';
                const was = this._resume;
                this.player = a.play(this._holder, {
                    loop: this._loop(),
                    speed: num(parseFloat(this.getAttribute('speed')), 1),
                    segment: this.getAttribute('segment') || undefined,
                    fit: this.getAttribute('fit') || 'contain',
                    background: this.getAttribute('background'),
                    autoplay: was ? !was.paused : this.autoplay,
                });
                if (was) this.player.seek(was.at);
                for (const type of ['complete', 'loop']) this.player.on(type, () => this.dispatchEvent(new g.Event(type)));
            }

            play() { if (this.player) this.player.play(); }
            pause() { if (this.player) this.player.pause(); }
            stop() { if (this.player) this.player.stop(); }
            seek(to) { if (this.player) this.player.seek(to); }
        }
        g.customElements.define('bro-lottie', BroLottie);
    }

    bro.lottie = {
        load,
        open,
        LottieAnimation,
        LottiePlayer,
    };
    if (g.customElements && g.HTMLElement && !g.customElements.get('bro-lottie')) defineElement();
})();
