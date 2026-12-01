// The verifier globals must never return a wrong answer: what the model does
// not have is refused by name, and the rest is answered at full fidelity.
// Every case here once came back wrong without an error (docs/solve-api.js).

function throwsWith(fn, part, label) {
    let msg = null;
    try { fn(); } catch (e) { msg = String(e && e.message); }
    assert(msg !== null, label + ': expected a throw');
    assert(msg.indexOf(part) >= 0, label + ': message "' + msg + '" lacks "' + part + '"');
}

// ---- string operations on int32 parameters ---------------------------------
{
    throwsWith(() => bro.solve((x) => String(x).length === 2),
               'function not symbolically decidable: string conversion of a number', 'String(x)');
    throwsWith(() => bro.solveWithCert((x) => String(x).length === 1 && x > 9, { min: 0, max: 100 }),
               'string conversion of a number', 'String(x) bounded');
    throwsWith(() => bro.solve((x) => `${x}`.length === 2), 'string conversion of a number', 'template');
    throwsWith(() => bro.solve((x) => ('a' + x).length === 2), 'string concatenation with a number', 'concat');
    throwsWith(() => bro.solve((x) => x.length === 3), 'parameter x is read as a string, array or object',
               'x.length');
    const lit = bro.solve((x) => ('ab' + 'c').length === x);
    assert(lit !== null && lit.x === 3, 'string literals stay modelled; got ' + (lit && lit.x));
}

// ---- free variables ---------------------------------------------------------
{
    const k = 4;
    throwsWith(() => bro.solveWithCert((x) => x === k),
               "free variable k: the function's source is analysed, not its closure", 'solve k');
    const j = 3;
    throwsWith(() => bro.prove((x) => x + j, { equivTo: (x) => x + 3 }), 'free variable j', 'prove j');
    throwsWith(() => bro.prove((x) => x + 3, { equivTo: (x) => x + j }), 'equivTo function: free variable j',
               'prove equivTo j');
    throwsWith(() => bro.fuzz((x) => x > k ? 1 : 0), 'free variable k', 'fuzz k');
    const o = bro.optimize((x) => x * k);
    assert(o.verified === false && o.summary.indexOf('free variable k') >= 0, 'optimize k: ' + o.summary);
    const s = bro.superoptimize((x) => x * k);
    assert(s.verified === false && s.summary.indexOf('free variable k') >= 0, 'superoptimize k: ' + s.summary);
    // Known globals are not free variables.
    assert(bro.solve((x) => Math.abs(x) === 3 && x < 0).x === -3, 'Math is a known global');
}

// ---- target width ------------------------------------------------------------
{
    const u = bro.solve((x) => x >>> 0, { target: 4294967295 });
    assert(u !== null && u.x === -1 && u.returnValue === 4294967295,
           'x >>> 0 reaches 2^32-1 at x = -1; got ' + JSON.stringify(u && [...u]));
    assert(bro.solve((x) => x, { target: 3000000000 }) === null, 'no int32 x equals 3e9');
    assert(bro.solve((x) => x * 2, { target: 3000000000 }).x === 1500000000, 'x * 2 reaches 3e9');
    throwsWith(() => bro.solve((x) => x, { target: 1.5 }), 'target must be', 'fractional target');
    throwsWith(() => bro.solve((x) => x, { target: 2 ** 60 }), 'target must be', 'huge target');
    assert(bro.solve((x) => x > 5, { target: true, min: 0, max: 6 }).x === 6, 'boolean target');
}

