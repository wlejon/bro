// What the viewer asks of every page (engine/viewer_style.h): text larger
// (absolute sizes scaled once, relative ones following), a minimum size, a
// font put ahead, wider spacing, forced colours, and the media features
// prefers-contrast, forced-colors and prefers-reduced-transparency. The page
// does nothing; its computed style and layout show the change.

bro.settings.reset('text', { scope: 'both' });
bro.settings.reset('appearance', { scope: 'both' });
document.body.innerHTML =
    '<div id="a" style="font-size:20px;line-height:1.2;color:rgb(200,0,0);background:rgb(250,250,250);box-shadow:0 0 3px black">' +
    '<span id="w">Wide words here</span> <span id="h" style="font-size:0.5em">half</span></div>' +
    '<p id="p" style="font-size:16px;margin:0">para</p><div id="tiny" style="font-size:9px">tiny</div>' +
    '<a id="l" href="#x">link</a><div id="keep" style="forced-color-adjust:none;color:rgb(0,128,0)">keep</div>';
flush();
const cs = (id) => getComputedStyle(document.getElementById(id));
const px = (v) => parseFloat(v);
const set = (k, v) => { bro.settings.set(k, v); flush(); };
const wide0 = document.getElementById('w').getBoundingClientRect().width;

set('text.scale', 1.5);
assert(px(cs('a').fontSize) === 30, '20px scaled once: ' + cs('a').fontSize);
assert(px(cs('w').fontSize) === 30, 'inherited, not again: ' + cs('w').fontSize);
assert(px(cs('h').fontSize) === 15, '0.5em of the scaled parent: ' + cs('h').fontSize);
const wide1 = document.getElementById('w').getBoundingClientRect().width;
assert(wide1 > wide0 * 1.4, 'the text lays out larger: ' + wide0 + ' -> ' + wide1);
set('text.scale', 1);
assert(px(cs('a').fontSize) === 20, 'and back: ' + cs('a').fontSize);

set('text.minSize', 14);
assert(px(cs('tiny').fontSize) === 14, 'no font below the minimum: ' + cs('tiny').fontSize);
assert(px(cs('a').fontSize) === 20, 'larger ones untouched');
set('text.minSize', 0);

set('text.lineHeight', 1.5);
set('text.letterSpacing', 0.12);
set('text.wordSpacing', 0.16);
set('text.paragraphSpacing', 2);
assert(cs('a').lineHeight === '1.5' || px(cs('a').lineHeight) === 30, 'line height at least 1.5: ' + cs('a').lineHeight);
assert(Math.abs(px(cs('a').letterSpacing) - 2.4) < 0.01, 'letter spacing 0.12em: ' + cs('a').letterSpacing);
assert(Math.abs(px(cs('a').wordSpacing) - 3.2) < 0.01, 'word spacing 0.16em: ' + cs('a').wordSpacing);
assert(px(cs('p').marginBottom) === 32, "a paragraph's spacing 2em: " + cs('p').marginBottom);
set('text.font', 'Atkinson Hyperlegible');
assert(cs('a').fontFamily.indexOf('Atkinson Hyperlegible') === 0 || cs('a').fontFamily.indexOf('"Atkinson Hyperlegible"') === 0,
       'their font ahead: ' + cs('a').fontFamily);
bro.settings.reset('text', { scope: 'both' });
flush();
assert(cs('a').letterSpacing === 'normal' || px(cs('a').letterSpacing) === 0, 'reset hands the page back: ' + cs('a').letterSpacing);

// Media features.
const mm = (q) => matchMedia(q).matches;
assert(mm('(prefers-contrast: no-preference)') && mm('(forced-colors: none)') && mm('(prefers-reduced-transparency: no-preference)'),
       'nothing asked by default');
set('appearance.contrast', 'more');
assert(mm('(prefers-contrast: more)') && mm('(prefers-contrast)'), 'more contrast');
set('appearance.contrast', 'no-preference');
set('appearance.reduceTransparency', true);
assert(mm('(prefers-reduced-transparency: reduce)'), 'less transparency');
set('appearance.reduceTransparency', false);

// Forced colours: the palette replaces the page's.
set('appearance.forcedColors', 'dark');
assert(mm('(forced-colors: active)') && mm('(prefers-contrast: more)'), 'forced colours active, a high-contrast palette');
assert(cs('a').color === 'rgb(255, 255, 255)', 'text in the palette: ' + cs('a').color);
assert(cs('a').backgroundColor === 'rgb(0, 0, 0)', 'a painted background is the canvas: ' + cs('a').backgroundColor);
assert(cs('a').boxShadow === 'none', 'no shadows');
assert(cs('l').color === 'rgb(255, 255, 0)', 'links: ' + cs('l').color);
assert(cs('keep').color === 'rgb(0, 128, 0)', 'forced-color-adjust: none keeps its own');
set('appearance.forcedColors', 'warm');
assert(mm('(prefers-contrast: custom)') && cs('a').color === 'rgb(61, 61, 61)', 'a softer palette: ' + cs('a').color);
set('appearance.forcedColors', 'custom');
set('appearance.forcedColors.text', '#00ff00');
assert(cs('a').color === 'rgb(0, 255, 0)', 'their own palette: ' + cs('a').color);
set('appearance.forcedColors', 'off');
assert(cs('a').color === 'rgb(200, 0, 0)' && mm('(forced-colors: none)'), "the page's colours back: " + cs('a').color);

bro.settings.reset('text', { scope: 'both' });
bro.settings.reset('appearance', { scope: 'both' });
