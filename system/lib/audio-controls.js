// Controls for the audio settings panel (system/settings/audio.html): rows
// bound to `audio.*` settings keys (docs/settings.md "Audio output"), with
// writes throttled while a control is dragged (bro.settings.set saves the
// file each time), and meter bars. Classic script: attaches window.AudioUI.
(function() {
    var pending = {};
    var timer = 0;
    var THROTTLE_MS = 60;
    var refreshers = [];

    function flush() {
        timer = 0;
        var keys = Object.keys(pending);
        for (var i = 0; i < keys.length; i++) bro.settings.set(keys[i], pending[keys[i]]);
        pending = {};
    }

    function el(tag, cls, parent, text) {
        var e = document.createElement(tag);
        if (cls) e.className = cls;
        if (text !== undefined) e.textContent = text;
        if (parent) parent.appendChild(e);
        return e;
    }

    var UI = {
        el: el,

        get: function(key) {
            return Object.prototype.hasOwnProperty.call(pending, key) ? pending[key] : bro.settings.get(key);
        },
        // Throttled while dragging; `now` writes at once (a release, a click).
        set: function(key, value, now) {
            pending[key] = value;
            if (now) { if (timer) { clearTimeout(timer); } flush(); return; }
            if (!timer) timer = setTimeout(flush, THROTTLE_MS);
        },
        flush: function() { if (timer) clearTimeout(timer); flush(); },

        // A JSON-valued key (bands, hearing arrays) as a value.
        getJson: function(key, fallback) {
            var v = UI.get(key);
            if (typeof v === 'string') { try { v = JSON.parse(v); } catch (e) { v = undefined; } }
            return v === undefined || v === null ? fallback : v;
        },

        onRefresh: function(fn) { refreshers.push(fn); fn(); },
        refreshAll: function() { for (var i = 0; i < refreshers.length; i++) refreshers[i](); },

        // A labelled range bound to a key. opts: label, key, min, max, step,
        // fmt(v) -> text, toUi(v)/fromUi(v) to scale, onInput(v).
        slider: function(parent, opts) {
            var row = el('div', 'arow', parent);
            el('span', 'alabel', row, opts.label);
            var input = el('input', 'arange', row);
            input.type = 'range';
            input.min = String(opts.min);
            input.max = String(opts.max);
            input.step = String(opts.step || 0.01);
            if (opts.width) input.style.setProperty('width', opts.width + 'px');
            var val = el('span', 'avalue', row);
            var toUi = opts.toUi || function(v) { return v; };
            var fromUi = opts.fromUi || function(v) { return v; };
            var fmt = opts.fmt || function(v) { return String(v); };
            function show(v) { val.textContent = fmt(v); }
            function read() {
                var v = Number(fromUi(Number(input.value)));
                if (opts.snap !== undefined && Math.abs(v - opts.snap) < (opts.snapBy || 0)) v = opts.snap;
                return v;
            }
            input.addEventListener('input', function() {
                var v = read();
                show(v);
                if (opts.key) UI.set(opts.key, v);
                if (opts.onInput) opts.onInput(v, false);
            });
            input.addEventListener('change', function() {
                var v = read();
                if (opts.key) UI.set(opts.key, v, true);
                if (opts.onInput) opts.onInput(v, true);
            });
            var ctl = {
                row: row, input: input,
                setValue: function(v) { input.value = String(toUi(v)); show(v); }
            };
            if (opts.key) UI.onRefresh(function() { ctl.setValue(Number(UI.get(opts.key))); });
            return ctl;
        },

        // An on/off chip bound to a key (or to get/set when given).
        toggle: function(parent, opts) {
            var base = 'achip' + (opts.small ? ' small' : '') + (opts.cls ? ' ' + opts.cls : '');
            var chip = el('span', base, parent, opts.label);
            if (opts.title) chip.title = opts.title;
            var get = opts.get || function() { return UI.get(opts.key) === true; };
            var set = opts.set || function(v) { UI.set(opts.key, v, true); };
            function show() { chip.className = base + (get() ? ' on' : ''); }
            chip.addEventListener('click', function() {
                set(!get());
                show();
                if (opts.onChange) opts.onChange(get());
            });
            UI.onRefresh(show);
            return { el: chip, refresh: show };
        },

        // A <select> of [value, label] pairs bound to a key (or get/set).
        select: function(parent, opts) {
            var s = el('select', 'aselect', parent);
            if (opts.width) s.style.setProperty('width', opts.width + 'px');
            for (var i = 0; i < opts.options.length; i++) {
                var o = el('option', null, s, opts.options[i][1]);
                o.value = String(opts.options[i][0]);
            }
            var get = opts.get || function() { return UI.get(opts.key); };
            var set = opts.set || function(v) { UI.set(opts.key, v, true); };
            s.addEventListener('change', function() { set(s.value); if (opts.onChange) opts.onChange(s.value); });
            var ctl = { el: s, refresh: function() { s.value = String(get()); } };
            UI.onRefresh(ctl.refresh);
            return ctl;
        },

        button: function(parent, label, onClick, cls) {
            var b = el('span', 'abtn' + (cls ? ' ' + cls : ''), parent, label);
            b.addEventListener('click', onClick);
            return b;
        },

        // A horizontal meter: set(level 0..1, peak-hold 0..1, text).
        meter: function(parent, width, cls) {
            var track = el('span', 'ameter' + (cls ? ' ' + cls : ''), parent);
            track.style.setProperty('width', width + 'px');
            var fill = el('span', 'afill', track);
            var hold = el('span', 'ahold', track);
            var lastHold = 0, holdAge = 0;
            return {
                el: track,
                set: function(level) {
                    level = Math.max(0, Math.min(1, level || 0));
                    if (level >= lastHold) { lastHold = level; holdAge = 0; }
                    else if (++holdAge > 20) lastHold = Math.max(level, lastHold - 0.02);
                    fill.style.setProperty('width', Math.round(level * width) + 'px');
                    hold.style.setProperty('left', Math.round(lastHold * (width - 2)) + 'px');
                    fill.className = 'afill' + (level > 0.97 ? ' hot' : '');
                }
            };
        },

        // Linear amplitude to a meter position: -60..0 dBFS across the bar.
        meterPos: function(amp) {
            if (!(amp > 0)) return 0;
            return Math.max(0, Math.min(1, (20 * Math.log10(amp) + 60) / 60));
        },

        dbText: function(v, digits) {
            var d = digits === undefined ? 1 : digits;
            return (v > 0 ? '+' : '') + Number(v).toFixed(d) + ' dB';
        },
        hzText: function(f) {
            return f >= 1000 ? (Math.round(f / 100) / 10) + ' kHz' : Math.round(f) + ' Hz';
        },
        pctText: function(v) { return Math.round(v * 100) + '%'; },

        // A banner shown over a section the app has turned off.
        policyNote: function(parent, part) {
            var note = el('div', 'apolicy', parent, 'Off in this app: it keeps its own sound here. Your setting returns in other apps.');
            note.setAttribute('data-part', part);
            return note;
        }
    };

    window.AudioUI = UI;
})();
