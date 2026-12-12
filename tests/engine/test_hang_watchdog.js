// The hang watchdog (src/engine/hang_watchdog.h) and the GPU breadcrumbs
// (src/render/gpu_breadcrumbs.h). A run whose page thread keeps going is
// never reported; one whose page thread blocks without letting the OS in
// (wallSleep: a native that does not pump) is reported once per stall.

// A scene frame, so the breadcrumbs have passes to say.
const cv = document.createElement('canvas');
cv.setAttribute('width', '64');
cv.setAttribute('height', '64');
document.body.appendChild(cv);
flush();
const sc = cv.getContext('scene');
sc.setCamera({ fov: 50, near: 0.1, far: 100, position: [0, 0, 3], target: [0, 0, 0] });
sc.createMesh({
    positions: new Float32Array([-1, -1, 0, 1, -1, 0, 0, 1, 0]),
    normals: new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1]),
    indices: new Uint32Array([0, 1, 2]),
});
sc.captureFrame();
const crumbs = __host.gpuBreadcrumbs();
// A device without VK_AMD_buffer_marker has none ("").
if (crumbs !== '') {
    assert(/finished every scene pass it began \(the last '[a-z-]+' of frame \d+\)/.test(crumbs),
           `after a finished frame the breadcrumbs say every pass finished, got: ${crumbs}`);
}

__host.startHangWatchdog(400, 0);
const before = __host.hangReports();
// A page thread that keeps going: frames for 1.5 s of wall time.
const t0 = perf.now();
while (perf.now() - t0 < 1500) advanceTime(16);
assert(__host.hangReports() === before, `a page thread that keeps going is not reported (${__host.hangReports() - before})`);

// A stall: the page thread blocked 1.2 s without a pump.
wallSleep(1200);
advanceTime(16);
wallSleep(300);   // (the watchdog's thread sees the stall end on its next look)
assert(__host.hangReports() === before + 1, `one stall is reported once, got ${__host.hangReports() - before}`);

__host.stopHangWatchdog();
