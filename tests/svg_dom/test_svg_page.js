// An .svg file opened as a page: the root <svg> fills the viewport, its styles,
// scripts and animations run, and points are found in it.

const cp = require('child_process');
const path = require('path');

const same = (got, want, what) => assert(got === want, `${what}: ${got}, not ${want}`);
const near = (got, want, what) => assert(Math.abs(got - want) < 0.51, `${what}: ${got}, not ${want}`);

const page = path.resolve(process.env.BRO_APP_DIR, '..', 'svg_dom', 'svg_page', 'page.svg');
const exe = path.join(process.env.BRO_EXE_DIR, process.platform === 'win32' ? 'bro-headless.exe' : 'bro-headless');

// Runs in the page; its value is printed.
const look = () => {
    flush();
    const at = document.getElementById('moved').x;
    advanceTime(1500);
    flush();
    const root = document.documentElement.getBoundingClientRect();
    const box = document.getElementById('styled').getBoundingClientRect();
    const hit = document.elementFromPoint(innerWidth * 0.3, innerHeight * 0.4);
    document.activeElement.dispatchEvent(new KeyboardEvent('keydown', { key: 'k', bubbles: true }));
    return 'SVG_PAGE ' + JSON.stringify({
        ran: window.ran, key: window.key, type: document.contentType, root: document.documentElement.localName,
        view: [innerWidth, innerHeight], size: [root.x, root.y, root.width, root.height],
        box: [box.x, box.y, box.width, box.height], hit: hit && hit.id,
        fill: getComputedStyle(document.getElementById('styled')).fill,
        animated: at.animVal.value, base: at.baseVal.value,
        active: document.activeElement && document.activeElement.id,
    });
};

const r = cp.spawnSync(exe, [page, '-e', `(${look})()`], { encoding: 'utf8', env: process.env });
const out = (r.stdout || '') + (r.stderr || '');
const line = out.split(/\r?\n/).find((l) => l.includes('SVG_PAGE {'));
assert(r.status === 0 && line, `the page ran (exit ${r.status}): ${out.slice(-600)}`);
const got = JSON.parse(line.slice(line.indexOf('{'), line.lastIndexOf('}') + 1));

same(got.ran, 'root ran', 'its script');
same(got.type, 'image/svg+xml', 'contentType');
same(got.root, 'svg', 'documentElement');
const [w, h] = got.view;
[0, 0, w, h].forEach((v, i) => near(got.size[i], v, `the root's box, ${i}`));
[w * 0.1, h * 0.2, w * 0.5, h * 0.4].forEach((v, i) => near(got.box[i], v, `a shape's box, ${i}`));
same(got.hit, 'styled', 'elementFromPoint');
same(got.fill, 'rgb(0, 128, 0)', 'its style sheet');
same(got.animated, 80, 'its animation');
same(got.base, 0, 'the attribute');
same(got.active, 'root', 'activeElement');
same(got.key, 'k', 'a key event');
