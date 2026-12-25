// The File System web APIs (docs/file-system-api.js): the private folder,
// writes that land on close, names that cannot leave their folder, pickers,
// drops, clones, IndexedDB and a worker's synchronous handle.
const fs = require('fs');
const path = require('path');
const os = require('os');

const until = (pred, ms = 15000) => {
    const end = Date.now() + ms;
    while (!pred() && Date.now() < end) { advanceTime(16); wallSleep(2); }
    return pred();
};
const settle = (promise, what) => {
    let out = null;
    promise.then((value) => { out = { value }; }, (error) => { out = { error }; });
    assert(until(() => out), what + ' settles');
    return out;
};
const get = (promise, what) => {
    const r = settle(promise, what);
    assert(!('error' in r), what + ': ' + (r.error && r.error.name + ' ' + r.error.message));
    return r.value;
};
const refused = (promise, name, what) => {
    const r = settle(promise, what);
    assert(r.error && r.error.name === name, what + ' is a ' + name + ', got ' +
           (r.error ? r.error.name + ' ' + r.error.message : 'success'));
};
const textOf = async (handle) => (await handle.getFile()).text();

// ---- the private folder
const root = get(navigator.storage.getDirectory(), 'getDirectory');
assert(root instanceof FileSystemDirectoryHandle && root instanceof FileSystemHandle, 'a directory handle');
assert(root.kind === 'directory' && root.name === '', 'the root has no name');
settle(root.removeEntry('fs-test', { recursive: true }), 'clearing an earlier run');
const dir = get(root.getDirectoryHandle('fs-test', { create: true }), 'make a folder');
refused(dir.getFileHandle('a.txt'), 'NotFoundError', 'a missing file');
const a = get(dir.getFileHandle('a.txt', { create: true }), 'make a file');
const sub = get(dir.getDirectoryHandle('sub', { create: true }), 'make a folder in it');
refused(dir.getDirectoryHandle('a.txt'), 'TypeMismatchError', 'a file as a folder');
assert(get(a.queryPermission({ mode: 'readwrite' }), 'queryPermission') === 'granted', 'private files need no grant');

for (const bad of ['', '.', '..', '../x', 'a/b', 'a\\b', 'nul\0', 'CON', 'com1.txt', 'x.', 'x ', 'a:b']) {
    refused(dir.getFileHandle(bad, { create: true }), 'TypeError', 'the name ' + JSON.stringify(bad));
}

// ---- writing: nothing shows until close, and an abort leaves the file alone
const w = get(a.createWritable(), 'createWritable');
assert(w instanceof FileSystemWritableFileStream && w instanceof WritableStream, 'a writable stream');
get(w.write('hello world'), 'write');
get(w.write({ type: 'write', position: 6, data: new Uint8Array([66, 82, 79]) }), 'write at');
get(w.truncate(9), 'truncate');
get(w.seek(0), 'seek');
get(w.write(new Blob(['J'])), 'write a Blob');
assert(get(textOf(a), 'read') === '', 'nothing is there before close');
refused(dir.removeEntry('a.txt'), 'NoModificationAllowedError', 'removing a file being written');
get(w.close(), 'close');
assert(get(textOf(a), 'read') === 'Jello BRO', 'all of it after');

const kept = get(a.createWritable({ keepExistingData: true }), 'keepExistingData');
get(kept.write('h'), 'write over the start');
get(kept.close(), 'close');
assert(get(textOf(a), 'read') === 'hello BRO', 'the rest was kept');

const dropped = get(a.createWritable(), 'createWritable');
get(dropped.write('gone'), 'write');
get(dropped.abort(), 'abort');
assert(get(textOf(a), 'read') === 'hello BRO', 'an abort changes nothing');
const broken = get(a.createWritable(), 'createWritable');
refused(broken.write({ type: 'nonsense' }), 'TypeError', 'a bad command');
assert(settle(broken.close(), 'close').error, 'a failed stream does not close');
assert(get(textOf(a), 'read') === 'hello BRO', 'nor write');

