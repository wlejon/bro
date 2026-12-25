// fs.rename from one drive to another is refused with EXDEV, for a folder as for a file, and
// leaves both ends as they were; within a drive it takes the place of a file.
const fs = require('fs'), os = require('os'), path = require('path');

const here = fs.mkdtempSync(path.join(os.tmpdir(), 'bro_rename_'));
fs.mkdirSync(path.join(here, 'folder'));
fs.writeFileSync(path.join(here, 'folder', 'a.txt'), 'a');
fs.writeFileSync(path.join(here, 'b.txt'), 'b');
fs.writeFileSync(path.join(here, 'c.txt'), 'c');

fs.renameSync(path.join(here, 'b.txt'), path.join(here, 'c.txt'));
assert(fs.readFileSync(path.join(here, 'c.txt'), 'utf8') === 'b' && !fs.existsSync(path.join(here, 'b.txt')), 'over a file');
fs.renameSync(path.join(here, 'folder'), path.join(here, 'moved'));
assert(fs.readFileSync(path.join(here, 'moved', 'a.txt'), 'utf8') === 'a', 'a folder');

// Another drive, where this machine has one that can be written to.
const drive = (p) => (process.platform === 'win32' ? path.parse(path.resolve(p)).root.toLowerCase() : fs.statSync(p).dev);
const other = [process.cwd(), '/dev/shm'].find((p) => fs.existsSync(p) && drive(p) !== drive(here));
if (!other) console.log('no second drive here: only within one');
else {
    const there = fs.mkdtempSync(path.join(other, 'bro_rename_'));
    const code = (fn) => { try { fn(); return 'moved'; } catch (e) { return e.code; } };
    let later = null;
    for (const name of ['moved', 'c.txt']) {
        const from = path.join(here, name), to = path.join(there, name);
        assert(code(() => fs.renameSync(from, to)) === 'EXDEV', name + ' at once: ' + code(() => fs.renameSync(from, to)));
        later = null;
        fs.promises.rename(from, to).then(() => { later = 'moved'; }, (e) => { later = e.code; });
        assert(waitUntil(() => later), 'an answer');
        assert(later === 'EXDEV', name + ' by a promise: ' + later);
        assert(fs.existsSync(from) && !fs.existsSync(to), name + ' stays');
    }
    fs.rmSync(there, { recursive: true, force: true });
}
fs.rmSync(here, { recursive: true, force: true });
