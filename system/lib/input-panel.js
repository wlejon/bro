// The Input settings panel (system/settings/input.html): a panel of tabs
// (panel-tabs.js) with Keyboard, Mouse and Gamepad here, and Controls in
// input-controls.js. Every setting shapes what every app receives
// (engine/input_assist.h), so each tab has a place to try it.
(function() {
    var UI = PanelUI, el = UI.el;

    var IP = PanelTabs.create({
        resetAll: { label: 'Reset all input…', what: 'every input setting', prefixes: ['input.keyboard', 'input.mouse',
                    'input.scroll', 'input.gamepad', 'input.actions', 'input.scrollSpeed', 'input.doubleClickThresholdMs',
                    'input.doubleClickDistancePx'], id: 'reset-input' }
    });
    window.InputPanel = IP;
    var sliders = [];
    function ms(v) { return v > 0 ? Math.round(v) + ' ms' : 'off'; }

    // ── Keyboard ──────────────────────────────────────────────────────────
    var kb = IP.addTab('keyboard', 'Keyboard', { what: 'keyboard settings', resets: function() { return ['input.keyboard']; } });
    (function() {
        var rep = IP.group(kb.page, { title: 'Repeat', hint: 'A held key types again after a pause, then steadily.' });
        var r = IP.row(rep.body, 'Held keys');
        UI.toggle(r, { key: 'input.keyboard.repeat', label: 'Repeat' }).el.id = 'kb-repeat';
        sliders.push(UI.slider(rep.body, { label: 'Delay', key: 'input.keyboard.repeatDelayMs', min: 0, max: 1500, step: 10,
            fmt: function(v) { return v > 0 ? Math.round(v) + ' ms' : "the system's"; } }));
        sliders.push(UI.slider(rep.body, { label: 'Rate', key: 'input.keyboard.repeatRate', min: 0, max: 60, step: 1,
            fmt: function(v) { return v > 0 ? Math.round(v) + ' a second' : "the system's"; } }));

        var acc = IP.group(kb.page, { title: 'Easier typing',
            hint: 'For hands that tremor, press keys by accident or cannot hold two at once.' });
        sliders.push(UI.slider(acc.body, { label: 'Slow keys', key: 'input.keyboard.slowKeysMs', min: 0, max: 1500, step: 10, fmt: ms }));
        el('div', 'group-hint', acc.body, 'A key counts only once held this long; a brush against it does nothing.');
        sliders.push(UI.slider(acc.body, { label: 'Bounce keys', key: 'input.keyboard.bounceKeysMs', min: 0, max: 1500, step: 10, fmt: ms }));
        el('div', 'group-hint', acc.body, 'The same key pressed again this soon after is ignored.');
        var sr = IP.row(acc.body, 'Sticky keys');
        UI.toggle(sr, { key: 'input.keyboard.stickyKeys', label: 'Shift, Ctrl, Alt and the system key hold for the next key' }).el.id = 'kb-sticky';
        el('div', 'group-hint', acc.body, 'Press one alone and it holds for the next key or click; twice locks it; once more lets go.');

        var tryG = IP.group(kb.page, { title: 'Try it' });
        var field = el('input', null, tryG.body);
        field.type = 'text';
        field.id = 'kb-try';
        field.placeholder = 'Type here';
        UI.css(field, { width: '320px' });
        var mods = el('span', 'muted', tryG.body, '');
        mods.id = 'kb-sticky-state';
        UI.css(mods, { 'margin-left': '12px' });
        var NAMES = { 1: 'Shift', 64: 'Ctrl', 256: 'Alt', 1024: 'System' };
        kb.tick = function() {
            var s = __bro.settingsUI.stickyModifiers ? __bro.settingsUI.stickyModifiers() : null;
            if (!s) { mods.textContent = ''; return; }
            var parts = [];
            for (var bit in NAMES) {
                if (s.locked & bit) parts.push(NAMES[bit] + ' locked');
                else if (s.latched & bit) parts.push(NAMES[bit] + ' held');
            }
            mods.textContent = parts.join(' · ');
        };
    })();

    // ── Mouse ─────────────────────────────────────────────────────────────
    var mo = IP.addTab('mouse', 'Mouse', {
        what: 'mouse settings', resets: function() {
            return ['input.mouse', 'input.scroll', 'input.scrollSpeed', 'input.doubleClickThresholdMs', 'input.doubleClickDistancePx'];
        }
    });
    (function() {
        var b = IP.group(mo.page, { title: 'Buttons' });
        var r = IP.row(b.body, 'Primary');
        UI.seg(r, { key: 'input.mouse.swapButtons', options: [[false, 'Left'], [true, 'Right']] }).el.id = 'mouse-swap';
        sliders.push(UI.slider(b.body, { label: 'Double-click', key: 'input.doubleClickThresholdMs', min: 100, max: 1000, step: 10,
            fmt: function(v) { return Math.round(v) + ' ms'; } }));
        sliders.push(UI.slider(b.body, { label: 'Double-click reach', key: 'input.doubleClickDistancePx', min: 1, max: 24, step: 1,
            fmt: function(v) { return Math.round(v) + ' px'; } }));

        var m = IP.group(mo.page, { title: 'Motion',
            hint: 'How far a game turns for a move of the mouse, wherever it reads the motion itself (pointer lock). The pointer moves as the system sets.' });
        sliders.push(UI.slider(m.body, { label: 'Sensitivity', key: 'input.mouse.sensitivity', min: 0.1, max: 5, step: 0.05,
            snap: 1, snapBy: 0.04, fmt: function(v) { return Math.abs(v - 1) < 0.005 ? "the app's" : v.toFixed(2) + '×'; } }));
        var ir = IP.row(m.body, 'Vertical');
        UI.toggle(ir, { key: 'input.mouse.invertY', label: 'Inverted (push away to look down)' }).el.id = 'mouse-invert';

        var s = IP.group(mo.page, { title: 'Scrolling' });
        sliders.push(UI.slider(s.body, { label: 'Speed', key: 'input.scrollSpeed', min: 1, max: 200, step: 1,
            fmt: function(v) { return Math.round(v) + ' px a notch'; } }));
        var dr = IP.row(s.body, 'Direction');
        UI.seg(dr, { key: 'input.scroll.invert', options: [[false, 'Standard'], [true, 'Natural (content follows)']] }).el.id = 'scroll-invert';
    })();

    // ── Gamepad ───────────────────────────────────────────────────────────
    var gp = IP.addTab('gamepad', 'Gamepad', { what: 'gamepad settings', resets: function() { return ['input.gamepad']; } });
    (function() {
        var st = IP.group(gp.page, { title: 'Sticks', hint: 'A deadzone stops a worn stick drifting; the curve trades fine aim near the centre for speed at the edge.' });
        sliders.push(UI.slider(st.body, { label: 'Deadzone', key: 'input.gamepad.deadzone', min: 0, max: 0.5, step: 0.01,
            fmt: function(v) { return v > 0 ? Math.round(v * 100) + '%' : 'as the pad reports'; } }));
        sliders.push(UI.slider(st.body, { label: 'Response', key: 'input.gamepad.curve', min: 0.25, max: 4, step: 0.05, snap: 1, snapBy: 0.05,
            fmt: function(v) { return Math.abs(v - 1) < 0.01 ? 'straight' : v > 1 ? 'finer near the centre (' + v.toFixed(2) + ')' : 'quicker off the centre (' + v.toFixed(2) + ')'; } }));
        var r1 = IP.row(st.body, 'Invert');
        UI.tag(r1, { key: 'input.gamepad.invertLeftY', label: 'Left stick up/down' }).el.id = 'pad-invert-left';
        UI.tag(r1, { key: 'input.gamepad.invertRightY', label: 'Right stick up/down' }).el.id = 'pad-invert-right';
        var r2 = IP.row(st.body, 'Sticks');
        UI.seg(r2, { key: 'input.gamepad.swapSticks', options: [[false, 'As they are'], [true, 'Swapped']] }).el.id = 'pad-swap-sticks';

        var bt = IP.group(gp.page, { title: 'Buttons' });
        var r3 = IP.row(bt.body, 'Confirm');
        UI.seg(r3, { key: 'input.gamepad.swapConfirm', options: [[false, 'Bottom button'], [true, 'Right button']] }).el.id = 'pad-swap-confirm';
        var r4 = IP.row(bt.body, 'Labels', 'Which face-button names apps show');
        UI.seg(r4, { key: 'input.gamepad.labels', options: [['auto', 'From the pad'], ['xbox', 'A B X Y'], ['playstation', 'Shapes'], ['nintendo', 'B A Y X']] }).el.id = 'pad-labels';
        sliders.push(UI.slider(bt.body, { label: 'Vibration', key: 'input.gamepad.vibration', min: 0, max: 1, step: 0.05,
            fmt: function(v) { return v > 0 ? Math.round(v * 100) + '%' : 'off'; } }));

        var live = IP.group(gp.page, { title: 'Pads' });
        var list = el('div', null, live.body);
        list.id = 'pad-list';
        gp.tick = function() {
            var pads = (navigator.getGamepads ? navigator.getGamepads() : []).filter(function(p) { return p; });
            if (!pads.length) { list.textContent = 'No pad connected.'; return; }
            list.textContent = pads.map(function(p) {
                var a = p.axes.map(function(x) { return (x >= 0 ? '+' : '') + x.toFixed(2); });
                return p.id + '  ·  left ' + a[0] + ' ' + a[1] + '  ·  right ' + a[2] + ' ' + a[3];
            }).join('\n');
        };
    })();

    IP.resize = function(w) {
        var sw = Math.max(160, Math.min(380, w - 30 - 120 - 170));
        sliders.forEach(function(s) { s.input.style.setProperty('width', sw + 'px'); s.value.style.setProperty('width', '150px'); });
    };
    [kb, mo, gp].forEach(function(t) { t.resize = IP.resize; });
})();
