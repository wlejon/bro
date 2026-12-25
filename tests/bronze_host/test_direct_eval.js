// eval called by name sees the names around the call, in a driver script, a
// classic script of the page and a worker (bronze: parse/with_scope.h).
const top1 = 40;
assert(eval('top1 + 2') === 42, 'a name of this unit');
assert((function (a) { const b = 2; return eval('a * b + top1'); })(3) === 46, 'names of a function');
assert((function () { eval('var made = 5'); return made; })() === 5, 'a var it declares');
assert(typeof made === 'undefined', 'which goes no further');
assert({ v: 1, m() { return eval('this.v'); } }.m() === 1, 'this');
assert((0, eval)('typeof top1') === 'undefined', 'an indirect one sees the globals');
(0, eval)('var fromIndirect = 3; function indirectFunction() { return fromIndirect; }');
assert(globalThis.fromIndirect === 3 && indirectFunction() === 3, 'and declares there');

// A text that only reads is answered without a compile, but not where a name
// around the call is meant.
globalThis.directEvalBox = { v: 'global' };
assert((function () { const directEvalBox = { v: 'local' }; return eval('directEvalBox.v'); })() === 'local', 'a local of a global\'s name');

function classic(text) {
    const script = document.createElement('script');
    script.textContent = text;
    document.body.appendChild(script);
    script.remove();
}
classic(`
    let classicLet = 1;
    function shouldBe(_a, _b) { return eval(_a) === eval(_b); }
    function local() { const gl = { ONE: 1 }; return eval('gl.ONE') + eval('classicLet'); }
    window.classicResult = [shouldBe('classicLet', '1'), local()];
    eval('var classicVar = 7; let stays = 1');
    eval('classicLet = 9');
    window.classicAfter = [classicLet, window.classicVar, typeof stays, delete window.classicVar];
`);
assert(String(classicResult) === 'true,2', `a classic script: ${classicResult}`);
assert(String(classicAfter) === '9,7,undefined,true', `its top level: ${classicAfter}`);

// It is no checkpoint for promise jobs.
const order = [];
Promise.resolve().then(() => order.push('job'));
eval('order.push("eval")');
order.push('after');
assert(order.join() === 'eval,after', `jobs wait: ${order}`);

const source = 'onmessage = (e) => { const twice = 2; postMessage(eval("e.data * twice")); };';
const worker = new Worker(URL.createObjectURL(new Blob([source], { type: 'text/javascript' })));
let answer = null;
worker.onmessage = (e) => { answer = e.data; };
worker.postMessage(21);
assert(waitUntil(() => answer !== null), 'the worker answers');
assert(answer === 42, `a worker: ${answer}`);
worker.terminate();
