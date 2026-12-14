// The paint cache fuzz, windowed: the seeded steps of steps.js on the real
// frame loop, where the base recording and its spans survive across presents.
// After each step the clock is frozen (bro.time.scale = 0: transitions and
// animations hold still mid-flight, rAF still runs) and the presented frame
// the span cache produced is compared with the one a full re-record presents
// (setPaintCache(false), the document marked so the base records again).
// presentedFrame() needs BRO_CAPTURE_PRESENTS=1, set by tests/run_tests.sh.

(function () {
    const seed = Number((typeof process !== 'undefined' && process.env && process.env.PAINT_FUZZ_SEED) || 7) >>> 0;
    const STEPS = 40;

    function frames(n) {
        return new Promise((resolve) => {
            const step = () => (--n <= 0 ? resolve() : requestAnimationFrame(step));
            requestAnimationFrame(step);
        });
    }
    // On the wall clock: timers run on the scaled one, which stands still
    // while the steps are compared.
    async function wait(ms) {
        const end = Date.now() + ms;
        while (Date.now() < end) await frames(1);
    }

    // The sentinel is a mark in the window's top left corner, a new colour
    // for each frame waited for: a presented frame that shows the colour was
    // recorded after the mark was set, so after the step before it. Without
    // it a raster stalled for longer than settled() waits (the first frames
    // build their GPU pipelines) passes for a page at rest, and the frame
    // compared is the one from before the stall.
    const MARK = 8;  // its side, CSS px
    const sentinel = document.getElementById('sentinel');
    let marks = 0;
    const markColour = (k) => [(k * 67 + 40) & 255, (k * 29 + 90) & 255, 200];
    function mark() {
        ++marks;
        sentinel.style.top = document.scrollingElement.scrollTop + 'px';
        sentinel.style.backgroundColor = `rgb(${markColour(marks).join(',')})`;
    }
    const markSide = (img) => Math.ceil(MARK * img.width / window.innerWidth);
    function marked(img) {
        const at = (markSide(img) >> 1) * (img.width + 1) * 4;
        return markColour(marks).every((v, i) => Math.abs(img.data[at + i] - v) <= 2);
    }
    // The mark's corner out of the frame: the two compared have two colours.
    function unmark(img) {
        const side = markSide(img) + 1;
        for (let y = 0; y < side; ++y) img.data.fill(0, y * img.width * 4, (y * img.width + side) * 4);
        return img;
    }

    // The presented frame once it shows the mark set now and presents stop
    // changing (a rAF is not a present). Null when the mark never shows.
    // Nor while anything is building: the corner status panel shows then
    // (docs/system-panels.md "Background work"), over one frame compared and
    // not the other. A cold start builds the scripts' native code in the
    // background a while after boot (CI's runs are cold).
    const busy = () => typeof bro !== 'undefined' && typeof bro.building === 'function' && bro.building().length > 0;
    async function settled() {
        mark();
        let last = null;
        const deadline = Date.now() + 10000, busyDeadline = Date.now() + 60000;
        for (;;) {
            await wait(30);
            await frames(2);
            const img = presentedFrame();
            const shown = img && marked(img);
            const working = busy();
            if (shown && last && !working && PaintFuzz.same(img, last)) return unmark(img);
            if (Date.now() > (working ? busyDeadline : deadline)) return shown ? unmark(img) : null;
            last = shown ? img : null;
        }
    }

    async function run() {
        const fuzz = PaintFuzz.create(seed);
        fuzz.build();
        await frames(10);
        if (!(await settled())) {
            assert(false, 'no presented frame showed the mark (BRO_CAPTURE_PRESENTS=1 and a readable swapchain needed)');
            return;
        }
        const history = [];
        for (let i = 0; i < STEPS; ++i) {
            const s = fuzz.step();
            history.push(i + ':' + s.what);
            if (s.dpr) continue;   // a window's scale is its display's
            if (s.hover) mouseMove(s.hover[0], s.hover[1]);
            bro.time.scale = 1;
            await wait(s.advance || 0);
            bro.time.scale = 0;
            const cached = await settled();
            setPaintCache(false);
            const full = await settled();
            setPaintCache(true);
            if (!cached || !full) {
                assert(false, `windowed paint cache fuzz seed=${seed}: step ${i} (${s.what}) — no presented frame showed ` +
                              `the ${cached ? 'full re-record' : 'step'} within 10 s`);
                return;
            }
            const d = PaintFuzz.diff(cached, full);
            if (d.count !== 0) {
                assert(false, `windowed paint cache fuzz seed=${seed}: step ${i} (${s.what}) — ${d.count} pixels differ ` +
                              `from a full re-record, first at ${JSON.stringify(d.first)} (cached, full); last steps: ` +
                              history.slice(-8).join(' | '));
                return;
            }
        }
        const ps = perf.stats().paint;
        console.log(`windowed paint fuzz seed=${seed}: ${history.length} steps ok, reused=${ps.reused} recorded=${ps.recorded} ` +
                    `misses=${JSON.stringify(ps.misses)}`);
        assert(ps.reused > 0, 'windowed paint cache fuzz: no span was ever reused, so nothing was tested');
    }

    const watchdog = setTimeout(() => {
        assert(false, 'windowed paint cache fuzz timed out');
        window.close();
    }, 90000);
    run().catch((e) => assert(false, 'uncaught: ' + e)).finally(() => {
        clearTimeout(watchdog);
        window.close();
    });
})();
