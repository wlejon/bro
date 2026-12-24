// A profile of the workers while workers end: their programs are freed as the
// sampler, on its own thread, looks for the function of a sample in them.

// Each worker's program is its own (its text is), and works through the property
// and call stubs, which are looked for by name in every program there is.
const src = (k) => `
class P { constructor(x) { this.x = x; this['k${k}'] = 1; } get twice() { return this.x * 2; } add(o) { return new P(this.x + o.x); } }
function busy(n) { let p = new P(${k}); const m = new Map(), q = new P(1); for (let i = 0; i < n; i++) { p = p.add(q); m.set(i & 63, p.twice); if ('x' in p) p.x &= 1023; } return p.x + m.size; }
onmessage = (e) => { postMessage(busy(e.data)); };`;

let supported = true;
try { bro.profiler.start({ hz: 4000, threads: 'all' }); } catch (e) { supported = false; }
if (!supported) {
    skipTest('no sampling profiler on this platform');
} else {
    // Six at a time, each replaced as soon as it answers.
    let made = 0, ended = 0;
    const start = () => {
        const url = URL.createObjectURL(new Blob([src(made++)]));
        const w = new Worker(url);
        w.onmessage = () => {
            w.terminate();
            URL.revokeObjectURL(url);
            ended++;
            if (made < 300) start();
        };
        w.postMessage(20000);
    };
    for (let i = 0; i < 6; i++) start();
    assert(waitUntil(() => ended === 300, 60000), 'the workers answer, got ' + ended);
    const p = bro.profiler.stop();
    assert(p.samples > 100, 'samples were taken, got ' + p.samples);
    assert(p.functions.some((f) => f.name === 'busy'), "the workers' function is in the profile");
    console.log('PASS: workers may end under a profile');
}
