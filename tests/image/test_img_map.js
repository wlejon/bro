// Image maps: <img usemap> gives the pointer to the <area> it is over.

const pixel = 'data:image/svg+xml,%3Csvg%20xmlns=%22http://www.w3.org/2000/svg%22%20width=%22200%22%20height=%22100%22%3E%3C/svg%3E';
document.body.style.margin = '0';
document.body.innerHTML = `
  <img id="i" usemap="#m" src='${pixel}' style="display:block;box-sizing:content-box;width:200px;height:100px;border:10px solid red">
  <map name="m">
    <area id="r" shape="rect" coords="30,20,10,0">
    <area id="c" shape="CIRCLE" coords="100, 50, 10">
    <area id="p" shape="poly" coords="150 0 190 0 150 40 7">
    <area id="bad" shape="circle" coords="60,60,-5">
    <area id="none" coords="60,60">
  </map>`;
waitForImages();
flush();
const img = document.getElementById('i'), map = document.querySelector('map');
const at = (x, y) => { const e = document.elementFromPoint(x + 10, y + 10); return e && e.id; };   // (the border)

assert(at(15, 5) === 'r', 'a rectangle, whichever way round its corners are: ' + at(15, 5));
assert(at(30, 5) === 'i', 'up to its right edge: ' + at(30, 5));
assert(at(105, 55) === 'c', 'a circle: ' + at(105, 55));
assert(at(109, 59) === 'i', 'not the corner of its box: ' + at(109, 59));
assert(at(155, 5) === 'p' && at(185, 30) === 'i', `a polygon, an odd last number left out: ${at(155, 5)}, ${at(185, 30)}`);
assert(at(60, 60) === 'i', 'no radius and too few numbers are no area: ' + at(60, 60));
assert(at(-5, 5) === 'i', 'the border is outside the picture');

const area = document.createElement('area');
area.id = 'all';
area.shape = 'default';
map.appendChild(area);
assert(at(60, 60) === 'all' && at(15, 5) === 'r', 'default is all of it, after those before it');

img.useMap = '#other';
assert(at(15, 5) === 'i', 'no such map');
map.id = 'other';
assert(at(15, 5) === 'r', 'a map by its id');

let clicked = '';
document.addEventListener('click', (e) => { clicked = e.target.id; });
document.elementFromPoint(25, 15).click();
assert(clicked === 'r', 'the area is what a click is of: ' + clicked);
console.log('test_img_map: OK');
