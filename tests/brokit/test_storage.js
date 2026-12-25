// Test localStorage / sessionStorage.

assert(typeof localStorage === 'object', 'localStorage exists');

// Clear first
localStorage.clear();
assert(localStorage.length === 0, 'cleared length 0: ' + localStorage.length);

localStorage.setItem('a', '1');
localStorage.setItem('b', 'two');
assert(localStorage.length === 2, 'length 2 after sets: ' + localStorage.length);
assert(localStorage.getItem('a') === '1', 'get a');
assert(localStorage.getItem('b') === 'two', 'get b');
assert(localStorage.getItem('missing') === null, 'missing is null');

// Coercion: non-strings should be stringified
localStorage.setItem('num', 42);
assert(localStorage.getItem('num') === '42', 'num coerced to string: ' + localStorage.getItem('num'));
localStorage.setItem('obj', { hello: 'world' });
assert(localStorage.getItem('obj') === '[object Object]', 'object coerced to string: ' + localStorage.getItem('obj'));
localStorage.propObj = { a: 1 };
assert(localStorage.propObj === '[object Object]', 'propObj coerced: ' + localStorage.propObj);
localStorage.removeItem('obj');
localStorage.removeItem('propObj');

// key(index)
const keys = new Set();
for (let i = 0; i < localStorage.length; i++) keys.add(localStorage.key(i));
assert(keys.has('a') && keys.has('b'), 'keys iterable');

// removeItem
localStorage.removeItem('a');
assert(localStorage.getItem('a') === null, 'removed a');
assert(localStorage.length === 2, 'length after remove: ' + localStorage.length); // b + num

// clear
localStorage.clear();
assert(localStorage.length === 0, 'cleared again');

// sessionStorage
assert(typeof sessionStorage === 'object', 'sessionStorage exists');
sessionStorage.clear();
sessionStorage.setItem('x', 'y');
assert(sessionStorage.getItem('x') === 'y', 'session get');
assert(sessionStorage.length === 1, 'session length');
sessionStorage.clear();

// Independence
localStorage.setItem('shared', 'L');
sessionStorage.setItem('shared', 'S');
assert(localStorage.getItem('shared') === 'L', 'local vs session L');
assert(sessionStorage.getItem('shared') === 'S', 'local vs session S');
localStorage.clear();
sessionStorage.clear();

// ── The file is real JSON ──────────────────────────────────────────────────
//
// localStorage persists to <appDir>/.storage.json. It used to be written by a
// hand escaper that knew four escapes, so a value carrying anything else came
// back changed. Every value below round-trips through the file AND the file
// itself parses with JSON.parse, which is the contract.

const fs = require('fs');
const path = require('path');
const storePath = path.join(bro.appDir, '.storage.json');

const awkward = {
  quotes: 'she said "hi" \\ back',
  lines: 'a\nb\r\nc\td',
  ctrl: 'bell form\f back\b nul-adjacent',
  unicode: 'héllo — ✓ 日本 😀',
  json: JSON.stringify({ nested: { arr: [1, 'two', null], s: 'q"uote' } }),
  slash: 'a/b\\/c',
  'key "with" quotes\n': 'k'
};
for (const [k, v] of Object.entries(awkward)) localStorage.setItem(k, v);
for (const [k, v] of Object.entries(awkward)) {
  assert(localStorage.getItem(k) === v, 'in-memory round trip: ' + k);
}

flush();

assert(fs.existsSync(storePath), '.storage.json exists at ' + storePath);
assert(!fs.existsSync(storePath + '.tmp'), 'the atomic write leaves no .tmp behind');
const onDisk = JSON.parse(fs.readFileSync(storePath, 'utf-8'));
for (const [k, v] of Object.entries(awkward)) {
  assert(onDisk[k] === v, 'the file is JSON.parse-able and holds the value for: ' + k +
         ' (got ' + JSON.stringify(onDisk[k]) + ')');
}
assert(Object.keys(onDisk).length === Object.keys(awkward).length,
       'the file holds exactly the stored keys: ' + Object.keys(onDisk).length);

localStorage.clear();
flush();
assert(JSON.stringify(JSON.parse(fs.readFileSync(storePath, 'utf-8'))) === '{}',
       'clear() writes an empty object');

// ── StorageEvent dispatch ───────────────────────────────────────────────────
//
// A change is told to the OTHER documents of the storage. Two frames of one
// folder share theirs; this page, in another folder, has its own.
const frames = [0, 1].map(() => {
  const el = document.createElement('iframe');
  el.setAttribute('src', 'iframe_child');
  document.body.appendChild(el);
  return el;
});
assert(waitUntil(() => frames.every((f) => f.contentWindow && f.contentWindow.localStorage)), 'the frames load');
const [writer, reader] = frames.map((f) => f.contentWindow);
writer.localStorage.clear();
flush();

const heard = { page: [], writer: [], reader: [] };
window.addEventListener('storage', (e) => heard.page.push(e));
writer.addEventListener('storage', (e) => heard.writer.push(e));
reader.addEventListener('storage', (e) => heard.reader.push(e));

writer.localStorage.setItem('testKey', 'val1');
assert(heard.reader.length === 0, 'the event is a task of its own');
writer.localStorage.setItem('testKey', 'val1');  // no change
writer.localStorage.setItem('testKey', 'val2');
writer.localStorage.removeItem('testKey');
writer.localStorage.removeItem('testKey');       // no change
writer.localStorage.toClear = 'val';
writer.localStorage.clear();
writer.localStorage.clear();                     // no change
writer.sessionStorage.setItem('s', '1');
assert(waitUntil(() => heard.reader.length >= 6), 'the reader hears: ' + heard.reader.length);
flush();
const told = heard.reader.map((e) => [e.key, e.oldValue, e.newValue].join('|'));
assert(told.join(' ') === 'testKey||val1 testKey|val1|val2 testKey|val2| toClear||val || s||1',
       'each change once, in order: ' + told.join(' '));
assert(heard.reader[0].oldValue === null && heard.reader[4].key === null && heard.reader[4].newValue === null,
       'null where there is no value');
assert(heard.reader[0].storageArea === reader.localStorage && heard.reader[5].storageArea === reader.sessionStorage,
       "storageArea is the hearer's own");
assert(heard.reader[0].isTrusted === true && heard.reader[0].type === 'storage', 'trusted');
assert(heard.reader[0].url === writer.location.href, 'url is the writer\'s: ' + heard.reader[0].url);
assert(heard.writer.length === 0, 'the document that wrote hears nothing');
localStorage.setItem('elsewhere', '1');
localStorage.clear();
flush();
assert(heard.page.length === 0 && heard.reader.length === 6, 'nor does one of another storage');
for (const f of frames) f.remove();

