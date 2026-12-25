// A listener that throws takes the interpreter it ran in with it, its code too,
// while the sampler may still be writing down where it found it.
const target = new EventTarget(), quiet = (e) => e.preventDefault();
addEventListener('error', quiet);
globalThis.calls = 0;
bro.profiler.start({ hz: 10000 });
for (let i = 0; i < 400; i++) {
    // A new function each time: one that is called often is compiled.
    const listener = new Function(`let s = ${i}; for (let k = 0; k < 900; k++) s += k % 7; calls += s > 0; throw new Error('on purpose');`);
    target.addEventListener('go', listener, { once: true });
    target.dispatchEvent(new Event('go'));
}
const profile = bro.profiler.stop();
removeEventListener('error', quiet);
assert(profile && calls === 400, `the listeners ran ${calls} times`);
