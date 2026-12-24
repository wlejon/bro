// Fonts that arrive while a page runs: a <style> with @font-face added by a
// script, and FontFace / document.fonts (js/font_face.js, engine/page_fonts.cpp).
// Before, faces were loaded with the page only: a later rule was ignored,
// silently, and there was no FontFace.

const fs = require('fs');
const path = require('path');
const file = path.join(process.env.BRO_APP_DIR, '..', 'style', 'font_face_app', 'ui', 'fonts', FONT());
function FONT() {
  const dir = path.join(process.env.BRO_APP_DIR, '..', 'style', 'font_face_app', 'ui', 'fonts');
  return fs.readdirSync(dir).filter((n) => /\.ttf$/i.test(n)).sort()[0];
}
const raw = fs.readFileSync(file);
const bytes = raw.buffer.slice(raw.byteOffset, raw.byteOffset + raw.byteLength);

const root = document.createElement('div');
document.body.appendChild(root);
function width(family) {
  root.innerHTML = `<span style="font: 40px ${family}, monospace">iiiiWWWW</span>`;
  return root.firstChild.getBoundingClientRect().width;
}
const mono = width('NoSuchFamily');

// A rule in a sheet that a script adds, laid out before and after.
assert(width('LateRule') === mono, 'no such face yet');
const style = document.createElement('style');
style.textContent = `@font-face { font-family: LateRule; src: url("${file.replace(/\\/g, '/')}"); }`;
document.head.appendChild(style);
const late = width('LateRule');
assert(Math.abs(late - mono) > 5, 'a later @font-face rule is loaded: ' + late + ' vs ' + mono);
assert([...document.fonts].some((f) => f.family === 'LateRule' && f.status === 'loaded'), 'document.fonts has it');

// One whose file is not there says so.
const bad = document.createElement('style');
bad.textContent = '@font-face { font-family: NoFile; src: url("no/such/file.ttf"); }';
document.head.appendChild(bad);
assert(document.fonts.check('16px NoFile') === false, 'check() is false for a face that failed');
assert(document.fonts.check('16px LateRule') && document.fonts.check('16px "Some System Font"'), 'and true for the others');

// A face from bytes. Text already on the page is laid out again when it comes.
root.innerHTML = '<span style="font: 40px FromBytes, monospace">iiiiWWWW</span>';
const span = root.firstChild;
assert(span.getBoundingClientRect().width === mono, 'FromBytes is not there yet');
const face = new FontFace('FromBytes', bytes, { weight: '400' });
assert(face.status === 'loaded' && face.family === 'FromBytes' && face.weight === '400' && face.style === 'normal', 'bytes load at once');
assert(!document.fonts.has(face), 'not in the set until added');
assert(document.fonts.add(face) === document.fonts && document.fonts.has(face), 'add() returns the set');
assert(Math.abs(span.getBoundingClientRect().width - late) < 0.01, 'the text on the page changed: ' + span.getBoundingClientRect().width + ' vs ' + late);

function thrown(fn) { try { fn(); } catch (e) { return e; } return null; }

// A canvas draws with it too, and both let go of it when it is deleted.
const ctx = document.createElement('canvas').getContext('2d');
function measured() { ctx.font = '40px FromBytes, monospace'; return ctx.measureText('iiiiWWWW').width; }
assert(Math.abs(measured() - late) < 0.5, 'a canvas measures with the face: ' + measured() + ' vs ' + late);
assert(document.fonts.delete(face) === true && !document.fonts.has(face), 'delete() takes it out');
assert(document.fonts.delete(face) === false, 'once');
assert(Math.abs(span.getBoundingClientRect().width - mono) < 0.01, 'the text is as it was before the face: ' + span.getBoundingClientRect().width);
assert(Math.abs(measured() - mono) < 0.5, 'and the canvas: ' + measured() + ' vs ' + mono);
document.fonts.add(face);
assert(Math.abs(span.getBoundingClientRect().width - late) < 0.01, 'and it can be added again');
assert(document.fonts.delete([...document.fonts].find((f) => f.family === 'LateRule')) === false, "a rule's face is not deleted");
assert(thrown(() => new FontFace('X', 'nonsense'))?.name === 'SyntaxError', 'a source that is neither bytes nor url()');
assert(thrown(() => document.fonts.check('nonsense'))?.name === 'SyntaxError', 'a font that is not one');

const results = {};
const junk = new FontFace('Junk', new Uint8Array(64));
assert(junk.status === 'error', 'bytes that are no font');
junk.loaded.catch((e) => { results.junk = e.name; });
const byUrl = new FontFace('ByUrl', `url("${file.replace(/\\/g, '/')}") format("truetype")`);
assert(byUrl.status === 'unloaded', 'a url() waits for load()');
document.fonts.add(byUrl);
document.fonts.load('16px ByUrl').then((l) => { results.byUrl = l.length === 1 && l[0] === byUrl; }, (e) => { results.byUrl = String(e); });
new FontFace('Gone', 'url("no/such/file.ttf")').load().catch((e) => { results.gone = e.name; });
let ready = false;
document.fonts.ready.then((s) => { ready = s === document.fonts; });
assert(waitUntil(() => ready && results.junk && results.byUrl && results.gone), 'all settled: ' + JSON.stringify(results));
assert(results.junk === 'SyntaxError' && results.byUrl === true && results.gone === 'NetworkError', JSON.stringify(results));
assert(Math.abs(width('ByUrl') - late) < 0.01, 'and ByUrl is drawn');
console.log('font loading: ok');