// ---- layout predicate binds parameters by name -----------------------------
{
    const spec = { container: { w: 100, h: 50 }, boxes: { a: { w: 20, h: 20 }, b: { w: 20, h: 20 } } };
    const L = bro.layout.solve(spec, (a_x, b_x) => b_x === a_x + 30);
    assert(L !== null && L.b.x === L.a.x + 30, 'b.x = a.x + 30; got ' + JSON.stringify(L && [L.a, L.b]));
    const R = bro.layout.solve(spec, (b_y, a_x) => b_y === 25 && a_x === 7);
    assert(R !== null && R.b.y === 25 && R.a.x === 7, 'order of parameters does not matter');
    throwsWith(() => bro.layout.solve(spec, (a_x, c_x) => c_x === a_x),
               "predicate parameter 'c_x' names no box variable", 'unknown box');
}

// ---- the optimize callable runs the proven code only on its domain ----------
{
    const len = bro.optimize((s) => s.length);
    assert(len('abcd') === 4, 's.length runs the original; got ' + len('abcd'));
    const gt = bro.optimize((x) => x > 3);
    assert(gt(5) === true && gt(1) === false, 'a boolean function returns booleans; got ' + gt(5));
    const abs = bro.optimize((x) => (x < 0 ? -x : x));
    assert(abs.optimized === true, 'abs optimizes: ' + abs.summary);
    assert(abs(-7) === 7, 'in the domain');
    assert(abs(-2147483648) === 2147483648, 'outside the domain runs the original; got ' + abs(-2147483648));
    assert(abs(-2.5) === 2.5, 'a non-integer runs the original; got ' + abs(-2.5));
    const half = bro.optimize((x) => x * 8 | 0);
    assert(half(5) === 40, 'optimized x * 8 | 0');
    assert(half('5') === 40, 'a string argument runs the original');
    const maybe = bro.optimize((x) => { if (x > 0) return 1; });
    assert(maybe(-1) === undefined, 'a missing return is undefined; got ' + maybe(-1));
}

// ---- prove: the result kind is part of equivalence --------------------------
{
    const p = bro.prove((x) => x > 3, { equivTo: (x) => (x > 3 ? 1 : 0), synthesizeTests: false });
    assert(p.equivalent === false && p.verified === false, 'boolean vs number is not equivalent');
    assert(p.equivalenceDetail.indexOf('boolean') >= 0, 'detail names the kinds: ' + p.equivalenceDetail);
    const q = bro.prove((x) => x > 3, { equivTo: (x) => !(x <= 3), synthesizeTests: false });
    assert(q.equivalent === true, 'two boolean forms stay equivalent: ' + q.equivalenceDetail);
}

// ---- prove: sha256 is SHA-256 -------------------------------------------------
{
    // SHA-256 of the normalized source 'export function __prove_target(x) { return (x); }'.
    const h = bro.prove((x) => x, { synthesizeTests: false });
    assert(h.sha256 === '507fcda25982aa10bd6d53813e42c0f47f54faa42b6582adae883567896e658a',
           'sha256 of the normalized source; got ' + h.sha256);
    assert(h.proofHash === h.sha256, 'proofHash is the same digest');
}

// ---- solveAll: says why it stopped, throws like solve -------------------------
{
    const odd = bro.solveAll((x) => (x & 1) === 1, 10, { min: 1, max: 4 });
    assert(odd.length === 2 && odd.status === 'complete' && odd.complete === true,
           'every odd value in [1, 4], complete; got ' + odd.length + ' ' + odd.status);
    const some = bro.solveAll((x) => x > 0, 3);
    assert(some.length === 3 && some.status === 'limit' && some.complete === false,
           'three of many is the limit; got ' + some.status);
    const sq = bro.solveAll((x) => x * x < 10, 20, { min: -100, max: 100 });
    assert(sq.length === 7 && sq.complete, 'x * x < 10 in [-100, 100] has 7; got ' + sq.length);
    let threw = '';
    try { bro.solveAll((x) => String(x).length === 2); } catch (e) { threw = String(e); }
    assert(threw.indexOf('bro.solveAll') >= 0, 'an unmodellable function throws; got ' + threw);
    let bad = '';
    try { bro.solve((x) => x > 0, { maxConflicts: 0 }); } catch (e) { bad = String(e); }
    assert(bad.indexOf('maxConflicts') >= 0, 'a zero budget is refused; got ' + bad);
}

