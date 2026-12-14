// A hot function that calls a canvas host-fast method and, beside it, a
// module function returning a closure: once live Tier 2 speculates both, the
// call must still enter that function and hand back its closure. When the
// first one's rewrite interned the host imports (fillRect's), the second
// one's speculated copy landed past the index its callers were directed to,
// which was the host-generic stub's: the call returned a code word, a
// denormal number, and calling it threw "a number is not a function".

const canvas = document.createElement('canvas');
canvas.width = 16;
canvas.height = 16;
const ctx = canvas.getContext('2d');

function random(seed) {
    let s = seed >>> 0;
    return () => {
        s = (Math.imul(s, 1664525) + 1013904223) >>> 0;
        return s / 4294967296;
    };
}

function draw(c, seed, paint) {
    c.fillStyle = '#808000';
    c.fillRect(0, 0, 16, 16);
    const made = random(seed + 17 * (seed % 3));
    return paint(made);
}

let bad = null;
let sum = 0;
const t0 = Date.now();
for (let i = 0; i < 200000 && bad === null; i++) {
    sum += draw(ctx, i, (rnd) => {
        if (typeof rnd !== 'function') {
            bad = `iteration ${i}: ${typeof rnd} ${rnd}`;
            return 0;
        }
        return rnd();
    });
    // Long enough for the background compile to land and run.
    if (i > 20000 && Date.now() - t0 > 3000) break;
}
assert(bad === null, `the closure arrives as a function (${bad})`);
assert(Number.isFinite(sum) && sum > 0, `the closures ran (${sum})`);
