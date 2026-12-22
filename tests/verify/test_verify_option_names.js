// bro.verify never skips a check it was asked for without saying so: a misspelled option, and an
// invariant, action or formal spec it can't run, are errors that name what is wrong.

function refuses(what, want, fn) {
    let msg = 'did not throw';
    try { fn(); } catch (e) { msg = e instanceof TypeError ? e.message : `not a TypeError: ${e}`; }
    assert(msg.includes(want), `${what}: ${msg}`);
}
const V = bro.verify;
const option = (what, key, fn) => refuses(what, `no option '${key}'`, fn);

option('run', 'invariant', () => V.run({ invariant: [() => true] }));
option('state', 'minContrst', () => V.state({ minContrst: 7 }));
option('an invariant', 'fn', () => V.state({ invariants: [{ name: 'a', fn: () => true }] }));
option('an action', 'when', () => V.state({ actions: [{ name: 'a', run() {}, when: () => true }] }));
option('a formal spec', 'bound', () => V.formal({ fn: (x) => x >= 0, bound: { x: [0, 1] } }));
option('formal', 'min', () => V.formal((x) => x * x >= 0, { min: 0 }));
option('synthesizeInputs', 'paths', () => V.synthesizeInputs((x) => x > 3, { paths: 2 }));
option('proveLayout', 'maxLines', () => V.proveLayout(document.body, { maxLines: 1 }));
option('repairLayout', 'iters', () => V.repairLayout(document.body, { iters: 1 }));

refuses('an invariant with no check', 'invariants[1]: check must be a function',
    () => V.state({ invariants: [() => true, { name: 'b' }] }));
refuses('an invariant that is a string', 'invariants[0]', () => V.state({ invariants: ['total >= 0'] }));
refuses('an action with no run', 'actions[0]: run must be a function', () => V.state({ actions: [{ name: 'a' }] }));
refuses('a formal spec with no fn', 'bro.verify.state formal', () => V.state({ formal: [{ name: 'a' }] }));

// What each documents goes through, and the checks asked for are made.
let asked = 0;
const st = V.state({
    eye: true, scene: false, a11y: true, themes: false, ear: false, runtime: true,
    minContrast: 4.5, minApca: 45, minUiContrast: 3, minHitTarget: 24,
    extractState: () => ({ total: -1 }),
    invariants: [{ name: 'total is not negative', severity: 'error', check: (s) => { asked++; return s.total >= 0; } }],
});
assert(asked === 1 && st.issues.some((i) => i.message.includes('total is not negative')),
    `the invariant was asked ${asked} times: ${JSON.stringify(st.issues.map((i) => i.message))}`);

const proof = V.formal({ name: 'square', fn: (x) => x * x >= 0, bounds: { x: [-100, 100] }, maxPaths: 8 });
assert(proof.ok && proof.proofs[0].status === 'PROVEN', `square: ${JSON.stringify(proof.proofs)}`);

const rep = V.run({ strategy: 'bfs', maxSteps: 1, maxStates: 2, budgetMs: 2000, shrink: false,
    formal: { name: 'over', fn: (x) => x < 50, bounds: { x: [0, 100] } } });
assert(rep.formalProofs.length === 1 && rep.formalProofs[0].status === 'COUNTEREXAMPLE', `one spec, not in an array: ${JSON.stringify(rep.formalProofs)}`);

console.log('[OK] test_verify_option_names');