// ---- minimize: the least magnitude, not the least of a list -------------------
{
    const r = bro.solve((x) => x > 10 && x % 7 === 3, { minimize: true });
    assert(r && r[0] === 17, 'least x > 10 with x % 7 === 3 is 17; got ' + (r && r[0]));
    const n = bro.solve((x) => x < -500, { minimize: true });
    assert(n && n[0] === -501, 'least magnitude below -500 is -501; got ' + (n && n[0]));
}

// ---- methods: a method's toString() is its definition, not a function --------
{
    class V { dbl(x) { return x * 2; } }
    const c = bro.prove(V.prototype.dbl, { equivTo: (x) => x + x });
    assert(c.equivalent === true, 'a class method is proved; got ' + c.equivalenceDetail);
    const o = { get(a) { return 100 / a; } };   // a method named get, not a getter
    assert(bro.prove(o.get).safe === false, 'a method named get keeps its division by a');
    const g = { get half() { return 6 / 2; } };
    assert(bro.prove(Object.getOwnPropertyDescriptor(g, 'half').get).status === 'VERIFIED', 'a getter is proved');
    const s = { async f(x) { return x + 1; } };
    assert(typeof bro.prove(s.f).status === 'string', 'an async method parses');
}

// ---- a float counterexample is numbers, not a double's bits -------------------
{
    const r = bro.prove((x) => x / 3, { equivTo: (x) => x * (1 / 3) });
    assert(r.equivalent === false && r.counterexample, 'x / 3 and x * (1 / 3) differ');
    const x = r.counterexample.args[0];
    assert(Number.isFinite(x) && Math.abs(x) < 1e300, 'the argument is a double; got ' + x);
    assert(r.counterexample.expectedOutput === x / 3, 'expected is x / 3; got ' + r.counterexample.expectedOutput);
    assert(r.counterexample.actualOutput === x * (1 / 3), 'actual is x * (1 / 3); got ' + r.counterexample.actualOutput);

    // optimize works over int32 only: a float reference is refused, not
    // compared (so it never returns a float counterexample).
    const o = bro.optimize((x) => x / 3, { candidates: [(x) => x * (1 / 3)] });
    assert(o.verified === false && o.summary.indexOf('non-integer floating-point division') >= 0,
           'optimize refuses a float reference; got ' + o.summary);
}

// ---- `this`: the receiver's fields are inputs, and aliasing is checked ---------
{
    const a = { half() { return this.n / 2; } };
    const same = bro.prove(a.half, { equivTo: function () { return this.n * 0.5; } });
    assert(same.equivalent === true, 'this.n / 2 is this.n * 0.5; got ' + same.equivalenceDetail);

    const diff = bro.prove(a.half, { equivTo: function () { return this.n * 3; } });
    assert(diff.equivalent === false && diff.counterexample, 'this.n / 2 is not this.n * 3');
    const at = diff.counterexample.params.indexOf('this.n');
    assert(at >= 0, 'the counterexample names this.n; got ' + JSON.stringify(diff.counterexample.params));
    const n = diff.counterexample.args[at];
    assert(diff.counterexample.expectedOutput === n / 2 && diff.counterexample.actualOutput === n * 3,
           'the outputs are those of this.n = ' + n);

    // Differs only when v is this.
    const b = { setGet(v) { this.x = 1; v.x = 2; return this.x; } };
    const alias = bro.prove(b.setGet, { equivTo: function (v) { this.x = 1; v.x = 2; return 1; } });
    assert(alias.equivalent === false && alias.counterexample, 'setGet differs when v is this');
    assert(JSON.stringify(alias.counterexample.sameObjectAs) === '["this"]',
           'the counterexample says v is this; got ' + JSON.stringify(alias.counterexample.sameObjectAs));
    assert(alias.counterexample.expectedOutput === 2 && alias.counterexample.actualOutput === 1, 'old 2, new 1');

    const c = { inv() { return (100 / this.n) | 0; } };
    assert(bro.prove(c.inv).safe === false, 'a division by this.n is a hazard');

    // v may be the object in this.p; the counterexample names that aliasing.
    const d = { nested(v) { this.p.x = 1; v.x = 2; return this.p.x; } };
    const nested = bro.prove(d.nested, { equivTo: function (v) { this.p.x = 1; v.x = 2; return 1; } });
    assert(nested.equivalent === false && nested.counterexample, 'nested differs when v is this.p');
    assert(JSON.stringify(nested.counterexample.sameObjects) === '[["v","this.p"]]',
           'v and this.p are one object; got ' + JSON.stringify(nested.counterexample.sameObjects));
    assert(nested.counterexample.sameObjectAs[0] === 'this.p', 'v is this.p');

    // A returned object is 'object', not a number.
    const e = { self() { return this; } };
    const self = bro.prove(e.self, { equivTo: function () { return 0; } });
    assert(self.equivalent === false && self.counterexample.expectedOutput === 'object',
           'return this is an object; got ' + (self.counterexample && self.counterexample.expectedOutput));
}

