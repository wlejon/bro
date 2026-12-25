// The date and time controls' picker (date_picker_overlay.cpp), and the file input's folders.
document.body.innerHTML = '<input id=d type=date value=2026-12-24 max=2027-01-31><input id=m type=month value=2026-12>' +
    '<input id=w type=week value=2026-W52><input id=t type=time value=13:05><input id=l type=datetime-local value=2026-12-24T13:05>';
flush();
const by = (id) => document.getElementById(id);
const heard = [];
for (const type of ['input', 'change']) document.body.addEventListener(type, (e) => heard.push(type + ':' + e.target.value));
const press = (...keys) => { for (const k of keys) { keyDown(k); keyUp(k); } flush(); };
const pick = (id, ...keys) => { heard.length = 0; by(id).focus(); by(id).showPicker(); flush(); press(...keys); return by(id).value; };

let v = pick('d', 'ArrowRight', 'ArrowDown', 'Enter');
assert(v === '2027-01-01', 'a day and a week on: ' + v);
assert(heard.join() === 'input:2027-01-01,change:2027-01-01', heard.join());
v = pick('d', 'PageDown', 'Enter', 'Escape');
assert(v === '2027-01-01' && heard.length === 0, 'past max is not picked: ' + v);
v = pick('m', 'ArrowRight', 'Enter'); assert(v === '2027-01', 'month: ' + v);
v = pick('w', 'ArrowDown', 'Enter'); assert(v === '2026-W53', 'week: ' + v);
v = pick('t', 'ArrowDown', 'ArrowRight', 'ArrowUp', 'Enter'); assert(v === '14:04', 'time: ' + v);
v = pick('l', 'ArrowLeft', 'Enter'); assert(v === '2026-12-23T13:05', 'local: ' + v);

by('d').disabled = true;
let name = ''; try { by('d').showPicker(); } catch (e) { name = e.name; }
assert(name === 'InvalidStateError', 'a disabled one has no picker: ' + name);

const f = document.createElement('input'); f.type = 'file';
assert(f.webkitdirectory === false, 'files at first');
f.webkitdirectory = true; assert(f.hasAttribute('webkitdirectory'), 'webkitdirectory reflects');
setPickedFiles([bro.app.dir + '/module_child']); f.showPicker();
assert([...f.files].map((x) => x.webkitRelativePath).join() === 'module_child/entry.js,module_child/index.html,module_child/lib.js',
    'a folder: ' + JSON.stringify([...f.files].map((x) => [x instanceof File, typeof x.webkitRelativePath, x.webkitRelativePath, x.name, x.path])));
document.body.innerHTML = '<label for=q>Q</label><label>R<input id=q></label>';
assert(by('q').labels.length === 2 && document.createElement('button').labels.length === 0, 'labels');
const i = document.createElement('input'); i.inputMode = 'numeric'; i.enterKeyHint = 'go';
assert(i.getAttribute('inputmode') === 'numeric' && i.getAttribute('enterkeyhint') === 'go', 'hints reflect');
i.setAttribute('inputmode', 'nonsense'); assert(i.inputMode === '', 'known ones only');
console.log('date controls ok');