// ---- listing, resolving, removing
const listed = get((async () => {
    const found = [];
    for await (const [name, handle] of dir) found.push(name + ':' + handle.kind);
    for await (const name of dir.keys()) found.push(name);
    for await (const handle of dir.values()) found.push(handle.name);
    return found.join();
})(), 'iterate');
assert(listed === 'a.txt:file,sub:directory,a.txt,sub,a.txt,sub', 'the entries, no swap file left: ' + listed);
const deep = get(sub.getFileHandle('deep.bin', { create: true }), 'a deeper file');
assert(get(root.resolve(deep), 'resolve').join('/') === 'fs-test/sub/deep.bin', 'the way down');
assert(get(sub.resolve(a), 'resolve') === null, 'not below');
assert(get(a.isSameEntry(get(dir.getFileHandle('a.txt'), 'again')), 'same') === true, 'the same entry');
assert(get(a.isSameEntry(deep), 'same') === false, 'another entry');
refused(dir.removeEntry('sub'), 'InvalidModificationError', 'a folder with something in it');
get(dir.removeEntry('sub', { recursive: true }), 'recursive');
refused(dir.getDirectoryHandle('sub'), 'NotFoundError', 'the removed folder');

const use = get(navigator.storage.estimate(), 'estimate');
assert(use.usage >= 9 && use.quota > use.usage, JSON.stringify(use));
assert(get(navigator.storage.persist(), 'persist') === true, 'kept');

// ---- clones and IndexedDB
const clone = structuredClone({ list: [a] }).list[0];
assert(clone !== a && clone instanceof FileSystemFileHandle && get(clone.isSameEntry(a), 'same'), 'a clone names the same file');
const stored = get(new Promise((resolve, reject) => {
    const open = indexedDB.open('fs-test', 1);
    open.onupgradeneeded = () => { open.result.createObjectStore('handles'); };
    open.onerror = () => reject(open.error);
    open.onsuccess = () => {
        const store = open.result.transaction('handles', 'readwrite').objectStore('handles');
        store.put({ file: a, n: 1 }, 'k');
        const read = store.get('k');
        read.onsuccess = () => { open.result.close(); resolve(read.result); };
        read.onerror = () => reject(read.error);
    };
}), 'IndexedDB');
assert(stored.n === 1 && stored.file instanceof FileSystemFileHandle && get(textOf(stored.file), 'read') === 'hello BRO',
       'a stored handle reads its file');

// ---- pickers and drops
const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'bro_file_system_'));
const folder = path.join(scratch, 'picked');
fs.mkdirSync(folder, { recursive: true });
const real = path.join(folder, 'real.json');
fs.writeFileSync(real, '{"n":42}');

setPickedFiles([]);
refused(showOpenFilePicker(), 'AbortError', 'a cancelled pick');
refused(showOpenFilePicker({ types: [{ accept: { 'text/plain': ['txt'] } }] }), 'TypeError', 'an extension without its dot');
setPickedFiles([real]);
const [picked] = get(showOpenFilePicker({ types: [{ description: 'Data', accept: { 'application/json': '.json' } }] }), 'pick');
const file = get(picked.getFile(), 'getFile');
assert(file.name === 'real.json' && file.type === 'application/json' && file.path && get(file.text(), 'text') === '{"n":42}',
       'the picked file');
assert(Math.abs(file.lastModified - Date.now()) < 3600e3, 'its time is now: ' + file.lastModified);
const over = get(picked.createWritable(), 'createWritable');
get(over.write('new'), 'write');
get(over.close(), 'close');
assert(fs.readFileSync(real, 'utf8') === 'new' && fs.readdirSync(folder).join() === 'real.json', 'written in place');

