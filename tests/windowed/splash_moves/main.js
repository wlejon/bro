// The splash moves and says what it says while the page's script has yet to
// give way once: its animations run on real time, not on the page's frames.

const busy = (ms) => { const from = Date.now(); while (Date.now() - from < ms); };
const shown = () => { const f = presentedFrame(); return { width: f.width, height: f.height, data: f.data.slice() }; };
const bright = (f) => { let n = 0; for (let i = 0; i < f.data.length; i += 4) if (f.data[i + 1] > 150) n++; return n; };
const changed = (a, b) => { let n = 0; for (let i = 0; i < a.data.length; i += 4) if (Math.abs(a.data[i + 1] - b.data[i + 1]) > 8) n++; return n; };

busy(1500);
const first = shown();
assert(bright(first) > 200, `its words are there after 1.5 s of script (${bright(first)} bright pixels)`);
bro.loading(0.25);
busy(400);
const quarter = shown();
assert(changed(first, quarter) > 100, `it moves within a stretch of script (${changed(first, quarter)} pixels changed)`);
bro.loading(0.9);
busy(400);
assert(bright(shown()) > bright(quarter) + 100, 'its bar grows with bro.loading()');
requestAnimationFrame(() => window.close());
