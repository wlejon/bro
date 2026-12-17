// The app's own settings panel (system/settings/app.html), named after the
// app in the Preferences list: every setting it described with
// bro.settings.declare(key, spec), as the spec asks. Tabs by spec.tab, groups
// by spec.group, in the order they were declared; built again whenever the
// app declares more (or reloads).
//   toggle  a switch            slider  min, max, step, unit, percent
//   choice  options (values, [value, label] or {value, label}): pills for
//           up to four, a list for more
//   text    placeholder         color   #rrggbb
(function() {
    var UI = PanelUI, el = UI.el;
    UI.ownKeysOnly = true;   // every key here is the app's own: no chip says so
    var resetAll = { label: 'Reset all…', what: 'every setting of this app', prefixes: [], id: 'reset-app' };
    var AP = PanelTabs.create({ resetAll: resetAll });
    window.AppPanel = AP;
    var mark = UI.mark(), built = -1, sliders = [];

    function options(spec) {
        return (spec.options || []).map(function(o) {
            if (Array.isArray(o)) return [o[0], String(o.length > 1 ? o[1] : o[0])];
            if (o && typeof o === 'object') return [o.value, String(o.label !== undefined ? o.label : o.value)];
            return [o, String(o)];
        });
    }

    function number(v, spec) {
        if (spec.percent) return Math.round(v * 100) + '%';
        var step = Number(spec.step) || 0;
        var digits = step > 0 && step < 1 ? Math.min(4, Math.ceil(-Math.log10(step) - 1e-9)) : 0;
        // A sign (°, %) sits against the number; a word (px, ms) after a space.
        var unit = spec.unit ? String(spec.unit) : '';
        return v.toFixed(digits) + (unit && /^[a-z]/i.test(unit) ? ' ' : '') + unit;
    }

    function control(group, key, spec) {
        var label = spec.label || key;
        if (spec.type === 'slider') {
            var min = Number(spec.min !== undefined ? spec.min : 0), max = Number(spec.max !== undefined ? spec.max : 1);
            var s = UI.slider(group, { label: label, key: key, min: min, max: max, step: Number(spec.step) || (max - min) / 100,
                                       fmt: function(v) { return number(v, spec); }, valueWidth: 70 });
            s.row.setAttribute('data-key', key);
            if (spec.hint) s.row.title = spec.hint;
            sliders.push(s);
            return;
        }
        var r = AP.row(group, label, spec.hint);
        r.setAttribute('data-key', key);
        if (spec.type === 'toggle') {
            UI.toggle(r, { key: key, label: spec.text || '' });
        } else if (spec.type === 'choice') {
            var opts = options(spec);
            if (opts.length <= 4) {
                UI.seg(r, { key: key, options: opts });
            } else {
                // A <select> gives back text: the option's own value goes in.
                UI.select(r, { key: key, options: opts, width: 220,
                               set: function(v) {
                                   var o = opts.filter(function(x) { return String(x[0]) === v; })[0];
                                   UI.set(key, o ? o[0] : v, true);
                               } });
            }
        } else {
            var inp = el('input', null, r);
            inp.type = 'text';
            if (spec.placeholder) inp.placeholder = spec.placeholder;
            UI.css(inp, { width: spec.type === 'color' ? '90px' : '260px' });
            var chip = null;
            if (spec.type === 'color') {
                chip = el('span', 'chip', r, '');
                UI.css(chip, { display: 'inline-block', width: '22px', height: '22px', 'border-radius': '4px', 'margin-left': '8px',
                               'vertical-align': 'middle', border: '1px solid #3a4048', 'forced-color-adjust': 'none' });
            }
            inp.addEventListener('change', function() {
                var v = inp.value.trim();
                if (spec.type === 'color' && !/^#[0-9a-fA-F]{6}$/.test(v)) { UI.refreshAll(); return; }
                UI.write(key, spec.type === 'color' ? v.toLowerCase() : v);
                UI.refreshAll();
            });
            UI.onRefresh(function() {
                var v = bro.settings.get(key);
                inp.value = v === undefined ? '' : String(v);
                if (chip) chip.style.setProperty('background-color', inp.value);
            });
        }
    }

    function build() {
        var data = __bro.settingsUI.appSettings();
        if (data.generation === built) return;
        built = data.generation;
        var shown = AP.current() ? AP.current().id : null;
        AP.clear();
        UI.dropFrom(mark);
        sliders = [];
        resetAll.prefixes.length = 0;
        var tabs = {}, order = [];
        data.items.forEach(function(it) {
            if (!it.spec) return;
            var name = it.spec.tab ? String(it.spec.tab) : 'Settings';
            if (!tabs[name]) { tabs[name] = []; order.push(name); }
            tabs[name].push(it);
            resetAll.prefixes.push(it.key);
        });
        order.forEach(function(name, ti) {
            var items = tabs[name];
            var t = AP.addTab('app-' + ti, name, { what: name.toLowerCase() + ' settings',
                                                   resets: function() { return items.map(function(it) { return it.key; }); } });
            var groups = {};
            items.forEach(function(it) {
                var gname = it.spec.group ? String(it.spec.group) : '';
                if (!groups[gname]) groups[gname] = AP.group(t.page, { title: gname || name });
                control(groups[gname].body, it.key, it.spec);
            });
            t.resize = resize;
        });
        if (order.length) AP.showTab(shown && order.some(function(_, i) { return 'app-' + i === shown; }) ? shown : 'app-0');
    }

    function resize(w) {
        var sw = Math.max(160, Math.min(380, w - 30 - 120 - 130));
        sliders.forEach(function(s) { s.input.style.setProperty('width', sw + 'px'); });
    }

    AP.startApp = function() {
        AP.start();
        build();
        setInterval(function() { if (__bro.settingsUI.isVisible()) build(); }, 200);
    };
})();
