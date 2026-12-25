// bro.zip: archives written and read back, refused when unsafe or damaged.
const fs = require('fs');
const os = require('os');
const path = require('path');

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'bro_zip_test_'));
const throws = (fn, what) => {
    let message = null;
    try { fn(); } catch (e) { message = String(e.message); }
    assert(message !== null, what + ' must throw');
    return message;
};
const same = (a, b) => a.length === b.length && a.every((v, i) => v === b[i]);

const data = new Uint8Array(300000);
for (let i = 0; i < data.length; i++) data[i] = (i * i) >> 7;
const when = new Date(Date.UTC(2024, 4, 6, 7, 8, 10));

for (const format of ['zip', 'tar', 'tar.gz']) {
    const w = bro.zip.create({ format });
    w.add('a.txt', 'hello', { date: when }).add('dir/\u00fcn\u00ef.bin', data).folder('empty/');
    w.begin('pieces.bin').write(data.subarray(0, 1000)).write(data.subarray(1000)).end();
    const z = bro.zip.open(w.finish());
    assert(z.names().join() === 'a.txt,dir/\u00fcn\u00ef.bin,empty/,pieces.bin', format + ' names: ' + z.names());
    assert(z.text('a.txt') === 'hello', format + ' text');
    assert(same(z.read('dir/\u00fcn\u00ef.bin'), data), format + ' bytes');
    assert(z.entry('empty/').directory, format + ' folder');
    assert(Math.abs(z.entry('a.txt').date - when) < 2000, format + ' date: ' + z.entry('a.txt').date);
    const r = z.reader('pieces.bin'), got = [];
    for (let p = r.read(7000); p; p = r.read(7000)) got.push(...p);
    assert(same(got, data), format + ' in pieces');
}

// To a file, extracted, and a folder packed again.
const file = path.join(dir, 'a.zip'), out = path.join(dir, 'out');
const size = bro.zip.create(file).add('x/y.txt', 'one').add('z.bin', data, { store: true }).finish({ comment: 'note' });
assert(size === fs.statSync(file).size, 'finish answers the size of the file');
const z = bro.zip.open(file);
assert(z.comment === 'note' && z.entry('z.bin').method === 'stored', 'comment and method');
const done = z.extract(out);
assert(done.files === 2 && fs.readFileSync(path.join(out, 'x', 'y.txt'), 'utf8') === 'one', 'extracted');
throws(() => z.extract(out), 'extracting over files');
z.extract(out, { overwrite: true, filter: ['x/y.txt'] });
z.close();
const again = bro.zip.create();
assert(again.addFolder(out, { prefix: 'p' }) === 2, 'addFolder counts files');
assert(bro.zip.open(again.finish()).has('p/x/y.txt'), 'addFolder names');

// Names that leave the folder. The writer may refuse them; then rename in place.
const evil = bro.zip.pack({ 'aa/evil.txt': 'x' });
for (let i = 0; i + 3 < evil.length; i++) if (evil[i] === 97 && evil[i + 1] === 97 && evil[i + 2] === 47) evil[i] = evil[i + 1] = 46;
throws(() => bro.zip.open(evil).extract(path.join(dir, 'evil')), 'a name with ..');
assert(!fs.existsSync(path.join(dir, 'evil.txt')), 'nothing written outside');

// Damage, and more than was allowed.
const bad = bro.zip.create().add('d', data, { store: true }).finish();
bad[1000] ^= 1;
throws(() => bro.zip.open(bad).read('d'), 'a wrong checksum');
throws(() => bro.zip.open(new Uint8Array(100)), 'what is no archive');
const bomb = bro.zip.pack({ zeros: new Uint8Array(5000000) });
throws(() => bro.zip.open(bomb, { maxEntryBytes: 1000000 }).read('zeros'), 'an entry over the limit');

assert(same(bro.zip.gunzip(bro.zip.gzip(data)), data), 'gzip');
throws(() => bro.zip.gunzip(bro.zip.gzip(data), { maxBytes: 100 }), 'gunzip over its limit');
fs.rmSync(dir, { recursive: true, force: true });
console.log('bro.zip ok');