setPickedFiles([folder]);
const pickedFolder = get(showDirectoryPicker({ mode: 'readwrite' }), 'pick a folder');
assert(get(pickedFolder.resolve(picked), 'resolve').join() === 'real.json', 'the picked file is in the picked folder');
setPickedFiles([path.join(folder, 'saved.txt')]);
const saved = get(showSaveFilePicker({ suggestedName: 'saved.txt' }), 'save');
assert(saved.name === 'saved.txt' && fs.readFileSync(path.join(folder, 'saved.txt'), 'utf8') === '', 'made empty');

const elsewhere = path.join(scratch, 'elsewhere');
fs.mkdirSync(elsewhere, { recursive: true });
let linked = false;
try { fs.symlinkSync(elsewhere, path.join(folder, 'link'), 'junction'); linked = true; } catch (e) { /* no links here */ }
if (linked) {
    assert(settle(pickedFolder.getDirectoryHandle('link'), 'a link').error, 'a link is not followed');
    const names = get((async () => { const n = []; for await (const k of pickedFolder.keys()) n.push(k); return n.join(); })(), 'list');
    assert(names === 'real.json,saved.txt', 'nor listed: ' + names);
    fs.unlinkSync(path.join(folder, 'link'));
}

document.getElementById('root').innerHTML =
    '<div id="dropzone" style="position:absolute;left:0;top:0;width:300px;height:200px"></div>';
flush();
let asked = null;
document.getElementById('dropzone').addEventListener('drop', (e) => {
    e.preventDefault();
    asked = [...e.dataTransfer.items].map((item) => item.getAsFileSystemHandle());
});
dropFiles(100, 100, [real, folder]);
assert(until(() => asked), 'the drop arrived');
const kinds = get(Promise.all(asked), 'dropped handles').map((h) => h.kind + ' ' + h.name);
assert(kinds.join() === 'file real.json,directory picked', kinds.join());

// ---- a worker: a handle posted to it, and the synchronous one
const src = `onmessage = async (e) => {
  try {
    const file = e.data.file;
    const root = await navigator.storage.getDirectory();
    const sync = await file.createSyncAccessHandle();
    const locked = await file.createSyncAccessHandle().then(() => '', (x) => x.name);
    const start = new Uint8Array(5);
    const got = sync.read(start, { at: 0 });
    sync.write(new TextEncoder().encode('!!'), { at: sync.getSize() });
    sync.truncate(10);
    sync.flush();
    const size = sync.getSize();
    sync.close();
    let after = '';
    try { sync.getSize(); } catch (x) { after = x.name; }
    postMessage({ same: (await root.resolve(file)).join('/'), locked, got, text: new TextDecoder().decode(start), size, after, file });
  } catch (x) { postMessage({ error: String(x) }); }
};`;
const worker = new Worker(URL.createObjectURL(new Blob([src], { type: 'text/javascript' })));
let answer = null;
worker.onmessage = (e) => { answer = e.data; };
worker.onerror = (e) => { answer = { error: e.message }; };
worker.postMessage({ file: a });
assert(until(() => answer) && !answer.error, 'the worker answers: ' + JSON.stringify(answer));
assert(answer.same === 'fs-test/a.txt' && answer.locked === 'NoModificationAllowedError' && answer.got === 5 &&
       answer.text === 'hello' && answer.size === 10 && answer.after === 'InvalidStateError', JSON.stringify(answer));
assert(get(textOf(answer.file), 'read') === 'hello BRO!', 'what the worker wrote');
assert(!('createSyncAccessHandle' in a), 'synchronous files are for workers');
worker.terminate();

get(root.removeEntry('fs-test', { recursive: true }), 'clean up');
get(new Promise((resolve, reject) => {
    const gone = indexedDB.deleteDatabase('fs-test');
    gone.onsuccess = resolve;
    gone.onerror = gone.onblocked = () => reject(gone.error || new Error('blocked'));
}), 'its database');
fs.rmSync(scratch, { recursive: true, force: true });
fs.rmSync(elsewhere, { recursive: true, force: true });
document.getElementById('root').innerHTML = '';
console.log('file system ok');
