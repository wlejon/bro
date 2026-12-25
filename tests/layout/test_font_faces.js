// What a @font-face rule says of its font (unicode-range, size-adjust,
// ascent-override), the families after the first, small capitals and
// font-synthesis, and FontFace's descriptors.

const path = require('path');
const fs = require('fs');
const dir = path.join(process.env.BRO_APP_DIR, '..', 'style', 'font_face_app', 'ui', 'fonts');
const file = path.join(dir, 'Inter-Regular.ttf');
const src = `src: url("${file.replace(/\\/g, '/')}")`;

const style = document.createElement('style');
style.textContent = `
@font-face { font-family: Plain; ${src}; }
@font-face { font-family: Half; ${src}; size-adjust: 50%; }
@font-face { font-family: Tall; ${src}; ascent-override: 200%; descent-override: 100%; line-gap-override: 0%; }
@font-face { font-family: Digits; ${src}; unicode-range: U+30-39; }
@font-face { font-family: Widths; ${src}; font-stretch: 75%; size-adjust: 50%; }
@font-face { font-family: Widths; ${src}; font-stretch: 100% 125%; }
@font-face { font-family: Split; ${src}; unicode-range: U+20-7E; }
@font-face { font-family: Split; ${src}; unicode-range: U+30-39; size-adjust: 200%; }`;
document.head.appendChild(style);
const root = document.createElement('div');
document.body.appendChild(root);

function box(css, text) {
  root.innerHTML = `<span style="${css}">${text}</span>`;
  return root.firstChild.getBoundingClientRect();
}
const width = (css, text) => box(css, text).width;
function near(got, want, what, within = 0.6) {
  assert(Math.abs(got - want) <= within, `${what}: ${got}, not ${want}`);
}

// Hinted in full, as a page's faces are on Linux, each glyph's advance is whole
// pixels: four of them at twice the size are not quite twice as wide.
const hinted = process.platform === 'linux' ? 4 : 0.6;

const letters = width('font: 40px Plain', 'nnnn'), digits = width('font: 40px Plain', '1234');
assert(letters > 40 && digits > 40, 'the font is there');

near(width('font: 40px Half', 'nnnn'), letters / 2, 'size-adjust: 50%');
near(box('font: 40px Tall', 'nnnn').height, 120, 'ascent- and descent-override make the line');
near(width('font: 40px Tall', 'nnnn'), letters, 'and leave the advances');

// Characters outside a face's range come from the next family, those in it do not.
near(width('font: 40px Digits, Half', 'nnnn'), letters / 2, 'letters, which Digits is not for');
near(width('font: 40px Digits, Half', '1234'), digits, 'digits, which it is for');
near(width('font: 40px Digits, Half', '1234nnnn'), digits + letters / 2, 'both');
// Two rules with one family are one font.
near(width('font: 40px Split', 'nnnn'), letters, 'the letters of one rule');
near(width('font: 40px Split', '1234'), digits * 2, 'the digits of the later one', hinted);

// The width picks among a family's faces.
near(width('font: 40px Widths', 'nnnn'), letters, 'normal width');
near(width('font: 40px Widths; font-stretch: condensed', 'nnnn'), letters / 2, 'condensed');
near(width('font: 40px Widths; font-stretch: 90%', 'nnnn'), letters / 2, 'the narrower first, up to normal');
near(width('font: 40px Widths; font-stretch: ultra-expanded', 'nnnn'), letters, 'the widest there is');
near(width('font: 40px Plain; font-variation-settings: \'wght\' 900', 'nnnn'), letters, 'a font that is not variable');

// The size goes by the height of an x.
const adjusted = width('font: 40px Plain; font-size-adjust: 0.4', 'nnnn');
near(width('font: 40px Plain; font-size-adjust: 0.8', 'nnnn'), adjusted * 2, 'twice the x-height', hinted);
near(width('font: 40px Half; font-size-adjust: 0.4', 'nnnn'), adjusted, "whatever the face's own size-adjust");
near(width('font: 40px Digits, Half; font-size-adjust: 0.4', 'nnnn'), adjusted, 'and in the fonts after the first');
near(width('font: 40px Plain; font-size-adjust: from-font', 'nnnn'), letters, "the font's own");

// Small capitals: made at 0.7, or the font's own; none where neither may be.
const caps = width('font: 40px Plain', 'NNNN');
const small = width('font: 40px Plain; font-variant-caps: small-caps', 'nnnn');
assert(small > caps * 0.5 && small < caps * 0.95, `small capitals lie below capitals: ${small} of ${caps}`);
near(width('font: 40px Plain; font-variant-caps: small-caps', 'NNNN'), caps, 'capitals stay');