// ---- a class's method, with its other methods in view -----------------------
{
    class A { w() { return this.b - this.a; } area() { return this.w() * this.w(); } }
    class B { w() { return this.b - this.a; } area() { const k = this.w(); return k * k; } }
    class C { w() { return this.a - this.b; } area() { const k = this.w(); return k + k; } }
    const same = bro.prove(A, { method: 'area', equivTo: B, synthesizeTests: false });
    assert(same.equivalent === true, 'A.area is B.area; got ' + same.equivalenceDetail);
    const diff = bro.prove(A, { method: 'area', equivTo: C, synthesizeTests: false });
    assert(diff.equivalent === false && diff.counterexample, 'A.area is not C.area');
    throwsWith(() => bro.prove((x) => x, { method: 'area' }), 'not a class', 'method on a function');
    throwsWith(() => bro.prove(A, { method: 'nope' }), 'no method of that name', 'a method the class lacks');
}

// ---- calls outside the module: the same calls are the same, nothing else ---
{
    const same = bro.prove(function (v) { v.update(1); return v.ready ? 1 : 0; },
                           { equivTo: function (v) { v.update(1); return v.ready ? 1 : 0; }, synthesizeTests: false });
    assert(same.equivalent === true && same.equivalenceDetail.indexOf('calls outside the module') >= 0,
           'the same call: proven, the assumption named; got ' + same.equivalenceDetail);
    const order = bro.prove(function (v) { v.a(); v.b(); return 1; },
                            { equivTo: function (v) { v.b(); v.a(); return 1; }, synthesizeTests: false });
    assert(order.equivalent === false, 'calls in another order: not proven');
    const used = bro.prove(function (v) { return v.get() + 1; },
                           { equivTo: function (v) { return 1 + v.get(); }, synthesizeTests: false });
    assert(used.equivalent === false, 'a call result used as a number: undecided; got ' + used.equivalenceDetail);
    const sym = bro.prove(function (v) { return v.get() === 5 ? 1 : 0; },
                          { equivTo: function (v) { return 5 === v.get() ? 1 : 0; }, synthesizeTests: false });
    assert(sym.equivalent === true, 'r === 5 is 5 === r; got ' + sym.equivalenceDetail);
    const loose = bro.prove(function (v) { return v.get() == 0 ? 1 : 0; },
                            { equivTo: function (v) { return v.get() === 0 ? 1 : 0; }, synthesizeTests: false });
    assert(loose.equivalent === false, 'r == 0 is not r === 0');
}

