// transform-style: preserve-3d and backface-visibility: what is painted and what
// is hit are the nearest plane of a 3D rendering context, and a grouping
// property makes one flat plane of it.

document.head.appendChild(document.createElement('style')).textContent = `
  body { margin: 0; background: white; }
  .scene { position: absolute; top: 0; width: 200px; height: 200px; }
  .solid { position: absolute; left: 50px; top: 50px; width: 100px; height: 100px; transform-style: preserve-3d; }
  .solid > div { position: absolute; left: 0; top: 0; width: 100px; height: 100px; }
  .hide > div { backface-visibility: hidden; }
`;

const COLORS = {
    red: [255, 0, 0], lime: [0, 255, 0], blue: [0, 0, 255], yellow: [255, 255, 0], cyan: [0, 255, 255],
    magenta: [255, 0, 255], white: [255, 255, 255]
};
let left = 0;
// A 200px scene with a 100px box in its middle, and the box's planes, each
// [colour, transform, more style].
function scene(planes, { cls = '', perspective = 'none' } = {}) {
    const el = document.createElement('div');
    el.className = 'scene';
    el.style.left = left + 'px';
    el.style.perspective = perspective;
    left += 200;
    const solid = el.appendChild(document.createElement('div'));
    solid.className = 'solid ' + cls;
    for (const [color, transform, more = ''] of planes) {
        const p = solid.appendChild(document.createElement('div'));
        p.className = color;
        p.style.cssText = `background: ${color}; transform: ${transform}; ${more}`;
    }
    document.body.appendChild(el);
    return { el, solid, x: left - 200 };
}
// What is seen at (x, y) of the scene is `color`, and so is what is hit.
function sees(s, x, y, color, what) {
    flush();
    const px = getPixel(s.x + x, y), want = COLORS[color];
    assert(Math.abs(px.r - want[0]) < 6 && Math.abs(px.g - want[1]) < 6 && Math.abs(px.b - want[2]) < 6,
        `${what}: ${color} is painted at ${x},${y}, got rgb(${px.r},${px.g},${px.b})`);
    const hit = document.elementFromPoint(s.x + x, y);
    if (color !== 'white') assert(hit && hit.className === color, `${what}: ${color} is hit at ${x},${y}, got ${hit && hit.className}`);
    else assert(!hit || !(hit.className in COLORS), `${what}: no face is hit at ${x},${y}, got ${hit && hit.className}`);
}

// --- A card: two sides back to back -------------------------------------------
const card = scene([['red', 'none'], ['blue', 'rotateY(180deg)']], { cls: 'hide', perspective: '600px' });
sees(card, 100, 100, 'red', 'the card');
card.solid.style.transform = 'rotateY(180deg)';
sees(card, 100, 100, 'blue', 'the card turned over');
card.solid.style.transform = 'rotateY(60deg)';
sees(card, 100, 100, 'red', 'the card on its way');
card.solid.style.transform = 'rotateY(120deg)';
sees(card, 100, 100, 'blue', 'the card past its edge');

// Outside a 3D rendering context the box's own transform says which side shows.
const lone = scene([['red', 'rotateX(180deg)', 'backface-visibility: hidden']]);
lone.solid.style.transformStyle = 'flat';
sees(lone, 100, 100, 'white', 'a box turned away');
lone.solid.firstChild.style.transform = 'scaleX(-1)';
sees(lone, 100, 100, 'red', 'a mirrored one still faces us');

// --- A cube, from three angles --------------------------------------------------
const faces = [
    ['red', 'translateZ(50px)'],                        // front
    ['cyan', 'rotateY(180deg) translateZ(50px)'],       // back
    ['blue', 'rotateY(90deg) translateZ(50px)'],        // right
    ['yellow', 'rotateY(-90deg) translateZ(50px)'],     // left
    ['lime', 'rotateX(90deg) translateZ(50px)'],        // top
    ['magenta', 'rotateX(-90deg) translateZ(50px)'],    // bottom
];
for (const cls of ['', 'hide']) {
    const cube = scene(faces, { cls });
    const name = cls ? 'the cube without backs' : 'the cube';
    sees(cube, 100, 100, 'red', name + ' from the front');
    sees(cube, 40, 100, 'white', name + ' from the front');
    cube.solid.style.transform = 'rotateY(30deg)';
    sees(cube, 120, 100, 'red', name + ' turned right');
    sees(cube, 50, 100, 'yellow', name + ' turned right');
    cube.solid.style.transform = 'rotateX(-45deg)';
    sees(cube, 100, 130, 'red', name + ' tipped forward');
    sees(cube, 100, 70, 'lime', name + ' tipped forward');
    cube.solid.style.transform = 'rotateY(180deg)';
    sees(cube, 100, 100, 'cyan', name + ' from behind');
    cube.el.remove();
    left -= 200;
}

