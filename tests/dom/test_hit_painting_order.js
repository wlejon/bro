// What a pointer meets is what is painted on top, whatever box it stands in: a fixed
// element inside a plain one lies over a fixed canvas that comes before it.
document.body.innerHTML = `<style>body { margin: 0 } canvas { position: fixed; left: 0; top: 0 } .sign { position: fixed; left: 100px; width: 60px; height: 20px }</style>
<canvas id="under" width="400" height="300"></canvas>
<div id="plain"><div class="sign" id="fixed" style="top: 40px"></div></div>
<div style="pointer-events: none"><div class="sign" id="through" style="top: 80px"><span id="again" style="pointer-events: auto; display: inline-block; width: 20px; height: 20px"></span></div></div>
<div id="first" style="position: absolute; left: 200px; top: 0; width: 80px; height: 80px"><div id="high" style="position: absolute; z-index: 5; width: 40px; height: 40px"></div></div>
<div id="second" style="position: absolute; left: 200px; top: 0; width: 80px; height: 80px"></div>`;
flush();
const at = (x, y) => { const e = document.elementFromPoint(x, y); return e && (e.id || e.tagName); };
const hits = (x, y, id, why) => assert(at(x, y) === id, `${why}: ${at(x, y)}, not ${id}`);

hits(120, 50, 'fixed', 'a fixed box in a plain one lies over the canvas');
hits(120, 70, 'under', 'beside it the canvas');
hits(110, 90, 'again', 'one that takes the pointer in one that does not');
hits(150, 90, 'under', 'which lets it through');
hits(210, 10, 'high', 'a higher z-index in an earlier box');
hits(260, 60, 'second', 'of two equals the later');

let clicked = '';
document.addEventListener('click', (ev) => { clicked = ev.target.id; });
__host.simulateClick ? __host.simulateClick(120, 50) : document.elementFromPoint(120, 50).click();
flush();
assert(clicked === 'fixed', 'and a click goes there: ' + clicked);
console.log('PASS hit_painting_order');
