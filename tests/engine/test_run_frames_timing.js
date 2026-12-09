// runFrames times its frames as a window's are timed: each frame's wall time from its start
// to the next's, paced like a FIFO swapchain at `refreshHz` (0: not paced, as with vsync off).
// A page animating every frame (so none is held) is run at 30 Hz, at 120 Hz and unpaced.

let failed = 0;
const check = (ok, msg) => { console.log(`${ok ? 'PASS' : 'FAIL'} ${msg}`); if (!ok) failed++; };

document.body.style.margin = '0';
const box = document.createElement('div');
box.style.cssText = 'position:absolute;width:80px;height:80px;background:#3a7';
document.body.appendChild(box);
let x = 0;
const spin = () => { x = (x + 3) % 400; box.style.left = `${x}px`; requestAnimationFrame(spin); };
requestAnimationFrame(spin);

runFrames(30);   // (warm: the pipeline up)
const slow = runFrames(30, { refreshHz: 30, times: true });
const fast = runFrames(60, { refreshHz: 120, times: true });
const free = runFrames(60, { refreshHz: 0 });
const show = (r) => `median ${r.frameMs.median.toFixed(1)} ms, p99 ${r.frameMs.p99.toFixed(1)}, max ${r.frameMs.max.toFixed(1)}, missed ${r.frameMs.missed}`;
console.log(`  30 Hz: ${show(slow)}\n  120 Hz: ${show(fast)}\n  unpaced: ${show(free)}`);

check(slow.times instanceof Float64Array && slow.times.length === 30, 'times: a Float64Array, one a frame');
check(!('times' in free), 'no times unless asked');
check(slow.frameMs.median > 25 && slow.frameMs.median < 45, `30 Hz frames are a 30 Hz refresh long (median ${slow.frameMs.median.toFixed(1)} ms)`);
check(fast.frameMs.median < 20, `120 Hz frames are paced shorter (median ${fast.frameMs.median.toFixed(1)} ms)`);
check(free.frameMs.median < slow.frameMs.median, 'unpaced frames wait for no vblank');
check(Math.abs(slow.times.reduce((a, b) => a + b, 0) - slow.wallMs) < 0.1 * slow.wallMs, "the frames' times add up to the run's wall time");
console.log(failed ? `test_run_frames_timing: ${failed} FAILED` : 'test_run_frames_timing: ALL PASSED');
