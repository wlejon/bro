// font-kerning: none sets every pair as far apart as its letters alone, in
// layout and paint; auto and normal kern; it inherits, font-feature-settings
// goes over it, and the font shorthand puts it back.

const fs = require('fs');
const path = require('path');
const raw = fs.readFileSync(path.join(process.env.BRO_APP_DIR, '..', 'style', 'font_face_app', 'ui', 'fonts', 'Inter-Regular.ttf'));
document.fonts.add(new FontFace('Kerned', raw.buffer.slice(raw.byteOffset, raw.byteOffset + raw.byteLength)));

const root = document.createElement('div');
document.body.appendChild(root);
function width(text, style, outer = '') {
    root.innerHTML = `<div style="font:100px Kerned;${outer}"><span style="${style}">${text}</span></div>`;
    return root.querySelector('span').getBoundingClientRect().width;
}
const apart = width('T', '') + width('o', ''), kerned = width('To', '');
assert(kerned < apart - 2, `the font kerns To: ${kerned}, apart ${apart}`);
const same = (a, b, what) => assert(Math.abs(a - b) < 0.05, `${what}: ${a}, wanted ${b}`);
same(width('To', 'font-kerning:none'), apart, 'none');
same(width('To', 'font-kerning:normal'), kerned, 'normal');
same(width('To', '', 'font-kerning:none'), apart, 'inherited');
same(width('To', "font-kerning:none;font-feature-settings:'kern' 1"), kerned, 'font-feature-settings goes over it');
same(width('To', 'font:100px Kerned', 'font-kerning:none'), kerned, 'the shorthand resets it');
width('To', 'font-kerning:none');
assert(getComputedStyle(root.querySelector('span')).fontKerning === 'none', 'computed');
root.innerHTML = '';
console.log('font-kerning: ok');