// A box in depth in a box in depth is in the same context.
const nested = scene([['lime', 'translateZ(20px)']]);
const inner = document.createElement('div');
inner.style.cssText = 'transform-style: preserve-3d; transform: translateZ(-20px);';
inner.innerHTML = '<div class="red" style="position: absolute; width: 100px; height: 50px; background: red; transform: translateZ(50px)"></div>';
nested.solid.appendChild(inner);
sees(nested, 100, 75, 'red', 'the inner box, 30px nearer in all');
sees(nested, 100, 125, 'lime', 'and what is 20px nearer');
nested.el.remove();
left -= 200;

// --- Planes through one another -------------------------------------------------
const cross = scene([['red', 'rotateY(45deg)'], ['blue', 'rotateY(-45deg)']]);
sees(cross, 80, 100, 'red', 'crossing planes, left of where they meet');
sees(cross, 120, 100, 'blue', 'and right of it');
cross.el.remove();
left -= 200;

// --- Flattened ------------------------------------------------------------------
const group = scene([['red', 'translateZ(10px)'], ['blue', 'translateZ(-10px)']]);
sees(group, 100, 100, 'red', 'in depth, the nearer');
for (const [property, value, none] of [['overflow', 'hidden', 'visible'], ['isolation', 'isolate', 'auto'],
    ['clipPath', 'inset(0px)', 'none'], ['filter', 'brightness(1)', 'none'], ['contain', 'paint', 'none'],
    ['transformStyle', 'flat', 'preserve-3d']]) {
    group.solid.style[property] = value;
    sees(group, 100, 100, 'blue', `${property}: ${value}, the later`);
    group.solid.style[property] = none;
    sees(group, 100, 100, 'red', `${property}: ${none}, the nearer again`);
}

// Turned a quarter in all, seen edge on; flattened between, half as wide.
const turned = group.solid.firstChild;
group.solid.style.transform = turned.style.transform = 'rotateY(45deg)';
flush();
assert(turned.getBoundingClientRect().width < 0.5, 'two eighths of a turn add up, got ' + turned.getBoundingClientRect().width);
group.solid.style.opacity = '0.5';
flush();
assert(Math.abs(turned.getBoundingClientRect().width - 50) < 0.5,
    'flattened, each narrows it, got ' + turned.getBoundingClientRect().width);

group.el.remove();
left -= 200;

// --- ::before and ::after ---------------------------------------------------------
document.head.appendChild(document.createElement('style')).textContent = `
  .sides::before, .sides::after { content: ""; position: absolute; left: 0; top: 0; width: 100px; height: 100px; }
  .sides::before { background: red; transform: translateZ(10px); }
  .sides::after { background: blue; transform: translateZ(-10px); }
  .onesided::before, .onesided::after { backface-visibility: hidden; }
  .onesided::before { transform: none; }
  .onesided::after { transform: rotateY(180deg); }
`;
function paints(s, x, y, color, what) {
    flush();
    const px = getPixel(s.x + x, y), want = COLORS[color];
    assert(Math.abs(px.r - want[0]) < 6 && Math.abs(px.g - want[1]) < 6 && Math.abs(px.b - want[2]) < 6,
        `${what}: ${color} at ${x},${y}, got rgb(${px.r},${px.g},${px.b})`);
}
const sides = scene([], { cls: 'sides' });
paints(sides, 100, 100, 'red', '::before, the nearer');
sides.solid.style.transform = 'rotateY(180deg)';
paints(sides, 100, 100, 'blue', '::after, the nearer from behind');
sides.solid.style.transform = 'none';
sides.solid.style.transformStyle = 'flat';
paints(sides, 100, 100, 'blue', 'flat, the later');
sides.solid.style.transformStyle = '';
const between = sides.solid.appendChild(document.createElement('div'));
between.style.cssText = 'background: lime; transform: translateZ(5px); height: 50px;';
paints(sides, 100, 75, 'red', '::before is nearer than a child');
between.style.transform = 'translateZ(15px)';
paints(sides, 100, 75, 'lime', 'and the child than it');
between.remove();
sides.solid.classList.add('onesided');
paints(sides, 100, 100, 'red', 'a card of ::before and ::after');
sides.solid.style.transform = 'rotateY(180deg)';
paints(sides, 100, 100, 'blue', 'turned over');
sides.solid.style.transform = 'none';
sides.solid.style.transformStyle = 'flat';
paints(sides, 100, 100, 'red', 'flat, the one turned away is not painted');

console.log('test_preserve_3d: OK');
