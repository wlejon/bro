// A module an earlier script loaded, imported by a later one: exports its module
// can still change are live, and those it cannot are what they are.
const fs = require('fs');
const os = require('os');
const path = require('path');
const cp = require('child_process');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary');
const root = fs.mkdtempSync(path.join(os.tmpdir(), 'bro_shared_mod_'));

try {
    const appDir = path.join(root, 'app');
    fs.mkdirSync(appDir);
    const write = (name, text) => fs.writeFileSync(path.join(appDir, name), text);
    write('base.js', `
export const RATE = 48000, table = { n: 1 };
export let count = 0, never = 'set once', later;
export function step(by = 1) { count += by; table.n++; return count; }
export function swapped() { return 'first'; }
export function swap() { swapped = () => 'second'; }
export class Box { who() { return this; } }
export let Kind = class { a = 1; };
export function rekind() { Kind = class { a = 2; }; later = 'now'; }
export var old = 'var';
export function setOld() { old = 'changed'; }
export function self() { return this; }
export default function named() { return RATE; }
let hidden = 1; export { hidden as shown };
export function show(v) { [hidden] = [v]; }
{ let RATE = 3; RATE = 4; }
`);
    write('use.js', `
import named, { RATE, table, count, never, later, step, swapped, swap, Box, Kind, rekind, old, setOld, self, shown, show } from './base.js';
import * as ns from './base.js';
export class Sub extends Box {}
export const all = () => [RATE, table.n, count, never, later, swapped(), new Kind().a, old, self() === undefined, shown, named(), ns.count, new Sub().who() instanceof Box].join();
export const act = () => { step(); step(2); swap(); rekind(); setOld(); show(7); };
export const rate = (n) => { let s = 0; for (let i = 0; i < n; i++) s += i / RATE + count; return s; };
`);
    write('main.js', 'import { step } from "./base.js"; step(10); window.__step = step;');
    write('index.html', '<!doctype html><script type="module" src="main.js"></script>');
    const probe = path.join(root, 'probe.js');
    fs.writeFileSync(probe, `
const use = await import('/app/use.js');
const is = (got, want) => assert(got === want, 'got ' + got + ', not ' + want);
is(use.all(), '48000,2,10,set once,,first,1,var,true,1,48000,10,true');
for (let i = 0; i < 300; i++) use.rate(100);
is(use.rate(2), 1 / 48000 + 20);
use.act();
is(use.all(), '48000,4,13,set once,now,second,2,changed,true,7,48000,13,true');
is(use.rate(2), 1 / 48000 + 26);
window.__step(1);
is(use.rate(1), 14);
console.log('SHARED_EXPORTS_OK');
`);
    const r = cp.spawnSync(headless, [appDir, probe], { encoding: 'utf-8', timeout: 60000 });
    const out = (r.stdout || '') + (r.stderr || '');
    assert(r.status === 0 && out.includes('SHARED_EXPORTS_OK'), 'the inner run passed:\n' + out.slice(-1500));
    console.log('test_module_shared_exports OK');
} finally {
    fs.rmSync(root, { recursive: true, force: true });
}
