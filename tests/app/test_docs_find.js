// bro-headless --find: which call does a thing, and where it is documented.

const cp = require('child_process');
const fs = require('fs');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
function find(...words) {
    const r = cp.spawnSync(headless, ['--find', ...words], { encoding: 'utf-8', timeout: 60000 });
    return { code: r.status, err: r.stderr, lines: r.stdout.trim().split(/\r?\n/) };
}

const ear = find('where', 'does', 'a', 'stereo', 'sound', 'come', 'from');
const at = ear.lines.findIndex((l) => l.startsWith('bro.ear.spatial('));
assert(ear.code === 0 && at >= 0 && at <= 3, 'a question finds the call: ' + ear.lines.slice(0, 6).join(' | '));
assert(/between the ears/.test(ear.lines[at + 1]), 'with what it does: ' + ear.lines[at + 1]);
const where = /^ {4}(docs\/ear-api\.js):(\d+)$/.exec(ear.lines[at + 2]);
assert(where, 'and its place: ' + ear.lines[at + 2]);

assert(find('spatial sound').lines.includes('bro.ear.spatial(clip, opts?)'), 'the words may come as one');
assert(find('take a screenshot').lines.slice(0, 6).some((l) => l.startsWith('screenshot(path')), 'a guide\'s table of calls is read too');
assert(find('transcribe a recording to text').lines.some((l) => /docs\/stt-api\.js/.test(l)), 'and in any file');

const none = find('xyzzyplugh');
assert(none.code === 1 && /nothing in docs/.test(none.err), 'what is nowhere is said to be: ' + none.err);
console.log('PASS');
