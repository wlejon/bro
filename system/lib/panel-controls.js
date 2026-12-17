// Controls for the preferences panels (system/settings/*.html), in
// system/lib/panel.css's look: rows bound to settings keys with writes
// throttled while a control drags (bro.settings.set saves the file each time),
// switches, pills, segmented choices, groups with an on/off in their head,
// meters, and resets that ask first and can be undone. Classic script:
// attaches window.PanelUI.
(function() {
    var pending = {};
    var timer = 0;
    var THROTTLE_MS = 60;
    var refreshers = [];

    function flush() {
        timer = 0;
        var keys = Object.keys(pending);
        // ('auto': this app's own where it already sets the key, else the
        // scope the Preferences header shows.)
        for (var i = 0; i < keys.length; i++) bro.settings.set(keys[i], pending[keys[i]], { scope: 'auto' });
        pending = {};
        chips.forEach(function(f) { f(); });
    }
    var chips = [];

    // The row's mark that this app sets a key of its own, over every app's:
    // a chip "This app ×" whose × hands the key back to the all-apps value.
    function markApp(host, key) {
        if (!host || !key || !bro.settings.perApp || UI.ownKeysOnly) return;
        if (!host._scopeKeys) {
            host._scopeKeys = [];
            var chip = el('span', 'scope-chip', host, 'This app');
            chip.title = 'Set for this app alone; click to use what every app has';
            chip.style.setProperty('display', 'none');
            chip.addEventListener('click', function() {
                UI.flush();
                host._scopeKeys.forEach(function(k) { bro.settings.reset(k, { scope: 'app' }); });
                UI.refreshAll();
            });
            var showChip = function() {
                var own = host._scopeKeys.some(function(k) { return bro.settings.scopeOf(k) === 'app'; });
                chip.style.setProperty('display', own ? 'inline-block' : 'none');
            };
            chips.push(showChip);
            UI.onRefresh(showChip);
        }
        if (host._scopeKeys.indexOf(key) < 0) host._scopeKeys.push(key);
    }

    function el(tag, cls, parent, text) {
        var e = document.createElement(tag);
        if (cls) e.className = cls;
        if (text !== undefined) e.textContent = text;
        if (parent) parent.appendChild(e);
        return e;
    }
    function css(e, props) { for (var k in props) e.style.setProperty(k, props[k]); return e; }
    function spacer(parent, w) { return css(el('span', null, parent), { display: 'inline-block', width: w + 'px' }); }

    var UI = {
        el: el, css: css, spacer: spacer,

        get: function(key) {
            return Object.prototype.hasOwnProperty.call(pending, key) ? pending[key] : bro.settings.get(key);
        },
        // Throttled while dragging; `now` writes at once (a release, a click).
        set: function(key, value, now) {
            pending[key] = value;
            if (now) { if (timer) clearTimeout(timer); flush(); return; }
            if (!timer) timer = setTimeout(flush, THROTTLE_MS);
        },
        flush: function() { if (timer) clearTimeout(timer); flush(); },
        // Where the panels' changes go: 'all' (every app) or 'app' (this one
        // over them), as the Preferences header shows.
        scope: function() { return bro.settings.perApp ? __bro.settingsUI.getScope() : 'all'; },
        // A write in that scope, at once, for a control without UI.set.
        write: function(key, value) { bro.settings.set(key, value, { scope: 'auto' }); chips.forEach(function(f) { f(); }); },
        // A reset of a prefix in that scope (with All apps, this app's too).
        reset: function(prefix) { bro.settings.reset(prefix, { scope: UI.scope() === 'app' ? 'app' : 'both' }); },
        // What the user set under a prefix in both layers, for an undo:
        // restore(prefix, keep(prefix)) puts it back as it was.
        keep: function(prefix) {
            return { app: bro.settings.getUser(prefix, { scope: 'app' }), all: bro.settings.getUser(prefix, { scope: 'all' }) };
        },
        restore: function(prefix, snap) {
            bro.settings.reset(prefix, { scope: 'both' });
            for (var a in snap.all) bro.settings.set(a, snap.all[a], { scope: 'all' });
            for (var k in snap.app) bro.settings.set(k, snap.app[k], { scope: 'app' });
            chips.forEach(function(f) { f(); });
        },

        // A JSON-valued key (bands, hearing arrays) as a value.
        getJson: function(key, fallback) {
            var v = UI.get(key);
            if (typeof v === 'string') { try { v = JSON.parse(v); } catch (e) { v = undefined; } }
            return v === undefined || v === null || v === '' ? fallback : v;
        },

        onRefresh: function(fn) { refreshers.push(fn); fn(); },
        refreshAll: function() { for (var i = 0; i < refreshers.length; i++) refreshers[i](); },
        // For controls a panel builds again: mark() before building them,
        // dropFrom(mark) before the next build forgets the old ones.
        // Bring a search's match into view (nav.html's search,
        // __bro.settingsUI.reveal): the element whose text it is, its tab
        // shown (the tab at its page's place in #tabs), scrolled to and lit.
        reveal: function(text) {
            var classes = ['label', 'slabel', 'group-title', 'tab', 'pill', 'group-hint'];
            var found = null;
            classes.some(function(c) {
                var list = document.querySelectorAll('.' + c);
                for (var i = 0; i < list.length; i++)
                    if (list[i].textContent === text) { found = list[i]; return true; }
                return false;
            });
            if (!found) return false;
            for (var p = found; p; p = p.parentNode) {
                if (p.className && String(p.className).split(' ').indexOf('page') >= 0) {
                    var pages = p.parentNode.children, tabs = document.getElementById('tabs');
                    for (var i = 0; tabs && i < pages.length; i++)
                        if (pages[i] === p && tabs.children[i]) tabs.children[i].click();
                    break;
                }
            }
            var lit = found.className === 'label' || found.className === 'slabel' ? found.parentNode : found;
            if (lit.scrollIntoView) lit.scrollIntoView({ block: 'center' });
            lit.classList.add('found');
            setTimeout(function() { lit.classList.remove('found'); }, 1600);
            return true;
        },

        mark: function() { return refreshers.length; },
        // A panel of the app's own keys (app-panel.js) marks none as its own.
        ownKeysOnly: false,
        dropFrom: function(n) { refreshers.length = Math.min(refreshers.length, n); },

        // A labelled range bound to a key (or to onInput alone). opts: label,
        // key, min, max, step, fmt(v), toUi/fromUi (a scale such as log),
        // snap/snapBy (a value it settles on), width, labelWidth, valueWidth.
        slider: function(parent, opts) {
            var row = el('div', 'row', parent);
            var label = el('span', 'label', row, opts.label);
            if (opts.labelWidth) label.style.setProperty('width', opts.labelWidth + 'px');
            var input = el('input', null, row);
            input.type = 'range';
            input.min = String(opts.min);
            input.max = String(opts.max);
            input.step = String(opts.step || 0.01);
            input.style.setProperty('width', (opts.width || 220) + 'px');
            var val = el('span', 'value', row);
            if (opts.valueWidth) val.style.setProperty('width', opts.valueWidth + 'px');
            var toUi = opts.toUi || function(v) { return v; };
            var fromUi = opts.fromUi || function(v) { return v; };
            var fmt = opts.fmt || function(v) { return String(v); };
            function read() {
                var v = Number(fromUi(Number(input.value)));
                if (opts.snap !== undefined && Math.abs(v - opts.snap) < (opts.snapBy || 0)) v = opts.snap;
                return v;
            }
            function fire(now) {
                var v = read();
                val.textContent = fmt(v);
                if (opts.key) UI.set(opts.key, v, now);
                if (opts.onInput) opts.onInput(v, now);
            }
            input.addEventListener('input', function() { fire(false); });
            input.addEventListener('change', function() { fire(true); });
            var ctl = {
                row: row, input: input, value: val,
                setValue: function(v) { input.value = String(toUi(v)); val.textContent = fmt(v); }
            };
            if (opts.key) UI.onRefresh(function() { ctl.setValue(Number(UI.get(opts.key))); });
            markApp(row, opts.key);
            return ctl;
        },

        // An on/off switch with a label, bound to a key (or get/set).
        toggle: function(parent, opts) {
            var box = el('span', 'switchbox', parent);
            var sw = el('span', 'switch', box);
            el('span', 'knob', sw);
            if (opts.label) el('span', 'slabel', box, opts.label);
            if (opts.title) box.title = opts.title;
            var get = opts.get || function() { return UI.get(opts.key) === true; };
            var set = opts.set || function(v) { UI.set(opts.key, v, true); };
            function show() { box.className = 'switchbox' + (get() ? ' on' : ''); }
            box.addEventListener('click', function() {
                set(!get());
                show();
                if (opts.onChange) opts.onChange(get());
            });
            UI.onRefresh(show);
            if (!opts.get) markApp(parent, opts.key);
            return { el: box, refresh: show };
        },

        // A small pill toggle (mute, solo, a choice shown lit), key or get/set.
        tag: function(parent, opts) {
            var base = 'pill tag' + (opts.cls ? ' ' + opts.cls : '');
            var p = el('span', base, parent, opts.label);
            if (opts.title) p.title = opts.title;
            var get = opts.get || function() { return UI.get(opts.key) === true; };
            var set = opts.set || function(v) { UI.set(opts.key, v, true); };
            function show() { p.className = base + (get() ? ' on' : ''); }
            p.addEventListener('click', function() {
                if (opts.onClick) opts.onClick(); else set(!get());
                show();
                if (opts.onChange) opts.onChange(get());
            });
            UI.onRefresh(show);
            return { el: p, refresh: show };
        },

        // A segmented choice among a few: options [[value, label]], key or get/set.
        seg: function(parent, opts) {
            var s = el('span', 'seg', parent);
            var pills = [];
            var get = opts.get || function() { return UI.get(opts.key); };
            var set = opts.set || function(v) { UI.set(opts.key, v, true); };
            function show() {
                var v = String(get());
                for (var i = 0; i < pills.length; i++) pills[i].className = 'pill' + (pills[i].v === v ? ' on' : '');
            }
            opts.options.forEach(function(o) {
                var p = el('span', 'pill', s, o[1]);
                p.v = String(o[0]);
                if (o[2]) p.title = o[2];
                p.addEventListener('click', function() { set(o[0]); show(); if (opts.onChange) opts.onChange(o[0]); });
                pills.push(p);
            });
            UI.onRefresh(show);
            if (!opts.get) markApp(parent, opts.key);
            return { el: s, refresh: show };
        },

        // A <select> of [value, label] pairs bound to a key (or get/set).
        select: function(parent, opts) {
            var s = el('select', null, parent);
            if (opts.width) s.style.setProperty('width', opts.width + 'px');
            for (var i = 0; i < opts.options.length; i++) el('option', null, s, opts.options[i][1]).value = String(opts.options[i][0]);
            var get = opts.get || function() { return UI.get(opts.key); };
            var set = opts.set || function(v) { UI.set(opts.key, v, true); };
            s.addEventListener('change', function() { set(s.value); if (opts.onChange) opts.onChange(s.value); });
            var ctl = { el: s, refresh: function() { s.value = String(get()); } };
            UI.onRefresh(ctl.refresh);
            if (!opts.get) markApp(parent, opts.key);
            return ctl;
        },

        button: function(parent, label, onClick, cls) {
            var b = el('span', 'btn' + (cls ? ' ' + cls : ''), parent, label);
            b.addEventListener('click', onClick);
            return b;
        },

        // A titled block. opts: title, hint, key (its on/off, in the head),
        // toggle (a toggle's opts instead of key), part (the policy part that
        // turns it off in this app) and offNote (what that note says).
        group: function(parent, opts) {
            var g = el('div', 'group', parent);
            var head = el('div', 'group-head', g);
            el('span', 'group-title', head, opts.title || '');
            var sw = null;
            if (opts.key || opts.toggle) {
                var t = opts.toggle || { key: opts.key, label: opts.switchLabel || '' };
                var userChange = t.onChange;
                t.onChange = function(v) { showOff(); if (userChange) userChange(v); };
                sw = UI.toggle(head, t);
            }
            var note = null;
            if (opts.part) {
                note = el('div', 'note warn', g, opts.offNote ||
                          'Off in this app: it keeps its own sound here. Your setting returns in other apps.');
                note.style.setProperty('display', 'none');
                note.setAttribute('data-part', opts.part);
            }
            if (opts.hint) el('div', 'group-hint', g, opts.hint);
            var body = el('div', 'group-body', g);
            function showOff() {
                var on = !sw || sw.el.className.indexOf(' on') >= 0;
                var blocked = note && note.style.getPropertyValue('display') !== 'none';
                g.className = 'group' + (on && !blocked ? '' : ' off');
            }
            if (sw) UI.onRefresh(showOff);
            return { el: g, head: head, body: body, note: note, toggle: sw,
                     refresh: function() { if (sw) sw.refresh(); showOff(); } };
        },

        // Meters: set(level 0..1) with a peak hold.
        meter: function(parent, width, cls) {
            var track = el('span', 'meter' + (cls ? ' ' + cls : ''), parent);
            track.style.setProperty('width', width + 'px');
            var fill = el('span', 'fill', track);
            var hold = el('span', 'hold', track);
            var lastHold = 0, holdAge = 0;
            return {
                el: track,
                set: function(level) {
                    level = Math.max(0, Math.min(1, level || 0));
                    if (level >= lastHold) { lastHold = level; holdAge = 0; }
                    else if (++holdAge > 20) lastHold = Math.max(level, lastHold - 0.02);
                    fill.style.setProperty('width', Math.round(level * width) + 'px');
                    hold.style.setProperty('left', Math.round(lastHold * (width - 2)) + 'px');
                    hold.style.setProperty('display', lastHold > 0.01 ? 'block' : 'none');
                    fill.className = 'fill' + (level > 0.97 ? ' hot' : '');
                }
            };
        },
        // Two meters stacked, left over right.
        stereoMeter: function(parent, width) {
            var box = el('span', 'stereo', parent);
            box.style.setProperty('width', width + 'px');
            var l = UI.meter(box, width), r = UI.meter(box, width);
            return { el: box, set: function(a, b) { l.set(a); r.set(b); } };
        },
        // Linear amplitude to a meter position: -60..0 dBFS across the bar.
        meterPos: function(amp) {
            if (!(amp > 0)) return 0;
            return Math.max(0, Math.min(1, (20 * Math.log10(amp) + 60) / 60));
        },

        dbText: function(v, digits) {
            var d = digits === undefined ? 1 : digits;
            return (v > 0.0001 ? '+' : '') + Number(v).toFixed(d) + ' dB';
        },
        hzText: function(f) { return f >= 1000 ? (Math.round(f / 100) / 10) + ' kHz' : Math.round(f) + ' Hz'; },
        pctText: function(v) { return Math.round(v * 100) + '%'; },

        // A message over the footer for a few seconds, with one action.
        toast: function(text, actionLabel, action, ms) {
            var panel = document.getElementById('panel');
            if (UI._toast) UI._toast.remove();
            var t = el('div', 'toast', panel);
            if (window.PanelLayout) t.style.setProperty('right', PanelLayout.content().pad + 'px');
            el('span', null, t, text);
            UI.spacer(t, 10);
            if (actionLabel) UI.button(t, actionLabel, function() { t.remove(); UI._toast = null; action(); }, 'small primary');
            UI._toast = t;
            setTimeout(function() { if (UI._toast === t) { t.remove(); UI._toast = null; } }, ms || 15000);
        },

        // A reset that asks first and can be undone. opts: label, what() (the
        // name the question uses), prefixes() (settings prefixes to reset),
        // or snapshot()/doReset()/restore(snap) for anything else; after().
        // `bar` is the footer the question replaces while it is asked.
        resetButton: function(parent, bar, opts) {
            var b = UI.button(parent, opts.label, ask, 'ghost');
            var asking = null;
            // (With the header at All apps a reset forgets this app's values
            // and every app's; at This app only this app's. Both layers are
            // kept for the undo.)
            function resetScope() { return UI.scope() === 'app' ? 'app' : 'both'; }
            function snapshot() {
                if (opts.snapshot) return opts.snapshot();
                return opts.prefixes().map(function(p) { return [p, UI.keep(p)]; });
            }
            function doReset() {
                if (opts.doReset) opts.doReset();
                else opts.prefixes().forEach(function(p) { bro.settings.reset(p, { scope: resetScope() }); });
            }
            function restore(snap) {
                if (opts.restore) { opts.restore(snap); return; }
                snap.forEach(function(s) { UI.restore(s[0], s[1]); });
            }
            function close() {
                if (asking) asking.remove();
                asking = null;
                for (var i = 0; i < bar.children.length; i++) bar.children[i].style.removeProperty('visibility');
            }
            function ask() {
                UI.flush();
                for (var i = 0; i < bar.children.length; i++) bar.children[i].style.setProperty('visibility', 'hidden');
                asking = css(el('div', null, bar), { position: 'absolute', left: '0', right: '0', top: '0', 'text-align': 'right', background: '#181a1d' });
                el('span', 'confirm', asking, 'Reset ' + opts.what() + ' to the defaults?');
                UI.button(asking, 'Cancel', close, 'ghost');
                var go = UI.button(asking, 'Reset', function() {
                    var snap = snapshot();
                    var name = opts.what();
                    doReset();
                    close();
                    if (opts.after) opts.after();
                    UI.refreshAll();
                    UI.toast(name.charAt(0).toUpperCase() + name.slice(1) + ' reset.', 'Undo', function() {
                        restore(snap);
                        if (opts.after) opts.after();
                        UI.refreshAll();
                    });
                }, 'danger');
                go.id = (b.id || 'reset') + '-confirm';
            }
            return b;
        }
    };

    window.PanelUI = UI;

    // The panels in the viewer's accent when they chose one (panel.css's
    // --accent), else their own blue.
    UI.onRefresh(function() {
        var a = String(bro.settings.get('appearance.accent') || '');
        document.documentElement.style.setProperty('--accent', /^#[0-9a-fA-F]{6}$/.test(a) ? a : '#3d8bfd');
    });

    // A search that named this panel (settings/<its title>): shown, it
    // brings the match into view.
    var self = 'settings/' + String(document.title || '').toLowerCase();
    setInterval(function() {
        if (!__bro.settingsUI.isVisible() || __bro.settingsUI.getActivePanel() !== self) return;
        var text = __bro.settingsUI.takeReveal(self);
        if (text) UI.reveal(text);
    }, 120);
})();
