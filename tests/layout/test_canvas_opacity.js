// What is composited as a layer of its own (a 2D or WebGL canvas, an iframe)
// is as faded as its opacity and its ancestors' say, like the HTML around it.

const root = document.getElementById('root');
root.innerHTML = `<style>
    #page { position: relative; background: #fff; width: 700px; height: 200px }
    #page > * { position: absolute; top: 10px; width: 80px; height: 80px }
    canvas, i { display: block; width: 80px; height: 80px; background: none }
    i { background: #f00 }
    iframe { border: 0; opacity: 0.5 }
</style><div id="page">
    <canvas id="whole" style="left: 10px"></canvas>
    <canvas id="half" style="left: 110px; opacity: 0.5"></canvas>
    <div style="left: 210px; opacity: 0.5"><canvas id="within" style="opacity: 0.5"></canvas></div>
    <canvas id="gl" style="left: 310px; opacity: 0.5"></canvas>
    <iframe style="left: 410px" srcdoc="<body style='margin:0;background:#f00'>"></iframe>
    <div style="left: 510px; opacity: 0.5"><i style="opacity: 0.5"></i></div>
</div>`;
for (const id of ['whole', 'half', 'within']) {
    const c = document.getElementById(id), g = c.getContext('2d');
    c.width = c.height = 80;
    g.fillStyle = '#f00';
    g.fillRect(0, 0, 80, 80);
}
const glCanvas = document.getElementById('gl'), gl = glCanvas.getContext('webgl2');
const drawGl = () => { if (gl) { gl.clearColor(1, 0, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT); } };
drawGl();
flush();

/** The green of a place painted red over white: 0 for whole, 255 for none. */
const green = (x) => { flush(); return getPixels(x + 40, 50, 1, 1).data[1]; };
const near = (x, want, what) => {
    assert(waitUntil(() => { drawGl(); return Math.abs(green(x) - want) <= 3; }), `${what}: green ${green(x)}, wanted ${want}`);
};
near(10, 0, 'a canvas');
near(110, 128, 'a canvas at half');
near(210, 191, 'a canvas at half in a box at half');
near(510, 191, 'a box at half in a box at half, the same');
if (gl) near(310, 128, 'a WebGL canvas at half');
near(410, 128, 'an iframe at half');

const half = document.getElementById('half');
half.style.opacity = '0.25';
near(110, 191, 'a canvas faded further with nothing else changed');
half.style.opacity = '0';
near(110, 255, 'a canvas at nothing');
half.style.opacity = '';
near(110, 0, 'a canvas no longer faded');
console.log('test_canvas_opacity: OK');
