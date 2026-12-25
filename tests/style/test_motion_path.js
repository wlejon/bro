// Motion paths: offset-path and its companions place a box as part of its
// transform, in getBoundingClientRect, hit testing and animations alike.

const root = document.getElementById('root');
root.innerHTML = `<div id="cb" style="position:relative;width:200px;height:200px;margin:60px">
  <div id="m" style="position:absolute;left:0;top:0;width:40px;height:20px;background:red"></div></div>`;
const m = document.getElementById('m');
const cb = document.getElementById('cb').getBoundingClientRect();

const centre = () => {
    flush();
    const r = m.getBoundingClientRect();
    return { x: r.left + r.width / 2 - cb.left, y: r.top + r.height / 2 - cb.top, w: r.width, h: r.height };
};
const at = (x, y, msg) => {
    const c = centre();
    assert(Math.abs(c.x - x) < 0.6 && Math.abs(c.y - y) < 0.6, `${msg}: expected ${x},${y} got ${c.x},${c.y}`);
    return c;
};

m.style.offset = 'path("M 0 0 L 100 0") 50% 0deg';
at(50, 0, 'path(), halfway');
assert(getComputedStyle(m).offsetDistance === '50%', 'the shorthand sets offset-distance');

m.style.offset = 'path("M 100 0 L 100 100") 100%';
const turned = at(100, 100, 'path(), at its end');
assert(Math.abs(turned.w - 20) < 0.6 && Math.abs(turned.h - 40) < 0.6, 'and turned along it');
assert(document.elementFromPoint(cb.left + 100, cb.top + 115) === m, 'hit where it is drawn');
assert(document.elementFromPoint(cb.left + 5, cb.top + 5) !== m, 'and not where it was laid out');

m.style.offset = 'ray(90deg closest-side) 50% 0deg';
at(150, 100, 'ray() from the middle of the containing block');
m.style.offset = 'circle(50px at 100px 100px) 25% 0deg';
at(100, 150, 'circle() starts at its right and runs clockwise');
m.style.offset = 'polygon(0 0, 100% 0, 100% 100%, 0 100%) 25% 0deg';
at(200, 0, 'polygon()');
m.style.offset = 'inset(50px) 0% 0deg';
at(50, 50, 'inset() starts at its top left');

m.style.offset = 'path("M 0 0 L 100 0") 0% 0deg / 0% 0%';
m.style.translate = '10px 0';
at(30, 10, 'offset-anchor, and translate outside it');
m.style.translate = '';

m.style.offset = 'path("M 0 0 L 100 0") 0% 0deg';
const a = m.animate([{ offsetDistance: '0%' }, { offsetDistance: '100%' }], { duration: 1000 });
a.pause();
a.currentTime = 250;
at(25, 0, 'offset-distance animates');
a.cancel();

m.style.offset = 'none';
const t = m.animate([{ translate: '0px 0px', scale: '1' }, { translate: '40px 20px', scale: '2' }], { duration: 1000 });
t.pause();
t.currentTime = 500;
const mid = at(40, 20, 'translate and scale interpolate');
assert(Math.abs(mid.w - 60) < 0.6, 'scale halfway is 1.5, width ' + mid.w);
t.cancel();
