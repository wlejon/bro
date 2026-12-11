// A long stretch of script lets the OS in (util/page_pump.h) after the first
// frame too, so the window is not called hung: the watchdog interrupts it
// every quarter of a second or so, and leaves a short one alone. (Counted in
// steps, headless time standing still while a script runs.)

const spin = (steps) => {
    const from = __host.pagePumps();
    let n = 0;
    for (let i = 0; i < steps; i++) n = Math.sqrt(n + i);
    return { pumps: __host.pagePumps() - from, n };
};

flush();
const short = spin(1e5).pumps;
assert(short <= 1, `a frame's worth of script was interrupted ${short} times`);

flush();
const long = spin(1.5e9).pumps;
assert(long >= 3, `some seconds of script let the OS in ${long} times`);
assert(long <= 200, `and not at every step of it: ${long} times`);
console.log(`PASS (${short}, ${long})`);
