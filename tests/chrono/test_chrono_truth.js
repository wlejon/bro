// bro.chrono against ground truth: a two-footed body bouncing exactly as physics
// says (each stance a half-sine push, each flight a parabola at -1 g, feet still)
// must measure 0 g off free fall in the air, 0 cm slides and an average
// acceleration of 0; the same body with known faults (feet sliding 5 cm, a
// flight falling at 0.4 g) must measure them. Sampled through bro.chrono.recorder
// from a stand-in with a Creature's boneWorld / feet / bob / dipped.

const chrono = bro.chrono;
assert(chrono && typeof chrono.render === 'function', 'bro.chrono is there');

const g = 9.81, dt = 1 / 240, speed = 3, stand = 0.6;
const Ts = 0.2, Tf = 0.15, T = Ts + Tf;

function take(name, { slide = 0, gFlight = g } = {}) {
    // In flight the body leaves at vy = gFlight*Tf/2 and comes back at -vy; in
    // stance a push A sin(pi t/Ts) - g turns -vy into +vy.
    const v = gFlight * Tf / 2, A = (2 * v + g * Ts) * Math.PI / (2 * Ts);
    let y = stand - 0.03, vy = -v, t = 0;
    const at = (p) => { const m = new Float32Array(16); m[0] = m[5] = m[10] = m[15] = 1; m[12] = 0; m[13] = p[1]; m[14] = p[0]; return m; };
    const pose = {};
    const creature = {
        x: 0, z: 0, yaw: 0, bob: 0, dipped: 0,
        feet: [{ lifted: false }, { lifted: false }],
        boneWorld: (n) => (pose[n] ? at(pose[n]) : null),
    };
    const place = () => {
        const ph = t % T, x = speed * t, down = ph < Ts - 1e-9;
        const plant = speed * (Math.floor(t / T + 1e-9) * T + Ts / 2);
        const fx = down ? plant + slide * (ph / Ts - 0.5) : plant + speed * T * ((ph - Ts) / Tf);
        const fy = down ? 0 : 0.08 * Math.sin(Math.PI * (ph - Ts) / Tf);
        Object.assign(pose, { pelvis: [x - 0.25, y], chest: [x + 0.25, y], head: [x + 0.4, y + 0.15], fore: [fx + 0.25, fy], hind: [fx - 0.25, fy] });
        creature.feet[0].lifted = creature.feet[1].lifted = !down;
        creature.bob = y - stand;
    };
    y = stand; place(); y = stand - 0.03;   // stood at its standing height first
    const rec = chrono.recorder(creature, {
        name,
        chains: [['pelvis', 'chest', 'head']],
        legs: [{ name: 'LF', foot: 0, chain: ['chest', 'fore'] }, { name: 'LH', foot: 1, chain: ['pelvis', 'hind'], far: true }],
    });
    const n = Math.round(2 * T / dt);
    for (let k = 0; k <= n; k++) {
        t = k * dt; place(); rec.sample(t);
        for (let s = 0; s < 20; s++) {
            const p = (t + s * dt / 20) % T, a = p < Ts ? A * Math.sin(Math.PI * p / Ts) - g : -gFlight;
            vy += a * dt / 20; y += vy * dt / 20;
        }
    }
    return rec.run();
}

const good = take('X'), bad = take('Y', { slide: 0.05, gFlight: 0.4 * g });
const m = chrono.measure({ runs: [good, bad] });
const air = (r) => r.curves['in the air: how far from falling freely (-1 g)'];
const [X, Y] = m.runs;

