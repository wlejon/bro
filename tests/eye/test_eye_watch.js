// bro.eye.watch: faults made on a known frame by a known line, and found there.

const car = { x: 0, speed: 1, gear: 1, heat: 1, ghost: 5 };
const body = { pos: { x: 0, y: 0, z: 0 }, spin: 0, shake: 0, drift: 1e-3, still: 7, name: 'idle' };
let frame = -1;

function shiftUp() { car.gear = 2; }
function badWarp() { car.x += 40; }
function drive() {
    car.x += car.speed * 0.1 + Math.sin(frame * 0.2) * 0.01;
    if (frame === 50) shiftUp();
    if (frame === 51) badWarp();
    if (frame === 80) car.heat = Math.sqrt(-car.heat);
}
function move() {
    body.pos.x = Math.sin(frame * 0.05);
    body.pos.y = frame < 60 ? frame * 0.1 : 6;
    body.spin = (frame * 0.2) % (Math.PI * 2);
    body.shake = Math.sin(frame * 0.03) + (frame >= 30 && frame < 60 ? (frame & 1 ? 0.2 : -0.2) : 0);
    body.drift *= frame > 70 ? 1.5 : 1;
    if (frame === 90) body.name = 'run';
}
function tick() {
    frame++;
    drive();
    move();
    requestAnimationFrame(tick);
}
requestAnimationFrame(tick);

const w = bro.eye.watch({
    x: [car, 'x'], gear: [car, 'gear'], heat: [car, 'heat'], pos: () => body.pos,
    spin: () => body.spin, shake: () => body.shake, drift: () => body.drift, still: () => body.still, name: () => body.name,
});
for (let i = 0; i < 130; i++) advanceTime(16);
const r = w.stop();

const of = (channel, kind) => r.findings.find((f) => f.channel === channel && f.kind === kind);
const all = JSON.stringify(r.findings.map((f) => [f.frame, f.channel, f.kind]));
const jump = of('x', 'jump');
assert(jump && jump.frame === 51 && /^badWarp \(.*test_eye_watch\.js:8:/.test(jump.by), 'the jump, its frame and its line: ' + JSON.stringify(jump) + all);
assert(jump.alongside.some((s) => s.startsWith('gear 1')), 'the gear changed the frame before: ' + jump.alongside);
const heat = of('heat', 'not-finite');
assert(heat && heat.frame === 80 && heat.from === 1 && /^drive /.test(heat.by), JSON.stringify(heat));
assert(of('pos.y', 'stops') && of('pos.y', 'stops').frame === 60, all);
assert(of('spin', 'wraps'), all);
const shake = of('shake', 'chatter');
assert(shake && Math.abs(shake.frame - 30) <= 1 && Math.abs(shake.frames[1] - 60) <= 1, JSON.stringify(shake));
const drift = of('drift', 'runaway');
assert(drift && Math.abs(drift.frame - 70) <= 1, JSON.stringify(drift));
assert(r.findings.length === 6, 'and nothing else: ' + all);
for (let i = 1; i < r.findings.length; i++) assert(r.findings[i].frame >= r.findings[i - 1].frame, 'in order');

const channel = (name) => r.channels.find((c) => c.name === name);
assert(channel('still').changes === 0, 'one that stays');
assert(channel('name').steps.length === 1 && channel('name').steps[0].frame === 90 && channel('name').steps[0].to === 'run', JSON.stringify(channel('name')));
assert(/^shiftUp /.test(channel('gear').steps[0].by), JSON.stringify(channel('gear')));
assert(channel('x').writers[0].at.startsWith('drive') && channel('x').writers[0].count >= 129, JSON.stringify(channel('x').writers));
console.log(r.text);

// The properties are as they were.
const d = Object.getOwnPropertyDescriptor(car, 'x');
assert('value' in d && d.writable && Object.keys(car).join() === 'x,speed,gear,heat,ghost', JSON.stringify(Object.keys(car)));
// One the class reads and writes through its prototype.
class Dial { #v = 1; get v() { return this.#v; } set v(x) { this.#v = Math.min(3, x); } }
const dial = new Dial();
const w2 = bro.eye.watch({ v: [dial, 'v'] });
advanceTime(16); dial.v = 9; advanceTime(16);
const r2 = w2.stop();
assert(r2.channels[0].last === 3 && dial.v === 3 && !Object.hasOwn(dial, 'v'), JSON.stringify(r2.channels));
let said = '';
try { bro.eye.watch({ x: car.x }); } catch (e) { said = e.message; }
assert(/a value and not where to read one/.test(said), said);
