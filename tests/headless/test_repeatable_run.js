// bro-headless --seed and --date: the same run again.
const fs = require('fs');
const cp = require('child_process');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary');
const app = bro.app.dir;
const dir = fs.mkdtempSync(require('path').join(require('os').tmpdir(), 'bro_repeat_'));

// Runs `script`; what it logs as `say ...` is its answer.
let made = 0;
function run(args, script, more) {
    const file = require('path').join(dir, 's' + made++ + '.js');
    fs.writeFileSync(file, script);
    const env = Object.assign({}, process.env, more || {});
    const r = cp.spawnSync(headless, ['--no-gpu', ...args, app, file], { encoding: 'utf-8', timeout: 60000, env });
    const all = (r.stdout || '') + (r.stderr || '');
    return { status: r.status, out: (/say (\S+)/.exec(all) || [])[1] || '', all };
}

const numbers = `const u = URL.createObjectURL(new Blob(['postMessage(Math.random())'])); let got = 0;
new Worker(u).onmessage = (e) => { got = e.data; }; waitUntil(() => got, 20000); console.log('say ' + [Math.random(), Math.random(), got].join());`;
const a = run(['--seed', '41'], numbers), b = run([], numbers, { BRO_SEED: '41' }), c = run(['--seed', '42'], numbers);
assert(a.out.split(',').length === 3 && a.out === b.out, 'the same seed, the same numbers, a worker\'s too: ' + a.out + ' / ' + b.out);
assert(new Set([...a.out.split(','), ...c.out.split(',')]).size === 6, 'another seed, others: ' + a.out + ' / ' + c.out);

// One that fails says how to have it again, and that is so.
const fails = run([], 'console.log("say " + Math.random()); throw new Error("no")');
const seed = /--seed (\d+) gives/.exec(fails.all.slice(fails.all.indexOf("This run's random seed")));
assert(fails.status !== 0 && seed, 'a failed run names its seed: ' + fails.all.slice(-400));
assert(fails.out && fails.out === run(['--seed', seed[1]], 'console.log("say " + Math.random())').out, 'and it is the run\'s');

const year = run(['--date', '2026-12-31T23:59:59.500'], `const y = new Date().getFullYear(); for (let i = 0; i < 60; i++) advanceTime(16);
console.log('say ' + [y, new Date().getFullYear(), new Intl.DateTimeFormat('en-US', { year: 'numeric' }).format()].join());`);
assert(year.out === '2026,2027,2027', 'over the new year: ' + year.out);
assert(run(['--date', '2026-02-30'], '1').status !== 0, 'no such day');
fs.rmSync(dir, { recursive: true, force: true });