assert(X.flights.length === 2 && Math.abs(X.flights[0][0] - Ts) < 2 * dt, `two flights, the first from ${Ts} s: ${JSON.stringify(X.flights)}`);
assert(air(X) && Math.abs(air(X).min) < 0.01 && Math.abs(air(X).max) < 0.01, `in the air it falls freely: ${JSON.stringify(air(X))}`);
// With hip and withers, the acceleration is the trunk's middle's ("body").
const acc = X.curves['body vertical acceleration'];
assert(acc && Math.abs(acc.mean) < 0.02, `the body's acceleration averages 0: ${Object.keys(X.curves).join(', ')}`);
assert(/feet come down in the order/.test(chrono.describe(m)), 'the text gives the order feet come down');
assert(X.feet.every((f) => f.stances.every((s) => s.slide < 0.05)), 'planted feet do not slide');
assert(Math.abs(air(Y).mean - 0.6) < 0.01, `a 0.4 g flight floats 0.6 g: ${air(Y).mean}`);
// (The window ends on the first sample of a third stance, which has not slid yet.)
const whole = (f) => f.stances.filter((s) => s.t1 - s.t0 > 0.1);
assert(Y.feet.every((f) => whole(f).length === 2 && whole(f).every((s) => s.slide > 4.5 && s.slide <= 5)), `5 cm slides measured: ${JSON.stringify(Y.feet[0].stances)}`);
assert(X.curves['withers height above standing'] && X.curves['body pitch, nose up'] && X.curves["rig: gait's rise and fall (bob)"], 'the recorder keeps its curves');
// From above, a straight run stays on its line and goes forward.
const tops = good.frames.map((f) => f.top);
assert(tops.every((p) => p.spine.length === 3 && p.feet.length === 2 && p.spine.every(([, l]) => Math.abs(l) < 1e-6)), `from above, a straight run stays on its line: ${JSON.stringify(tops[1])}`);
assert(tops[tops.length - 1].spine[0][0] - tops[0].spine[0][0] > 1, 'from above, it goes forward');
// From behind, a run that neither leans nor sways stays upright over its root.
assert(good.frames.every((f) => f.back && f.back.spine.every(([c]) => Math.abs(c) < 1e-6)), `from behind, it stays upright: ${JSON.stringify(good.frames[1].back)}`);

const out = chrono.render({ title: 'ground truth', runs: [good, bad] });
assert(out.width === 1600 && out.height > 1000 && out.data.length === 4 * out.width * out.height, 'an image');
assert(/X: 169 samples/.test(out.text) && /slides 4\.9 cm/.test(out.text), `its text says what it measured:\n${out.text}`);
// Ink where the side view is: the stick figures are drawn.
let ink = 0;
for (let i = 0; i < 4 * 1600 * 300; i += 4) if (out.data[i] < 128) ink++;
assert(ink > 2000, `the side view is drawn (${ink} dark pixels)`);

// The strobe: the body drawn, one take's rows under the other's; the same take
// twice draws twice the ink of it once.
const darkOf = (img) => { let n = 0; for (let i = 0; i < img.data.length; i += 4) if (img.data[i] < 128) n++; return n; };
const sb = chrono.strobe({ title: 'strobe', runs: [good, bad] });
assert(sb.width === 1600 && sb.height > 1000 && sb.data.length === 4 * sb.width * sb.height, `a strobe image (${sb.width}x${sb.height})`);
assert(darkOf(sb) > 20000, `the strobe draws bodies (${darkOf(sb)} dark pixels)`);
const once = darkOf(chrono.strobe({ runs: [good] })), twice = darkOf(chrono.strobe({ runs: [good, good] }));
assert(Math.abs(twice / once - 2) < 0.05, `the same take twice draws twice the ink (${once}, ${twice})`);
const all = chrono.strobe({ runs: [good] }, { whole: true });
assert(all.height > 500, 'a whole take is drawn');
let threw = false;
try { chrono.strobe({ runs: [] }); } catch (e) { threw = e instanceof TypeError; }
assert(threw, 'a strobe needs runs');

// see: small images for an agent's eye, within the patch budget; the trace
// draws the paths and the clock, the back form the back alone.
assert(good.spine.join() === 'pelvis,chest,head', `a run keeps its spine's bones: ${good.spine}`);
const tr = chrono.see({ runs: [good, bad] });
assert(tr.width === 1400 && tr.patches <= 4784 && tr.data.length === 4 * tr.width * tr.height, `a see trace within budget (${tr.width}x${tr.height}, ${tr.patches} patches)`);
assert(darkOf(tr) > 3000, `the trace draws its paths and clock (${darkOf(tr)} dark pixels)`);
const bk = chrono.see({ runs: [good] }, { form: 'back' });
assert(bk.patches <= 4784 && bk.height < tr.height, `a back close-up (${bk.width}x${bk.height})`);
const blank = Object.assign({}, good, { frames: [{ t: good.frames[0].t, segs: [] }].concat(good.frames.slice(1)) });
assert(chrono.see({ runs: [blank] }, { form: 'back' }).patches > 0, 'see skips a frame with no body in it');
const many = chrono.see({ runs: Array(12).fill(good) });
assert(many.patches <= 4784, `many takes shrink to fit the budget (${many.patches} patches)`);
threw = false;
try { chrono.see({ runs: [good] }, { form: 'poses' }); } catch (e) { threw = e instanceof RangeError; }
assert(threw, 'see names its forms');

threw = false;
try { chrono.recorder({}, {}); } catch (e) { threw = e instanceof TypeError; }
assert(threw, 'a recorder needs a Creature');
console.log('PASS test_chrono_truth');
