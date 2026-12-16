// The Input panel's Controls tab (system/settings/input.html): the app's
// actions and the keys, buttons and sticks bound to each, rebound by a click,
// and whether a press holds the action until the next press
// (input.actions.toggle) instead of while held.
(function() {
    var IP = InputPanel, UI = PanelUI, el = UI.el;
    var tab = IP.addTab('controls', 'Controls', { what: 'controls' });
    var g = UI.group(tab.page, { title: 'Controls',
        hint: 'Click a key to change it, right-click to remove it, + to add another. Esc cancels. "Press to toggle" holds an action from one press to the next.' });
    var actionsList = el('div', null, g.body);
    actionsList.id = 'actions-list';

    // While a chip is capturing a new key, all other interactions are blocked
    // and the next non-modifier keydown replaces (or appends to) the action.
    var capturing = null; // { action, slot (-1 = append) }

    var NAMES = {
        ' ': 'Space', ArrowLeft: '←', ArrowRight: '→', ArrowUp: '↑', ArrowDown: '↓', Escape: 'Esc', Enter: 'Enter',
        Tab: 'Tab', Backspace: 'Bksp', Delete: 'Del', Mouse0: 'L-Click', Mouse1: 'M-Click', Mouse2: 'R-Click',
        Mouse3: 'Mouse4', Mouse4: 'Mouse5', WheelUp: 'Wheel↑', WheelDown: 'Wheel↓'
    };
    function keyLabel(key) {
        if (!key) return '';
        if (NAMES[key]) return NAMES[key];
        return key.length === 1 ? key.toUpperCase() : key;
    }
    // A readable name: "system_toggle_perf" -> "Toggle perf (bro)".
    function actionLabel(a) {
        var sys = a.indexOf('system_') === 0;
        var s = (sys ? a.slice(7) : a).replace(/[_-]+/g, ' ').replace(/([a-z])([A-Z])/g, '$1 $2');
        s = s.charAt(0).toUpperCase() + s.slice(1).toLowerCase();
        return sys ? s + '  (bro)' : s;
    }
    function sortActions(list) {
        return list.slice().sort(function(a, b) {
            var sa = a.action.indexOf('system_') === 0 ? 1 : 0, sb = b.action.indexOf('system_') === 0 ? 1 : 0;
            if (sa !== sb) return sa - sb;
            return a.action < b.action ? -1 : (a.action > b.action ? 1 : 0);
        });
    }

    // The actions a press toggles: input.actions.toggle, a comma list.
    function toggled() {
        return String(bro.settings.get('input.actions.toggle') || '').split(',')
            .map(function(s) { return s.trim(); }).filter(function(s) { return s; });
    }
    function setToggled(action, on) {
        var list = toggled().filter(function(a) { return a !== action; });
        if (on) list.push(action);
        UI.write('input.actions.toggle', list.join(','));
    }

    function stopCapture() { capturing = null; render(); }
    function beginCapture(action, slot) { capturing = { action: action, slot: slot }; render(); }

    function applyCaptureKey(key) {
        if (!capturing) return;
        var action = capturing.action;
        var keys = bro.settings.getActionKeys(action) || [];
        // Esc cancels a capture instead of binding itself.
        if (key === 'Escape') { stopCapture(); return; }
        // A key bound elsewhere moves here: no silent double-bind.
        var owner = bro.settings.getKeyAction(key);
        if (owner && owner !== action)
            bro.settings.rebindAction(owner, (bro.settings.getActionKeys(owner) || []).filter(function(k) { return k !== key; }));
        var next = keys.slice();
        if (capturing.slot < 0) { if (next.indexOf(key) < 0) next.push(key); }
        else next[capturing.slot] = key;
        next = next.filter(function(k, i) { return next.indexOf(k) === i; });
        bro.settings.rebindAction(action, next);
        stopCapture();
    }

    function removeKey(action, slot) {
        var keys = bro.settings.getActionKeys(action) || [];
        if (slot < 0 || slot >= keys.length) return;
        keys.splice(slot, 1);
        bro.settings.rebindAction(action, keys);
        render();
    }

    function render() {
        try { renderImpl(); }
        catch (e) {
            actionsList.innerHTML = '';
            el('div', 'no-actions', actionsList, 'Input panel error: ' + (e && e.message ? e.message : e));
        }
    }

    function renderImpl() {
        var getApp = bro.settings.getAppActions || bro.settings.getActions;
        var actions = sortActions(getApp.call(bro.settings));
        actionsList.innerHTML = '';
        if (actions.length === 0) { el('div', 'no-actions', actionsList, 'This app defines no controls.'); return; }
        var on = toggled();
        actions.forEach(function(a) { buildRow(a, on.indexOf(a.action) >= 0); });
    }

    function buildRow(action, isToggled) {
        var row = el('div', 'action-row', actionsList);
        var name = el('span', 'action-name' + (action.action.indexOf('system_') === 0 ? ' system' : ''), row, actionLabel(action.action));
        name.title = action.action;
        (action.keys || []).forEach(function(k, i) { row.appendChild(buildKeyChip(action.action, i, k)); });
        if (capturing && capturing.action === action.action && capturing.slot < 0) {
            el('span', 'key-chip capturing', row, 'press a key…');
        } else {
            var add = UI.button(row, '+', function(e) {
                e.stopPropagation();
                if (capturing) { stopCapture(); return; }
                beginCapture(action.action, -1);
            }, 'small ghost');
            add.title = 'Add a key';
        }
        var reset = UI.button(row, 'default', function(e) {
            e.stopPropagation();
            bro.settings.resetAction(action.action);
            render();
        }, 'small ghost');
        reset.title = 'Back to the default keys';
        if (action.action.indexOf('system_') !== 0) {
            var t = el('span', 'pill tag' + (isToggled ? ' on' : ''), row, 'Press to toggle');
            t.title = 'A press holds it on, the next lets go';
            t.setAttribute('data-action', action.action);
            t.addEventListener('click', function(e) {
                e.stopPropagation();
                setToggled(action.action, !isToggled);
                render();
            });
        }
    }

    function buildKeyChip(action, slot, key) {
        var isCapturing = capturing && capturing.action === action && capturing.slot === slot;
        var chip = el('span', 'key-chip' + (isCapturing ? ' capturing' : ''), null, isCapturing ? 'press a key…' : keyLabel(key));
        chip.title = isCapturing ? 'Press any key to rebind, Esc to cancel' : 'Click to change, right-click to remove';
        chip.addEventListener('click', function(e) {
            e.stopPropagation();
            if (capturing) { stopCapture(); return; }
            beginCapture(action, slot);
        });
        chip.addEventListener('contextmenu', function(e) {
            e.preventDefault();
            e.stopPropagation();
            if (!capturing) removeKey(action, slot);
        });
        return chip;
    }

    function isModifierOnly(key) { return key === 'Shift' || key === 'Control' || key === 'Alt' || key === 'Meta'; }

    // Capture listens on window so it fires regardless of focus target.
    window.addEventListener('keydown', function(e) {
        if (!capturing) return;
        e.preventDefault();
        e.stopPropagation();
        if (!isModifierOnly(e.key)) applyCaptureKey(e.key);
    }, true);
    // Mouse buttons and the wheel bind too while capturing.
    window.addEventListener('mousedown', function(e) {
        if (!capturing) return;
        e.preventDefault();
        e.stopPropagation();
        applyCaptureKey('Mouse' + e.button);
    }, true);
    window.addEventListener('wheel', function(e) {
        if (!capturing) return;
        e.preventDefault();
        e.stopPropagation();
        applyCaptureKey(e.deltaY < 0 ? 'WheelUp' : 'WheelDown');
    }, { capture: true, passive: false });
    document.body.addEventListener('click', function() { if (capturing) stopCapture(); });

    // The tab's reset: every binding and toggle (kept to put back).
    tab.resets = function() { return ['input.actions']; };
    tab.show = render;
    tab.resize = function(w, h) { actionsList.style.setProperty('max-height', Math.max(80, h - 90) + 'px'); };
    var bindings = UI.group(tab.page, { title: 'Bindings' });
    var br = el('div', 'row', bindings.body);
    UI.resetButton(br, document.getElementById('footer'), {
        label: 'Reset every binding…', what: function() { return 'every control'; },
        snapshot: function() {
            var snap = {};
            (bro.settings.getAppActions || bro.settings.getActions).call(bro.settings)
                .forEach(function(a) { snap[a.action] = (a.keys || []).slice(); });
            return snap;
        },
        doReset: function() { bro.settings.resetAllActions(); },
        restore: function(snap) { for (var a in snap) bro.settings.rebindAction(a, snap[a]); },
        after: render
    }).id = 'reset-bindings';
})();
