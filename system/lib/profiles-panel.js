// The Profiles settings panel (system/settings/profiles.html): named copies
// of the profile every app shares (everything set for "All apps"), kept in
// profiles.saved. Use one, save the settings as they are into one, rename or
// delete it; switch to one by itself when a gamepad connects or the window
// is on a given display, and back to the one before when that ends; and
// carry them to another machine as text (Export, Import).
(function() {
    var UI = PanelUI, el = UI.el;
    var PP = PanelTabs.create({});
    window.ProfilesPanel = PP;

    function saved() { var v = bro.settings.get('profiles.saved'); return v && typeof v === 'object' ? v : {}; }
    function rules() { var v = bro.settings.get('profiles.rules'); return Array.isArray(v) ? v : []; }
    function active() { return String(bro.settings.get('profiles.active') || ''); }
    function put(key, value) { bro.settings.set(key, value, { scope: 'all' }); }

    // The shared profile as it is, without the profiles' own keys.
    function current() {
        var all = bro.settings.getUser('', { scope: 'all' }), out = {};
        Object.keys(all).forEach(function(k) { if (k.indexOf('profiles.') !== 0) out[k] = all[k]; });
        return out;
    }
    // Make the shared profile `snap`: what it sets, set; the rest back to the defaults.
    function applySnap(snap) {
        var now = current();
        Object.keys(now).forEach(function(k) { if (!(k in snap)) bro.settings.reset(k, { scope: 'all' }); });
        Object.keys(snap).forEach(function(k) { put(k, snap[k]); });
    }
    function use(name) {
        var s = saved();
        if (!s[name]) return false;
        applySnap(s[name]);
        put('profiles.active', name);
        UI.refreshAll();
        return true;
    }
    PP.use = use;
    function store(name) {
        var s = saved();
        s[name] = current();
        put('profiles.saved', s);
        put('profiles.active', name);
    }
    PP.store = store;

    // ── Profiles ─────────────────────────────────────────────────────────
    var tab = PP.addTab('profiles', 'Profiles', { what: 'profiles', resets: function() { return []; } });
    var listGroup = PP.group(tab.page, { title: 'Your profiles',
        hint: 'A profile is everything set for All apps. Using one puts those settings back; an app\'s own settings stay.' });
    var list = el('div', null, listGroup.body);
    list.id = 'profile-list';

    var save = PP.group(tab.page, { title: 'Save these settings' });
    var sr = PP.row(save.body, 'Name');
    var nameIn = el('input', null, sr);
    nameIn.type = 'text';
    nameIn.id = 'profile-name';
    nameIn.placeholder = 'Couch, Desk, Night…';
    UI.css(nameIn, { width: '200px' });
    UI.spacer(sr, 10);
    UI.button(sr, 'Save as a profile', function() {
        var n = nameIn.value.trim();
        if (!n) return;
        store(n);
        nameIn.value = '';
        draw();
    }, 'small').id = 'profile-save';

    var WHEN = [['', 'Only when I choose it'], ['gamepad', 'When a gamepad connects']];
    function whenOptions() {
        var opts = WHEN.slice();
        var displays = [];
        try { displays = bro.window.getDisplays() || []; } catch (e) {}
        displays.forEach(function(d) { if (d.name) opts.push(['display:' + d.name, 'On ' + d.name]); });
        rules().forEach(function(r) {
            var v = r.kind === 'display' ? 'display:' + r.match : r.kind;
            if (!opts.some(function(o) { return o[0] === v; })) opts.push([v, 'On ' + r.match]);
        });
        return opts;
    }
    function ruleOf(name) {
        var r = rules().filter(function(x) { return x.profile === name; })[0];
        return r ? (r.kind === 'display' ? 'display:' + r.match : r.kind) : '';
    }
    function setRule(name, v) {
        var rs = rules().filter(function(x) { return x.profile !== name; });
        if (v === 'gamepad') rs.push({ profile: name, kind: 'gamepad', match: '' });
        else if (v.indexOf('display:') === 0) rs.push({ profile: name, kind: 'display', match: v.slice(8) });
        put('profiles.rules', rs);
    }

    function draw() {
        list.innerHTML = '';
        var s = saved(), names = Object.keys(s), on = active();
        if (!names.length) { el('div', 'muted', list, 'None yet: save the settings you have as one below.'); return; }
        names.forEach(function(n) {
            var r = el('div', 'row', list);
            r.setAttribute('data-profile', n);
            var l = el('span', 'label', r, n);
            if (n === on) l.style.setProperty('color', '#ffffff');
            var ub = UI.button(r, n === on ? 'In use' : 'Use', function() { use(n); draw(); }, 'small');
            ub.className += ' use';
            UI.css(ub, { width: '58px', 'text-align': 'center', 'box-sizing': 'border-box' });
            UI.spacer(r, 6);
            UI.button(r, 'Update', function() { store(n); draw(); UI.toast(n + ' now holds these settings.'); }, 'small');
            UI.spacer(r, 6);
            UI.button(r, 'Delete', function() {
                var all = saved(), copy = all[n];
                delete all[n];
                put('profiles.saved', all);
                setRule(n, '');
                if (active() === n) put('profiles.active', '');
                draw();
                UI.toast(n + ' deleted.', 'Undo', function() { var a = saved(); a[n] = copy; put('profiles.saved', a); draw(); });
            }, 'small');
            UI.spacer(r, 12);
            var sel = UI.select(r, { options: whenOptions(), width: 220,
                                     get: function() { return ruleOf(n); }, set: function(v) { setRule(n, v); } });
            sel.el.setAttribute('data-when', n);
        });
    }
    PP.draw = draw;

    // ── Share ────────────────────────────────────────────────────────────
    var share = PP.addTab('share', 'Export and import', { what: 'profiles', resets: function() { return []; } });
    var sg = PP.group(share.page, { title: 'Carry them elsewhere',
        hint: 'Export puts your profiles here as text to copy; paste text from another machine and Import adds its profiles.' });
    var text = el('textarea', null, sg.body);
    text.id = 'profile-text';
    UI.css(text, { width: '560px', height: '220px', background: '#23272c', color: '#e4e7eb', border: '1px solid #363b42',
                   'border-radius': '6px', 'font-family': 'monospace', 'font-size': '12px', padding: '6px', display: 'block' });
    var br = el('div', 'row', sg.body);
    UI.button(br, 'Export', function() {
        text.value = JSON.stringify({ broProfiles: 1, profiles: saved(), rules: rules() }, null, 1);
        if (text.select) text.select();
    }, 'small').id = 'profile-export';
    UI.spacer(br, 8);
    UI.button(br, 'Import', function() {
        var data;
        try { data = JSON.parse(text.value); } catch (e) { UI.toast('That text is not an export.'); return; }
        if (!data || !data.profiles || typeof data.profiles !== 'object') { UI.toast('That text holds no profiles.'); return; }
        var s = saved(), n = 0;
        Object.keys(data.profiles).forEach(function(k) { s[k] = data.profiles[k]; ++n; });
        put('profiles.saved', s);
        if (Array.isArray(data.rules)) {
            var rs = rules().filter(function(r) { return !(r.profile in data.profiles); });
            put('profiles.rules', rs.concat(data.rules.filter(function(r) { return r && r.profile in data.profiles; })));
        }
        draw();
        UI.toast(n === 1 ? 'One profile imported.' : n + ' profiles imported.');
    }, 'small').id = 'profile-import';

    // ── Switching by itself ─────────────────────────────────────────────
    // Watched whether Preferences is open or not: a rule that starts to hold
    // uses its profile (remembering the one before), and once none holds the
    // one before comes back.
    var before = null, holding = '';
    function holds(r) {
        if (r.kind === 'gamepad') {
            var pads = (navigator.getGamepads ? navigator.getGamepads() : []).filter(function(p) { return p; });
            return pads.length > 0;
        }
        if (r.kind === 'display') {
            try {
                return (bro.window.getDisplays() || []).some(function(d) { return d.isCurrent && d.name === r.match; });
            } catch (e) { return false; }
        }
        return false;
    }
    PP.watch = function() {
        var s = saved();
        var r = rules().filter(function(x) { return s[x.profile] && holds(x); })[0];
        var want = r ? r.profile : '';
        if (want === holding) return;
        if (want) {
            if (!holding) before = active();
            use(want);
        } else if (before !== null) {
            if (before && s[before]) use(before);
            before = null;
        }
        holding = want;
        draw();
    };
    setInterval(PP.watch, 500);

    tab.show = draw;
    PP.start();
})();
