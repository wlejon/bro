// Border images made of gradients, corner-shape, masks laid over each other,
// clip-path: shape(), backgrounds clipped to text and border, gradient hints.
const at = (x, y) => { const p = getPixel(x, y); return [p.r, p.g, p.b]; };
const near = (x, y, want, what, by = 24) => { const p = at(x, y); assert(p.every((v, i) => Math.abs(v - want[i]) <= by), `${what} at ${x},${y}: ${p}, not ${want}`); };
const show = (css, html = '<div id=e></div>') => { document.body.innerHTML = `<style>*{margin:0} body{background:#fff} #e{width:100px;height:100px;box-sizing:border-box;${css}}</style>${html}`; flush(); };
const RED = [255, 0, 0], BLUE = [0, 0, 255], WHITE = [255, 255, 255], GREEN = [0, 128, 0];

show('border:20px solid;border-image:linear-gradient(to right,red 50%,blue 50%) 1');
near(10, 50, RED, 'the left border'); near(90, 50, BLUE, 'the right'); near(50, 50, WHITE, 'nothing in the middle');

show('background:green;border-radius:50px;corner-shape:bevel');
near(50, 50, GREEN, 'a bevelled box'); near(12, 12, WHITE, 'its corner is cut'); near(20, 34, GREEN, 'along a straight line');
show('background:green;border-radius:50px;corner-shape:square'); near(3, 3, GREEN, 'square corners');
show('background:green;border-radius:50px;corner-shape:scoop'); near(25, 25, WHITE, 'scooped out');

show('background:red;mask:linear-gradient(to right,#000 50%,transparent 50%),linear-gradient(#000 50%,transparent 50%);mask-composite:intersect');
near(25, 25, RED, 'in both'); near(75, 25, WHITE, 'in one'); near(25, 75, WHITE, 'in the other');
show('background:red;mask:linear-gradient(to right,#000 50%,transparent 50%),linear-gradient(#000 50%,transparent 50%);mask-composite:exclude');
near(25, 25, WHITE, 'not in both'); near(75, 25, RED, 'in one alone'); near(75, 75, WHITE, 'in neither');

show('background:blue;clip-path:shape(from 0px 0px,line to 100px 0px,line to 0px 100px,close)');
near(20, 20, BLUE, 'inside the shape'); near(80, 80, WHITE, 'outside it');

show('border:20px solid transparent;background:linear-gradient(red,red) border-area,blue');
near(10, 50, RED, 'only the border'); near(50, 50, BLUE, 'the layer below');
show('background:red;-webkit-background-clip:text;background-clip:text;color:transparent;font:90px/100px monospace', '<div id=e>\u2588</div>');
near(25, 50, RED, 'through the text'); near(90, 50, WHITE, 'and not beside it');

show('background:conic-gradient(red 25%,blue 25%)');
near(75, 25, RED, 'the first quarter'); near(25, 75, BLUE, 'the rest');
show('background:repeating-linear-gradient(to right,red 0 10px,blue 10px 20px)');
near(25, 50, RED, 'again'); near(35, 50, BLUE, 'and again');
show('background:linear-gradient(to right,red,25%,blue)');
near(25, 50, [128, 0, 128], 'the middle colour is at the hint');
show('background:linear-gradient(to right in hsl longer hue,red,blue)');
near(50, 50, [0, 255, 0], 'through green', 40);
console.log('paint shapes ok');