// A weight and a slant that no face has are made, unless they are not to be.
{
  const dark = (css) => {
    box(`font: 60px Plain; color: #000; background: #fff; ${css}`, 'nnnnnnnn');
    flush();
    const r = root.firstChild.getBoundingClientRect();
    const { data } = getPixels(Math.floor(r.x), Math.floor(r.y), Math.ceil(r.width), Math.ceil(r.height));
    let n = 0;
    for (let i = 0; i < data.length; i += 4) n += 255 - data[i];
    return n / 255;
  };
  const plain = dark(''), bold = dark('font-weight: 700');
  assert(bold > plain * 1.1, `made bolder: ${bold} of ${plain}`);
  near(dark('font-weight: 700; font-synthesis: none'), plain, 'unless it is not to be', plain * 0.01);
  const small = dark('font-size: 16px'), smallBold = dark('font-size: 16px; font-weight: 700');
  assert(smallBold > small * 1.1, `and at the size of text: ${smallBold} of ${small}`);
  // Its outline is the edge of the letter, and nothing of how it was made: two
  // lines across an l.
  const ctx = document.createElement('canvas').getContext('2d');
  const lines = (font) => {
    ctx.clearRect(0, 0, 300, 150);
    ctx.font = font;
    ctx.lineWidth = 2;
    ctx.strokeText('l', 40, 130);
    const { data } = ctx.getImageData(0, 90, 300, 1);
    let n = 0;
    for (let x = 1; x < 300; x++) n += data[x * 4 + 3] > 127 && data[x * 4 - 1] <= 127;
    return n;
  };
  for (const size of [100, 140]) {
    assert(lines(`400 ${size}px Plain`) === 2, 'the edges of an l');
    assert(lines(`700 ${size}px Plain`) === 2, `of one made bolder: ${lines(`700 ${size}px Plain`)}`);
  }
  if (process.platform === 'darwin') {
    // It has a medium and a bold: past 500 the heavier is the nearer.
    near(width("font: 600 40px 'Helvetica Neue'", 'nnnn'), width("font: 700 40px 'Helvetica Neue'", 'nnnn'), 'semibold is bold', 0.01);
    assert(width("font: 500 40px 'Helvetica Neue'", 'nnnn') < width("font: 700 40px 'Helvetica Neue'", 'nnnn'), 'and medium is not');
  }
  // An installed family with a bold of its own is not made bolder still beside it.
  const own = dark('font-family: sans-serif; font-weight: 700');
  near(dark('font-family: Digits, sans-serif; font-weight: 700'), own, 'the bold of the next family as it is', own * 0.02);
}

const computed = (css, name) => { box(css, 'x'); return getComputedStyle(root.firstChild)[name]; };
assert(computed('font-variant: small-caps tabular-nums', 'fontVariant') === 'small-caps tabular-nums', 'font-variant is read back');
assert(computed('font-variant: none', 'fontVariantLigatures') === 'none', 'none is about ligatures');
assert(computed('font-synthesis: style', 'fontSynthesis') === 'style', 'font-synthesis is read back');
assert(computed('font-synthesis: style', 'fontSynthesisWeight') === 'none', 'what is not named is off');

assert(computed('font-stretch: semi-condensed', 'fontStretch') === '87.5%', 'font-stretch in percent');
assert(computed("font-variation-settings: 'wdth' 80",'fontVariationSettings') === '"wdth" 80', 'font-variation-settings');

assert(computed('font-size-adjust: cap-height 0.7', 'fontSizeAdjust') === 'cap-height 0.7', 'font-size-adjust');
assert(computed('font-palette: --mine', 'fontPalette') === '--mine', 'font-palette');
assert(computed('font-palette: mine', 'fontPalette') === 'normal', 'a palette without its dashes');

// A script's face says the same things.
const raw = fs.readFileSync(file);
const bytes = raw.buffer.slice(raw.byteOffset, raw.byteOffset + raw.byteLength);
const face = new FontFace('Mine', bytes, { sizeAdjust: '50%', unicodeRange: 'u+20-7e', weight: '100 900' });
assert(face.sizeAdjust === '50%' && face.unicodeRange === 'U+20-7E' && face.weight === '100 900', 'descriptors: ' + face.unicodeRange);
assert(face.ascentOverride === 'normal' && face.display === 'auto' && face.stretch === 'normal', 'and what they are unless said');
document.fonts.add(face);
near(width('font: 40px Mine', 'nnnn'), letters / 2, 'its size-adjust');
face.sizeAdjust = '100%';
near(root.firstChild.getBoundingClientRect().width, letters, 'set anew, the text follows');
function thrown(fn) { try { fn(); } catch (e) { return e.name; } return null; }
assert(thrown(() => { face.unicodeRange = 'nonsense'; }) === 'SyntaxError', 'a range that is none');
assert(thrown(() => new FontFace('X', bytes, { weight: 'heavy' })) === 'SyntaxError', 'a weight that is none');
const rule = [...document.fonts].find((f) => f.family === 'Half');
assert(rule && rule.sizeAdjust === '50%' && rule.status === 'loaded', "a rule's face says what the rule does");
assert(thrown(() => { rule.weight = '700'; }) === 'InvalidModificationError', 'and is changed by its rule');
console.log('font faces: ok');
