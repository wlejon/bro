// The Audio panel's Captions tab (system/settings/audio.html): the app's
// captions (bro.audio.caption) shown over it, with sounds described as well
// as speech, their size, backing and place, and marks at the screen's edge
// toward the loudest sounds (engine/captions.h, system/captions.html).
(function() {
    var AP = AudioPanel, UI = AP.UI, el = AP.el;
    var tab = AP.addTab('captions', 'Captions', { what: 'caption settings', resets: function() { return ['captions']; } });
    var sliders = [];
    function row(parent, label) {
        var r = el('div', 'row', parent);
        UI.css(el('span', 'label', r, label), { width: '120px' });
        return r;
    }

    (function() {
        var c = AP.group(tab.page, { title: 'Captions', key: 'captions.show', switchLabel: 'On',
            hint: 'What an app captions as it plays: who speaks and what, and sounds described. Apps that caption their sound show it here.' });
        var sr = row(c.body, 'Sounds');
        UI.toggle(sr, { key: 'captions.sounds', label: 'Describe sounds too, like [door slams]' }).el.id = 'captions-sounds';
        var size = UI.slider(c.body, { label: 'Size', key: 'captions.size', min: 0.5, max: 3, step: 0.05, snap: 1, snapBy: 0.04,
            fmt: function(v) { return Math.round(v * 100) + '%'; } });
        size.input.id = 'captions-size';
        sliders.push(size);
        var bg = UI.slider(c.body, { label: 'Backing', key: 'captions.background', min: 0, max: 1, step: 0.05,
            fmt: function(v) { return v < 0.01 ? 'none' : Math.round(v * 100) + '% dark'; } });
        bg.input.id = 'captions-background';
        sliders.push(bg);
        var pr = row(c.body, 'Place');
        UI.seg(pr, { key: 'captions.position', options: [['bottom', 'Bottom'], ['top', 'Top']] }).el.id = 'captions-position';
        var tr = row(c.body, '');
        UI.button(tr, 'Show a sample', function() {
            bro.audio.caption('Captions look like this.', { speaker: 'Bro' });
            bro.audio.caption('a soft chime', { sound: true });
        }, 'small').id = 'captions-sample';

        var s = AP.group(tab.page, { title: 'Sound indicators', key: 'captions.indicators', switchLabel: 'On',
            hint: 'Marks at the edge of the screen point toward the loudest sounds in a 3D world, brighter the louder, named by what they are.' });
        UI.css(el('div', 'group-hint', s.body, 'Ahead is the top edge, behind the bottom.'), { margin: '4px 0 0 0' });
    })();

    tab.resize = function(w) {
        var sw = Math.max(160, Math.min(380, w - 30 - 120 - 130));
        sliders.forEach(function(s) { s.input.style.setProperty('width', sw + 'px'); s.value.style.setProperty('width', '110px'); });
    };
})();