// typeof, null, booleans under === and kinds kept in a field or a variable.
{
    const differ = (f, g, why) => {
        const r = bro.prove(f, { equivTo: g, synthesizeTests: false });
        assert(r.equivalent === false, why + '; got ' + r.equivalenceDetail);
    };
    differ(function (a, b) { return typeof (a < b) === 'boolean' ? 1 : 2; }, function (a, b) { return 2; },
           'typeof a comparison is boolean');
    differ(function (a) { return null === undefined ? 1 : 2; }, function (a) { return 1; }, 'null is not undefined');
    differ(function (a) { return true === 1 ? 1 : 2; }, function (a) { return 1; }, 'true is not 1');
    differ(function (a) { const o = { x: a > 0 }; return o.x === true ? 1 : 2; }, function (a) { return 2; },
           'a boolean kept in a field');
    differ(function (a) { let f = 0; const g = () => { f = a; }; g(); return f; },
           function (a) { let f = 0; const g = () => { f = a; }; g(); return 0; }, 'what a closure wrote');
    differ(function (a) { return typeof a === 'number' ? 1 : 0; }, function (a) { return 1; },
           'a parameter may be an object');
    const same = bro.prove(function (a) { switch (typeof a) { case 'number': return 1; case 'object': return 2; default: return 3; } },
                           { equivTo: function (a) { return typeof a === 'number' ? 1 : (typeof a === 'object' ? 2 : 3); },
                             synthesizeTests: false });
    assert(same.equivalent === true, 'switch on typeof is the same tests; got ' + same.equivalenceDetail);
    // An argument keeps its type into a call; a parameter tested for
    // undefined or null may be one, and the counterexample says which.
    differ(function (x) { function g(a) { return a === 1; } return g(x > 2); },
           function (x) { function g(a) { return a === 1; } return g(x > 2 ? 1 : 0); }, 'a boolean argument');
    const step = bro.prove(function (dt) { if (dt === undefined) throw new TypeError('dt'); return dt * 2; },
                           { equivTo: function (dt) { return (dt === undefined ? 0 : dt) * 2; }, synthesizeTests: false });
    assert(step.equivalent === false && step.counterexample, 'dt may be undefined; got ' + step.equivalenceDetail);
    assert(step.counterexample.args.length === 1 && step.counterexample.args[0] === undefined,
           'the counterexample passes undefined; got ' + JSON.stringify(step.counterexample.args));
    const nul = bro.prove(function (x) { return x === undefined ? 0 : x; },
                          { equivTo: function (x) { return x == null ? 0 : x; }, synthesizeTests: false });
    assert(nul.equivalent === false && nul.counterexample && nul.counterexample.args[0] === null,
           'x may be null; got ' + nul.equivalenceDetail);
    const dflt = bro.prove(function (x, y) { return (x ?? 3) + y; },
                           { equivTo: function (x, y) { return (x === null || x === undefined ? 3 : x) + y; },
                             synthesizeTests: false });
    assert(dflt.equivalent === true, '?? is the two tests; got ' + dflt.equivalenceDetail);
}

// ---- products past 2^53 are compared as the doubles JS computes -------------
{
    const p = bro.prove((x, y) => x * x + y * y, { equivTo: (x, y) => y * y + x * x, synthesizeTests: false });
    assert(p.equivalent === true, 'x*x+y*y commutes; got ' + p.equivalenceDetail);
    const q = bro.prove((a, b, c) => (a * a + b * b) + c * c,
                        { equivTo: (a, b, c) => a * a + (b * b + c * c), synthesizeTests: false });
    assert(q.equivalent === false && q.counterexample, 'sums past 2^53 round by order; got ' + q.equivalenceDetail);
}

// ---- a round trip encode never completes is not proven ----------------------
{
    const r = bro.prove((x) => { throw new Error('host-only'); }, { roundTripWith: (y) => undefined });
    assert(r.roundTripProven === false, 'encode throws on every x: not proven; got ' + r.roundTripDetail);
}
