// An outline lies over the element's content, also where outline-offset brings
// it inside the box, and outside the box's own clip.
document.body.innerHTML = `<style>
body { margin: 0; background: #fff }
.box { position: absolute; top: 20px; width: 60px; height: 60px; outline: 6px solid #f00; outline-offset: -6px }
.box > div { width: 60px; height: 60px; background: #00f }
</style>
<div class=box id=plain style="left:20px"><div></div></div>
<div class=box id=clipped style="left:120px;overflow:hidden"><div></div></div>
<div class=box id=round style="left:220px;border-radius:12px;overflow:hidden"><div></div></div>
<div class=box id=outside style="left:320px;overflow:hidden;outline-offset:2px"><div></div></div>
<span id=line style="position:absolute;left:420px;top:20px;outline:6px solid #f00;outline-offset:-6px"><i style="display:inline-block;width:60px;height:60px;background:#00f"></i></span>`;
flush();
const at = (x, y) => getPixel(x, y);
const is = (p, r, b) => (p.r > 200) === r && (p.b > 200) === b && p.g < 60;
for (const [name, x] of [['plain', 20], ['clipped', 120], ['round', 220]]) {
    assert(is(at(x + 3, 50), true, false), `${name}: the outline over the content, ${JSON.stringify(at(x + 3, 50))}`);
    assert(is(at(x + 30, 50), false, true), `${name}: the content within it, ${JSON.stringify(at(x + 30, 50))}`);
}
assert(is(at(315, 50), true, false), `outside: beyond the clip, ${JSON.stringify(at(315, 50))}`);
assert(is(at(423, 50), true, false), `a span: over what is in it, ${JSON.stringify(at(423, 50))}`);
console.log('outline over content OK');
