// The Audio panel's Output tab (system/settings/audio.html): how the limiter
// catches peaks and what it is doing, the output gain, levels and loudness
// in and out, the delay the output adds, and what this app allows.
(function() {
    var AP = AudioPanel, UI = AP.UI, el = AP.el, out = AP.out;

    var tab = AP.addTab('output', 'Output', {
        what: 'output settings', resets: function() { return ['audio.limiter', 'audio.output']; }
    });
    var limMeter, limText, inM, outM, loudIn, loudOut, devText, limDelay, slowNote, partTags = {}, gainSlider;

    (function() {
        var l = UI.group(tab.page, { title: 'Limiter', hint: 'The app decides whether its sound is limited and how loud it may get; you choose how peaks are caught.' });
        var r = el('div', 'row', l.body);
        el('span', 'label', r, 'Catches peaks');
        UI.seg(r, { key: 'audio.limiter.mode', options: [['instant', 'Instantly', 'No delay; a hard peak can sound clipped'],
                                                         ['lookahead', 'Ahead of time', 'Smoother on hard peaks; adds 5 ms of delay']] });
        var mr = el('div', 'row', l.body);
        el('span', 'label', mr, 'Working');
        limMeter = UI.meter(mr, 220, 'reduce');
        limText = UI.css(el('span', 'value', mr, ''), { 'margin-left': '8px' });
        gainSlider = UI.slider(l.body, { label: 'Output gain', key: 'audio.output.gain', min: -18, max: 12, step: 0.1, snap: 0, snapBy: 0.2,
                                         fmt: function(v) { return UI.dbText(v); } });

        var m = UI.group(tab.page, { title: 'Levels' });
        function pair(label) {
            var row = el('div', 'row', m.body);
            el('span', 'label', row, label);
            var meter = UI.stereoMeter(row, 300);
            var text = UI.css(el('span', 'value', row, ''), { 'margin-left': '8px', width: '90px' });
            return { meter: meter, text: text };
        }
        inM = pair('Into the stage');
        outM = pair('Out');
        loudIn = inM.text;
        loudOut = outM.text;

        var d = UI.group(tab.page, { title: 'Delay' });
        var dr = el('div', 'row', d.body);
        el('span', 'label', dr, 'Audio device');
        devText = el('span', 'readout', dr, '');
        var lr = el('div', 'row', d.body);
        el('span', 'label', lr, 'Limiter');
        limDelay = el('span', 'readout', lr, '');
        slowNote = UI.css(el('div', 'note info', d.body, ''), { display: 'none', 'margin-top': '6px' });

        var p = UI.group(tab.page, { title: 'This app allows', hint: 'An app can turn parts of your audio settings off while it runs, such as a rhythm game that needs its exact mix. Your settings return in other apps.' });
        var pr = el('div', 'row', p.body);
        var names = { groups: 'Groups', eq: 'Tone EQ', correction: 'Correction', hearing: 'Hearing', spatial: 'Space', dynamics: 'Dynamics' };
        (out ? out.parts : []).forEach(function(part) {
            partTags[part] = el('span', 'pill tag', pr, names[part] || part);
        });
    })();

    function lufs(v) { return v > -69 ? v.toFixed(1) + ' LUFS' : ''; }

    tab.show = function() {
        var pol = (out && out.policy()) || {};
        for (var k in partTags) {
            partTags[k].className = 'pill tag' + (pol[k] !== false ? ' on' : '');
            partTags[k].title = pol[k] !== false ? 'Applies in this app' : 'Off in this app';
        }
    };
    tab.tickIdle = true;
    tab.tick = function(mt) {
        limMeter.set(Math.min(1, -mt.limiter / 20));
        limText.textContent = mt.limiter < -0.05 ? UI.dbText(mt.limiter) : 'idle';
        inM.meter.set(UI.meterPos(mt.in.peak[0]), UI.meterPos(mt.in.peak[1]));
        outM.meter.set(UI.meterPos(mt.out.peak[0]), UI.meterPos(mt.out.peak[1]));
        loudIn.textContent = mt.active ? lufs(mt.loudnessIn) : '';
        loudOut.textContent = mt.active ? lufs(mt.loudness) : '';
        var lat = out.latency();
        devText.textContent = lat.deviceMs > 0 ? lat.deviceMs.toFixed(1) + ' ms at ' + (lat.sampleRate / 1000) + ' kHz' : 'not open';
        limDelay.textContent = lat.lookaheadMs > 0 ? lat.lookaheadMs.toFixed(1) + ' ms' : 'none';
        var slow = lat.deviceMs > 30;
        slowNote.style.setProperty('display', slow ? 'block' : 'none');
        if (slow) slowNote.textContent = 'Your audio device takes ' + Math.round(lat.deviceMs) + ' ms to play what bro gives it. Bluetooth and some drivers add this; wired output is usually quicker.';
    };
    tab.resize = function(w) { gainSlider.input.style.setProperty('width', Math.max(160, Math.min(320, w - 30 - 120 - 84)) + 'px'); };
})();
