// What setPose moves is awake after it, and so is what lay on it: nothing hangs in the air asleep.
const w = bro.dynamics.createWorld();
w.addBox({ position: [0, -1, 0], half: [50, 1, 50], mass: 0 });
const box = (x, y) => w.addBox({ position: [x, y, 0], half: [0.5, 0.5, 0.5], mass: 10 });
const asleep = () => w.counts.awake === 0;
const rest = (what) => { for (let i = 0; i < 1200 && !asleep(); i++) w.step(1 / 60, 4); assert(asleep(), what + ': all at rest'); };
const run = (n) => { for (let i = 0; i < n; i++) w.step(1 / 60, 4); };
const y = (b) => w.pose(b)[1];
const move = (b, dx, dy) => { const p = w.pose(b); p[0] += dx; p[1] += dy; w.setPose(b, p); };

const a = box(0, 0.5);
rest('one');
move(a, 0, 0);
assert(asleep(), 'put where it is, it sleeps on');
move(a, 0, 2);
run(90);
assert(Math.abs(y(a) - 0.5) < 0.02, 'lifted asleep, it falls: ' + y(a));

const low = box(10, 0.5), top = box(10, 1.5);
rest('a stack');
move(low, 5, 0);
run(90);
assert(Math.abs(y(top) - 0.5) < 0.02, 'what stood on it falls: ' + y(top));

const shelf = w.addBox({ position: [20, 2, 0], half: [2, 0.1, 2], mass: 0 }), jar = box(20, 2.6);
rest('on a shelf');
move(shelf, 0, 5);
run(120);
assert(Math.abs(y(jar) - 0.5) < 0.02, 'the shelf gone, it falls: ' + y(jar));
