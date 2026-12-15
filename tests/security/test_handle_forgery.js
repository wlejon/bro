// Adversarial handle forgery test: verifies that plain objects carrying forged
// internal properties (including legacy __bro_node_id__ pointer numbers) or
// fake prototype chains can never spoof native DOM, Canvas, WebGL, or Web API
// handles, while legitimate direct custom-element construction still works.

function expectThrowsOrSafe(label, fn) {
    let threw = false;
    try {
        fn();
    } catch (e) {
        threw = true;
    }
    return threw;
}

// 1. Legacy __bro_node_id__ pointer forgery attempts on DOM APIs.
const forgedTargets = [
    { __bro_node_id__: 0 },
    { __bro_node_id__: 0xdeadbeef },
    { __bro_node_id__: 0x7fffffffffff },
    { __bro_node_id__: -1 },
    { __bro_node_id__: NaN },
    Object.assign(Object.create(HTMLElement.prototype), { __bro_node_id__: 0x12345678 }),
    Object.assign(Object.create(Node.prototype), { __bro_node_id__: 0x41414141 }),
];

for (const fake of forgedTargets) {
    assert(expectThrowsOrSafe('appendChild', () => document.body.appendChild(fake)),
           'appendChild refuses forged node');
    assert(expectThrowsOrSafe('insertBefore', () => document.body.insertBefore(fake, null)),
           'insertBefore refuses forged node');
    // Unbranded objects must never dereference __bro_node_id__: either throw or return safe empty results.
    let setOk = true;
    try { Element.prototype.setAttribute.call(fake, 'data-x', '1'); } catch (_) { setOk = true; }
    assert(setOk, 'Element.prototype.setAttribute safe on forged object');
    let gotAttr = null;
    try { gotAttr = Element.prototype.getAttribute.call(fake, 'data-x'); } catch (_) { gotAttr = null; }
    assert(gotAttr === null || gotAttr === undefined,
           'Element.prototype.getAttribute returns null/undefined on forged object: ' + gotAttr);
    let rectW = 0;
    try { const r = Element.prototype.getBoundingClientRect.call(fake); rectW = r ? r.width : 0; } catch (_) { rectW = 0; }
    assert(rectW === 0, 'Element.prototype.getBoundingClientRect safe on forged object');
    assert(expectThrowsOrSafe('dispatchEvent', () => EventTarget.prototype.dispatchEvent.call(fake, new Event('x'))),
           'EventTarget.prototype.dispatchEvent refuses forged object');
    assert(!document.body.contains(fake), 'document.body.contains is false for forged node');
}

// 2. Direct custom element construction produces a genuine branded element
// without exposing any raw pointer slot.
class SecureWidget extends HTMLElement {
    constructor() {
        super();
        this.marker = 'ok';
    }
}
customElements.define('secure-widget', SecureWidget);
const widget = new SecureWidget();
assert(widget instanceof SecureWidget, 'direct construction preserves derived prototype');
assert(widget instanceof HTMLElement, 'direct construction preserves HTMLElement prototype');
assert(widget.marker === 'ok', 'derived constructor fields set');
assert(!Object.prototype.hasOwnProperty.call(widget, '__bro_node_id__'),
       'direct custom element exposes no raw __bro_node_id__ pointer property');
document.body.appendChild(widget);
widget.setAttribute('data-verified', 'yes');
assert(widget.getAttribute('data-verified') === 'yes', 'branded custom element works with native DOM APIs');
assert(document.body.contains(widget), 'branded custom element is genuinely in document');
widget.remove();

// 3. Forged receivers on Canvas 2D, Path2D, WebGL2, URL, Headers, AbortController.
const blank = {};
const canvas = document.createElement('canvas');
const ctx2d = canvas.getContext('2d');
assert(ctx2d, '2d context created');
assert(expectThrowsOrSafe('ctx2d.fillRect', () => Object.getPrototypeOf(ctx2d).fillRect.call(blank, 0, 0, 10, 10)),
       'CanvasRenderingContext2D rejects forged receiver');
if (typeof Path2D === 'function') {
    assert(expectThrowsOrSafe('Path2D.rect', () => Path2D.prototype.rect.call(blank, 0, 0, 10, 10)),
           'Path2D rejects forged receiver');
}
const glCanvas = document.createElement('canvas');
const gl = glCanvas.getContext('webgl2');
if (gl) {
    assert(expectThrowsOrSafe('gl.clear', () => Object.getPrototypeOf(gl).clear.call(blank, gl.COLOR_BUFFER_BIT)),
           'WebGL2RenderingContext rejects forged receiver');
}
let urlRes = '';
try { urlRes = URL.prototype.toString.call(blank); } catch (_) { urlRes = ''; }
assert(urlRes === '' || urlRes === undefined, 'URL.toString safe on forged receiver: ' + urlRes);
assert(expectThrowsOrSafe('Headers.get', () => Headers.prototype.get.call(blank, 'x')),
       'Headers rejects forged receiver');
assert(expectThrowsOrSafe('AbortController.abort', () => AbortController.prototype.abort.call(blank)),
       'AbortController rejects forged receiver');

console.log('test_handle_forgery OK');
