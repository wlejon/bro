// The splash again over a running page: bro.loading(0, { show: true }) covers
// the page while the app loads the rest, also within one long stretch of
// script, and it goes once the app says 1, not at the first steady frames.

document.body.style.cssText = 'margin: 0; background: rgb(0, 200, 0)';
const busy = (ms) => { const from = Date.now(); while (Date.now() - from < ms); };
const frame = () => new Promise((done) => requestAnimationFrame(done));
/** How much of the window is the page's own green. */
const page = () => { const f = presentedFrame(); let n = 0; for (let i = 0; i < f.data.length; i += 4) if (f.data[i] < 40 && f.data[i + 1] > 170 && f.data[i + 2] < 40) n++; return n / (f.data.length / 4); };
const frames = async (ms) => { const from = Date.now(); while (Date.now() - from < ms) await frame(); };
const until = async (is, ms) => { const from = Date.now(); while (!is() && Date.now() - from < ms) await frame(); return is(); };

(async () => {
    assert(await until(() => page() > 0.95, 8000), 'the page is seen once it is there');
    bro.loading(0, { show: true });
    busy(700);
    assert(page() < 0.1, `the splash is over it within the script that asked (${page().toFixed(2)} of the page seen)`);
    bro.loading(0.5);
    await frames(1200);
    assert(page() < 0.1, `and stays over steady frames while the app is loading (${page().toFixed(2)})`);
    bro.loading(1);
    assert(await until(() => page() > 0.95, 4000), 'and goes when it is done');
    window.close();
})();
