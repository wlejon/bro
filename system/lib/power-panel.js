// The Power settings panel (system/settings/power.html): the battery as the
// engine reads it and the viewer's battery saver, which holds every app to a
// lower frame rate and trims the costliest 3D effects (engine/power_saver.h).
(function() {
    var UI = PanelUI, el = UI.el;
    var PP = PanelTabs.create({
        resetAll: { label: 'Reset all power…', what: 'every power setting', prefixes: ['power'], id: 'reset-power' }
    });
    window.PowerPanel = PP;
    var sliders = [];

    var tab = PP.addTab('saver', 'Battery saver', { what: 'power settings', resets: function() { return ['power']; } });
    var status;
    (function() {
        var b = PP.group(tab.page, { title: 'Battery' });
        status = el('div', 'battery', b.body);
        status.id = 'power-status';

        var g = PP.group(tab.page, { title: 'Battery saver',
            hint: 'Every app runs slower and plainer to make the battery last: a lower frame rate, and without the costliest 3D effects.' });
        UI.seg(PP.row(g.body, 'Turn on'), { key: 'power.saver',
            options: [['off', 'Never'], ['low', 'When low'], ['battery', 'On battery'], ['always', 'Always']] }).el.id = 'power-saver';
        var low = UI.slider(g.body, { label: 'Low is', key: 'power.lowPercent', min: 5, max: 50, step: 1,
            fmt: function(v) { return Math.round(v) + '% or less'; } });
        low.input.id = 'power-low';
        sliders.push(low);
        UI.seg(PP.row(g.body, 'Frame rate'), { key: 'power.saverFps',
            options: [['20', '20'], ['30', '30'], ['45', '45'], ['60', '60'], ['0', 'Unchanged']] }).el.id = 'power-fps';
        UI.toggle(PP.row(g.body, 'Effects'), { key: 'power.saverEffects',
            label: 'Turn off ambient occlusion, reflections, bounce light and lens effects, and render at 75%' }).el.id = 'power-effects';
        UI.css(el('div', 'group-hint', g.body, 'A window in the background is held to its own rate too (Video, Display).'), { margin: '4px 0 0 0' });
    })();

    function draw() {
        var s = __bro.power.state();
        var what = { battery: 'On battery', charging: 'Charging', charged: 'Charged', mains: 'No battery (on mains power)', unknown: 'Unknown' }[s.state] || s.state;
        var text = what + (s.percent >= 0 ? ', ' + s.percent + '%' : '');
        if (s.state === 'battery' && s.secondsLeft > 0) text += ', about ' + Math.round(s.secondsLeft / 60) + ' min left';
        status.textContent = text;
        if (s.saver) el('span', 'on', status, 'Saver on' + (s.saverFps ? ' (' + s.saverFps + ' fps)' : ''));
    }
    UI.onRefresh(draw);
    tab.show = draw;
    var lastTick = 0;
    tab.tick = function() {
        var now = Date.now();
        if (now - lastTick < 2000) return;
        lastTick = now;
        draw();
    };
    PP.resize = function(w) {
        var sw = Math.max(160, Math.min(380, w - 30 - 120 - 130));
        sliders.forEach(function(s) { s.input.style.setProperty('width', sw + 'px'); s.value.style.setProperty('width', '110px'); });
    };
    tab.resize = PP.resize;
})();
