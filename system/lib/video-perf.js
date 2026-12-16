// The Video panel's Performance tab (system/settings/video.html): how the
// frames are going as the other tabs are changed (the rate, each frame's time
// over the last seconds against the cap, where a frame's time goes), the
// overlay that shows it over the app, and what this app allows.
(function() {
    var VP = VideoPanel, UI = VP.UI, el = VP.el, out = VP.out;

    var tab = VP.addTab('performance', 'Performance', { what: 'performance view' });
    var fpsText, msText, plot, bars = {}, partTags = {}, history = [];
    // (present: the frame's layers onto the window on the GPU; picture: the
    // picture pass's part of it, 0 with a neutral picture.)
    var PHASES = [['js', 'Script'], ['layout', 'Layout'], ['raster', 'Raster'], ['gpu', 'GPU'], ['draw', 'Draw'],
                  ['present', 'Present'], ['picture', 'Picture pass']];
    var SECONDS = 10, PER_SECOND = 10;

    (function() {
        var f = UI.group(tab.page, { title: 'Frames' });
        var r = VP.row(f.body, 'Rate');
        fpsText = el('span', 'bigtone', r, '');
        fpsText.id = 'perf-fps';
        UI.spacer(r, 16);
        msText = el('span', 'muted', r, '');
        plot = el('canvas', null, f.body);
        plot.id = 'perf-plot';
        UI.css(plot, { 'margin-top': '8px' });

        var p = UI.group(tab.page, { title: 'Where a frame goes' });
        PHASES.forEach(function(ph) {
            var row = VP.row(p.body, ph[1]);
            var m = UI.meter(row, 260);
            var t = UI.css(el('span', 'value', row, ''), { 'margin-left': '8px' });
            bars[ph[0]] = { m: m, t: t };
        });

        var o = UI.group(tab.page, { title: 'Overlay' });
        var orow = VP.row(o.body, 'Over the app');
        UI.button(orow, 'Show or hide (F8)', function() { __bro.menu.click('__system.togglePerf'); }).id = 'perf-overlay';

        var a = UI.group(tab.page, { title: 'This app allows', hint: 'An app can turn parts of your video settings off while it runs, such as a game whose look depends on its exact colours. Your settings return in other apps.' });
        var ar = el('div', 'row', a.body);
        var names = { picture: 'Picture', colorVision: 'Colour vision', quality: 'Quality', comfort: 'Comfort' };
        (out ? out.parts : []).forEach(function(part) {
            partTags[part] = el('span', 'pill tag', ar, names[part] || part);
            partTags[part].id = 'allows-' + part;
        });
    })();

    function drawPlot() {
        var w = plot.width, h = plot.height, g = plot.getContext('2d');
        g.fillStyle = '#141619'; g.fillRect(0, 0, w, h);
        var cap = Number(bro.settings.get('graphics.maxFps')) || 0;
        var top = 1000 / 30;   // 33 ms at the top
        function y(ms) { return h - Math.min(1, ms / top) * (h - 4) - 2; }
        g.strokeStyle = '#22262b'; g.lineWidth = 1;
        [1000 / 120, 1000 / 60].forEach(function(ms) { g.beginPath(); g.moveTo(0, y(ms)); g.lineTo(w, y(ms)); g.stroke(); });
        g.fillStyle = '#6b737c'; g.font = '10px system-ui, sans-serif';
        g.fillText('60 fps', 4, y(1000 / 60) - 3);
        g.fillText('120', 4, y(1000 / 120) - 3);
        if (cap > 0) {
            g.strokeStyle = '#5c4b1f';
            g.beginPath(); g.moveTo(0, y(1000 / cap)); g.lineTo(w, y(1000 / cap)); g.stroke();
        }
        var n = SECONDS * PER_SECOND, step = w / (n - 1);
        g.strokeStyle = '#3fb27f'; g.lineWidth = 1.5;
        g.beginPath();
        for (var i = 0; i < history.length; i++) {
            var x = w - (history.length - 1 - i) * step;
            if (i === 0) g.moveTo(x, y(history[i])); else g.lineTo(x, y(history[i]));
        }
        g.stroke();
    }

    tab.show = function() {
        var pol = (out && out.policy()) || {};
        for (var k in partTags) {
            partTags[k].className = 'pill tag' + (pol[k] !== false ? ' on' : '');
            partTags[k].title = pol[k] !== false ? 'Applies in this app' : 'Off in this app';
        }
    };
    tab.tick = function() {
        var p = __bro.perf;
        if (!p) return;
        fpsText.textContent = Math.round(p.fps) + ' fps';
        msText.textContent = p.frameTime.toFixed(2) + ' ms a frame';
        history.push(p.frameTime);
        if (history.length > SECONDS * PER_SECOND) history.shift();
        PHASES.forEach(function(ph) {
            var ms = Number(p[ph[0]]) || 0;
            bars[ph[0]].m.set(Math.min(1, ms / 8));
            bars[ph[0]].t.textContent = ms.toFixed(2) + ' ms';
        });
        drawPlot();
    };
    tab.resize = function(w) {
        plot.width = Math.max(200, Math.min(900, w - 30));
        plot.height = 120;
        plot.style.setProperty('width', plot.width + 'px');
        plot.style.setProperty('height', plot.height + 'px');
        drawPlot();
    };
})();
