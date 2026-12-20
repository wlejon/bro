// Workers that end while their script's functions are still being compiled
// for them on other threads: each stops those compiles and goes, and takes
// nothing down with it. The compiled script belongs to the threads that run
// it, so the two Workers here that share one also end together. A script run
// before has the list of what it first ran, and its functions are compiled
// ahead from that as it starts: the test's second run, with the same code
// cache, ends Workers in the midst of that.

const FUNCTIONS = 400, SCRIPTS = 6;

function script(which) {
    const lines = [];
    for (let i = 0; i < FUNCTIONS; i++) {
        lines.push(`function f${i}(x) { let s = ${which}; for (let k = 0; k < 8; k++) { s += (x * k + ${i}) % 7; if (s > 1e6) s -= x; } return s; }`);
    }
    lines.push(`const all = [${Array.from({ length: FUNCTIONS }, (_, i) => 'f' + i).join(',')}];`);
    lines.push('let sum = 0; for (const f of all) sum += f(3);');
    lines.push('postMessage(sum);');
    return lines.join('\n');
}

function sumOf(which) {
    let sum = 0;
    for (let i = 0; i < FUNCTIONS; i++) {
        let s = which;
        for (let k = 0; k < 8; k++) s += (3 * k + i) % 7;
        sum += s;
    }
    return sum;
}

const kept = [];
for (let which = 0; which < SCRIPTS; which++) {
    const url = URL.createObjectURL(new Blob([script(which)], { type: 'text/javascript' }));
    const told = [];
    const make = () => {
        const w = new Worker(url);
        w.onmessage = (e) => told.push(e.data);
        w.onerror = (e) => told.push('error: ' + e.message);
        return w;
    };
    const pair = [make(), make()];
    assert(waitUntil(() => { advanceTime(16); return told.length === 2; }, 30000), `script ${which}: both Workers tell their sum, told ${told}`);
    for (const w of pair) w.terminate();
    // Another, left running: it is at the program's end that what it ran is kept for the next.
    kept.push(make());
    assert(waitUntil(() => { advanceTime(16); return told.length === 3; }, 30000), `script ${which}: a third runs it after them`);
    assert(told.every((s) => s === sumOf(which)), `script ${which}: each the right sum, ${sumOf(which)}: ${told}`);
}
console.log('test_worker_ends_at_once: OK');
