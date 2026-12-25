// A frame's document from its markup (srcdoc), from nothing (about:blank), and
// in another frame; the scripts it inserts; and its GPU canvases.

function frameOf(set) {
    const el = document.createElement('iframe');
    el.style.cssText = 'width:100px;height:100px;border:0';
    set(el);
    return el;
}
function px(shot, x, y) {
    const i = (y * shot.width + x) * 4;
    return [shot.data[i], shot.data[i + 1], shot.data[i + 2]].join(',');
}

// ---- about:blank: there at once, and writable -------------------------------
const blank = frameOf(() => {});
let blankLoads = 0;
blank.addEventListener('load', () => blankLoads++);
assert(blank.contentDocument === null, 'no document while out of the page');
document.body.appendChild(blank);
const blankDoc = blank.contentDocument;
assert(blankDoc && blankDoc.body, 'an attached frame has a document at once');
assert(blank.contentWindow.location.href === 'about:blank', 'its URL: ' + blank.contentWindow.location.href);
blankDoc.body.textContent = 'written';
assert(waitUntil(() => blankLoads > 0), 'load fires for a blank frame');
assert(blank.contentDocument === blankDoc && blankDoc.body.textContent === 'written', 'the document stays');
assert(blankLoads === 1, 'one load, got ' + blankLoads);

// ---- srcdoc -----------------------------------------------------------------
let docLoads = 0;
const made = frameOf((el) => {
    el.srcdoc = '<p id=p>one</p><script>const top1 = 1;</' + 'script><script>window.saw = top1;</' + 'script>';
    el.addEventListener('load', () => docLoads++);
});
document.body.appendChild(made);
assert(waitUntil(() => docLoads === 1), 'load fires for srcdoc');
assert(made.contentDocument.getElementById('p').textContent === 'one', 'srcdoc is parsed');
assert(made.contentWindow.saw === 1, "a script sees an earlier one's const");
assert(made.contentWindow.location.href === 'about:srcdoc', 'its URL: ' + made.contentWindow.location.href);
made.setAttribute('srcdoc', '<p id=p>two</p>');
assert(waitUntil(() => docLoads === 2), 'another srcdoc loads');
assert(made.contentDocument.getElementById('p').textContent === 'two', 'the new markup shows');

// ---- a frame in a frame -----------------------------------------------------
const outer = frameOf((el) => {
    el.srcdoc = '<body style="margin:0"><iframe style="width:100px;height:100px;border:0" ' +
        'srcdoc="<body style=\'margin:0;background:#00ff00\'><script>window.deep = parent !== window</' +
        'script>"></iframe>';
});
document.body.appendChild(outer);
assert(waitUntil(() => outer.contentDocument.querySelector('iframe')), 'the outer frame loads');
const inner = outer.contentDocument.querySelector('iframe');
assert(inner.contentWindow.deep === true, 'the inner frame runs');
assert(inner.contentWindow.parent === outer.contentWindow, 'its parent is the outer frame');
flush();
assert(px(outer.capture(), 50, 50) === '0,255,0', 'it is drawn in it: ' + px(outer.capture(), 50, 50));

// ---- scripts a frame inserts run in the frame -------------------------------
const cw = made.contentWindow;
const url = URL.createObjectURL(new Blob(['window.ran = (window.ran || 0) + 1;'], { type: 'text/javascript' }));
let ends = 0;
for (const type of ['', 'module', 'module']) {
    const s = made.contentDocument.createElement('script');
    if (type) s.type = type;
    s.src = url;
    s.onload = () => ends++;
    made.contentDocument.body.appendChild(s);
}
assert(waitUntil(() => ends === 3), 'each fires load, got ' + ends);
assert(cw.ran === 2, 'the classic one and the module once each, got ' + cw.ran);
assert(typeof window.ran === 'undefined', "nothing ran in the page's realm");

// ---- WebGL in a frame, and after it is gone ---------------------------------
const drawn = frameOf((el) => {
    el.srcdoc = '<body style="margin:0"><canvas width=100 height=100 style="display:block"></canvas>';
});
document.body.appendChild(drawn);
assert(waitUntil(() => drawn.contentDocument.querySelector('canvas')), 'the canvas frame loads');
const gl = drawn.contentDocument.querySelector('canvas').getContext('webgl2');
assert(gl, 'a frame has WebGL');
gl.clearColor(0, 0, 1, 1);
gl.clear(gl.COLOR_BUFFER_BIT);
flush();
assert(px(drawn.capture(), 50, 50) === '0,0,255', 'it is drawn: ' + px(drawn.capture(), 50, 50));
drawn.remove();
flush();
assert(drawn.contentWindow === null, 'a frame out of the page has no window');
assert(gl.isContextLost() === true, "the frame's context is lost with it");
gl.clear(gl.COLOR_BUFFER_BIT);
assert(gl.createTexture() === null || gl.isContextLost(), 'and its calls do nothing');

console.log('iframe documents OK');
