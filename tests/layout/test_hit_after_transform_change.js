// A transform set after layout moves where the element is hit, with no
// relayout: a box scaled up is hit over all of its new area, and a box moved
// away is no longer hit where it was.

document.body.style.cssText = 'margin: 0';
document.body.innerHTML =
    '<div id="w" style="position: absolute; left: 20px; top: 20px; transform-origin: 0 0">' +
    '<div id="b" style="width: 100px; height: 40px; background: red"></div></div>';
flush();
const w = document.getElementById('w');
const at = (x, y) => document.elementFromPoint(x, y)?.id || document.elementFromPoint(x, y)?.tagName;

assert(at(60, 30) === 'b', `inside the box before (${at(60, 30)})`);
assert(at(180, 80) !== 'b', `outside the box before (${at(180, 80)})`);

w.style.transform = 'scale(2)';
flush();
assert(at(180, 80) === 'b', `scaled up, hit over its new area (${at(180, 80)})`);

w.style.transform = 'translate(300px, 0)';
flush();
assert(at(60, 30) !== 'b', `moved away, not hit where it was (${at(60, 30)})`);
assert(at(360, 30) === 'b', `moved away, hit where it is (${at(360, 30)})`);

w.style.transform = '';
flush();
assert(at(60, 30) === 'b', `back, hit where it is (${at(60, 30)})`);
console.log('test_hit_after_transform_change: OK');
