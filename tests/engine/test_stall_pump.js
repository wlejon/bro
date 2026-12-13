// A long stretch of script lets the OS in (util/page_pump.h) after the first
// frame too, so the window is not called hung: the watchdog interrupts it
// every quarter of a second or so (kStallPumpIntervalMs), and leaves a short
// one alone. (Counted in steps, headless time standing still while a script
// runs.) The long stretch runs until it has been let out three times, a
// second or so, and must have taken many steps between interrupts.

const spin = (steps, untilPumps) => {
    const from = __host.pagePumps();
    let n = 0, i = 0;
    for (; i < steps; i++) {
        n = Math.sqrt(n + i);
        if (untilPumps && (i & 0xffff) === 0 && __host.pagePumps() - from >= untilPumps) break;
    }
    return { pumps: __host.pagePumps() - from, steps: i, n };
};

flush();
const short = spin(1e5).pumps;
assert(short <= 1, `a frame's worth of script was interrupted ${short} times`);

flush();
const t0 = Date.now();
const long = spin(1e10, 3);
const ms = Date.now() - t0;
assert(long.pumps >= 3, `a long stretch of script let the OS in ${long.pumps} times in ${long.steps} steps`);
// Three interrupts a quarter second apart: not at every step, nor every frame.
assert(long.steps >= 1e6 * long.pumps, `and not at every step of it: ${long.pumps} times in ${long.steps} steps`);
assert(ms >= 400, `three interrupts took ${ms} ms, at least two quarter-second intervals`);
console.log(`PASS (${short}, ${long.pumps} in ${long.steps} steps, ${ms} ms)`);
