// Which font draws a character that needs another: emoji sequences and letters
// with marks stay whole, variation selectors choose colours or ink, the page's
// language is followed, and an underline goes where its font says.

const path = require('path');
const dir = path.join(process.env.BRO_APP_DIR, '..', 'style', 'font_face_app', 'ui', 'fonts');
const file = path.join(dir, 'Inter-Regular.ttf').replace(/\\/g, '/');
const style = document.createElement('style');
style.textContent = `
@font-face { font-family: Page; src: url("${file}"); }
@font-face { font-family: NoAccents; src: url("${file}"); unicode-range: U+20-7E; }
@font-face { font-family: Small; src: url("${file}"); size-adjust: 50%; }`;
document.head.appendChild(style);
const root = document.createElement('div');
root.style.cssText = 'position:absolute;left:10px;top:10px;background:#fff;white-space:pre';
document.body.appendChild(root);

const show = (text, css = 'font: 40px Page') => {
  root.innerHTML = `<span style="${css}">${text}</span>`;
  return root.firstChild.getBoundingClientRect();
};
const width = (text, css) => show(text, css).width;
function near(got, want, what, within = 0.6) {
  assert(Math.abs(got - want) <= within, `${what}: ${got}, not ${want}`);
}
// Pixels whose channels differ much, and dark ones.
function inks() {
  flush();
  const r = root.getBoundingClientRect();
  const { data } = getPixels(Math.floor(r.x), Math.floor(r.y), Math.ceil(r.width), Math.ceil(r.height));
  let colored = 0, dark = 0;
  for (let i = 0; i < data.length; i += 4) {
    const hi = Math.max(data[i], data[i + 1], data[i + 2]), lo = Math.min(data[i], data[i + 1], data[i + 2]);
    if (hi - lo > 60) ++colored;
    else if (hi < 100) ++dark;
  }
  return { colored, dark };
}

// A letter and its mark: as wide as the letter, however far apart letters are.
const e = width('e');
near(width('e\u0301'), e, 'e with an accent');
near(width('xe\u0301x', 'font: 40px Page; letter-spacing: 0') , width('x\u00E9x'), 'and as one character');
// A font for ASCII alone lacks the accent: the next has both.
near(width('e\u0301', 'font: 40px NoAccents, Small'), e / 2, 'a letter goes with its mark to a font that has both');
near(width('e', 'font: 40px NoAccents, Small'), e, 'and without one stays');

// Joiners and selectors take no room and change no font.
near(width('a\u200Db\u2060c\uFE0Fd'), width('abcd'), 'invisible characters', 1);

// Where the system has emoji in colours.
show('\u{1F600}');
if (inks().colored > 50) {
  const one = width('\u{1F468}');
  near(width('\u{1F44D}\u{1F3FD}'), width('\u{1F44D}'), 'a thumb and its skin tone are one picture', 2);
  assert(width('\u{1F468}\u200D\u{1F4BB}') < one * 1.5, 'joined emoji are one picture');
  show('\u2764\uFE0F');
  const heart = inks();
  assert(heart.colored > 50, `U+FE0F is in colours: ${JSON.stringify(heart)}`);
  show('\u231B');
  assert(inks().colored > 50, 'an emoji by default is, unasked');
  show('\u231B\uFE0E');
  const glass = inks();
  // (In ink only where some font has it so.)
  if (glass.dark > 50) assert(glass.colored === 0, `U+FE0E is in ink: ${JSON.stringify(glass)}`);
}

// Set anew, the page's language is measured with; what it is not about stays.
const before = width('abc');
document.documentElement.lang = 'ja';
const han = width('\u76F4\u9AA8');
near(width('abc'), before, 'letters in a Japanese page');
document.documentElement.lang = 'zh-TW';
// (PingFang's are 1.02 em wide.)
near(width('\u76F4\u9AA8'), han, 'ideographs are about as wide in a Chinese one', 2);

// Families that macOS has only to download, asked for by name: the next is
// taken, and nothing waits for a download.
for (const name of ['Osaka', 'LiSong Pro', 'Apple LiGothic']) {
  const asked = performance.now();
  assert(width('abc', `font: 40px "${name}", Page`) > 0, `${name} or the next`);
  assert(performance.now() - asked < 5000, `${name} is not waited for`);
}
document.documentElement.removeAttribute('lang');

// Underlines: rows of the picture that are red along most of the text.
function underline(css) {
  show('nnnnnnnn', `font: 80px/120px Page; text-decoration: underline red; color: transparent; text-decoration-skip-ink: none; ${css}`);
  flush();
  const r = root.getBoundingClientRect(), x = Math.round(r.x + r.width / 2);
  const { data } = getPixels(x, Math.floor(r.y), 1, Math.ceil(r.height));
  let top = -1, rows = 0;
  for (let y = 0; y * 4 < data.length; ++y) {
    if (data[y * 4] < 200 || data[y * 4 + 1] > 128) continue;
    if (top < 0) top = y;
    ++rows;
  }
  return { top, rows };
}
const thin = underline('text-decoration-thickness: 2px'), thick = underline('text-decoration-thickness: 9px');
near(thick.rows - thin.rows, 7, 'a thickness in pixels', 1);
const own = underline('text-decoration-thickness: from-font; text-underline-position: from-font');
assert(own.rows >= 2 && own.rows <= 12, `the font's own: ${JSON.stringify(own)}`);
const moved = underline('text-decoration-thickness: from-font; text-underline-position: from-font; text-underline-offset: 6px');
near(moved.top - own.top, 6, 'and moved from there', 1);
near(moved.rows, own.rows, 'as thick', 1);
console.log('font clusters: ok');
