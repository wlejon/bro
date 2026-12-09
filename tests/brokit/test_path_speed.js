// path.join / normalize / resolve / dirname / basename are native (brokit's
// path.cpp): a photo grid joins a folder with thousands of names, and the
// script versions cost ~7 us a join (resolve ~22 us). The limits here are
// ~10x under those.

const path = require('path');

const dir = path.sep === '/' ? '/home/someone/Pictures/Holiday 2024' : 'C:\\Users\\someone\\Pictures\\Holiday 2024';
const names = [];
for (let i = 0; i < 400; i++) names.push('IMG_' + (1000 + i) + '.jpg');

function costUs(fn) {
    for (let w = 0; w < 3; w++) for (const n of names) fn(n);
    let best = Infinity;
    for (let round = 0; round < 5; round++) {
        const t0 = perf.now();
        for (let r = 0; r < 10; r++) for (const n of names) fn(n);
        best = Math.min(best, (perf.now() - t0) * 1000 / (10 * names.length));
    }
    return best;
}

// A throwaway pass first: the harness's own loop tiers up during the first
// measurement, which read join ~1.5x its cost (2-3x on a CI runner's VM).
costUs((n) => path.join(dir, n));
const join = costUs((n) => path.join(dir, n));
const normalize = costUs((n) => path.normalize(dir + '/./sub/../' + n));
const resolve = costUs((n) => path.resolve(dir, '..', n));
const dirname = costUs((n) => path.dirname(dir + path.sep + n));
const basename = costUs((n) => path.basename(dir + path.sep + n, '.jpg'));
console.log('test_path_speed: join ' + join.toFixed(2) + ' us, normalize ' + normalize.toFixed(2) +
    ' us, resolve ' + resolve.toFixed(2) + ' us, dirname ' + dirname.toFixed(2) + ' us, basename ' + basename.toFixed(2) + ' us');

// Correct, too.
assert(path.join(dir, names[0]) === dir + path.sep + names[0], 'join: ' + path.join(dir, names[0]));
assert(path.resolve(dir, '..', names[0]) === path.dirname(dir) + path.sep + names[0], 'resolve');

// (1.5 / 2.0 / 1.2: a macOS CI runner's VM measured 1.07 / 1.44 / 0.83; the script versions are ~7 / ~4.5 / ~2.)
assert(join < 1.5, 'path.join costs ' + join.toFixed(2) + ' us a call (was ~7; limit 1.5)');
assert(normalize < 2.0, 'path.normalize costs ' + normalize.toFixed(2) + ' us (was ~4.5; limit 2.0)');
assert(resolve < 2.5, 'path.resolve costs ' + resolve.toFixed(2) + ' us (was ~22; limit 2.5)');
assert(dirname < 1.2 && basename < 1.2,
       'dirname ' + dirname.toFixed(2) + ' / basename ' + basename.toFixed(2) + ' us (were ~2; limit 1.2)');

