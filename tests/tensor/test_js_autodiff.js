// Native Differentiable JavaScript (`bro.ad`: Bronze AST -> Brass MIR AD -> KernelJit + SMT Verify)
const ad = bro.ad;
assert(ad && ad.available === true, 'bro.ad available');

function approx(a, b, tol = 1e-5) {
    return Number.isFinite(a) && Number.isFinite(b) &&
           Math.abs(a - b) <= tol * (1 + Math.max(Math.abs(a), Math.abs(b)));
}

// 1. Scalar transcendental + branching arrow & function: grad, valueAndGrad, jvp, vjp, hvp
{
    function polyTrig(x, y) {
        const s = Math.sin(x * y);
        if (x > 0) {
            return s + x * x * y + Math.exp(0.3 * y);
        }
        return s - x * y * y;
    }
    const vg = ad.valueAndGrad(polyTrig);
    const jvp = ad.jvp(polyTrig);
    const vjp = ad.vjp(polyTrig);
    const hvp = ad.hvp(polyTrig);

    const x = 1.2, y = -0.6;
    const { value, grad } = vg(x, y);
    assert(approx(value, polyTrig(x, y), 1e-12), `primal mismatch: ${value}`);
    const eps = 1e-6;
    const fdx = (polyTrig(x + eps, y) - polyTrig(x - eps, y)) / (2 * eps);
    const fdy = (polyTrig(x, y + eps) - polyTrig(x, y - eps)) / (2 * eps);
    assert(approx(grad[0], fdx, 1e-5), `dx: ${grad[0]} vs ${fdx}`);
    assert(approx(grad[1], fdy, 1e-5), `dy: ${grad[1]} vs ${fdy}`);

    // JVP dot-product identity
    const vx = 0.7, vy = -1.3;
    const jr = jvp([x, y], [vx, vy]);
    assert(approx(jr.tangent, grad[0] * vx + grad[1] * vy, 1e-10), 'JVP dot identity');

    // VJP pullback with custom seed
    const vr = vjp(x, y);
    const pb = vr.pullback(2.5);
    assert(approx(pb[0], 2.5 * grad[0], 1e-10) && approx(pb[1], 2.5 * grad[1], 1e-10), 'VJP seed');

    // Exact 2nd-order HVP (JVP-over-VJP) vs FD of grad!
    const hv = hvp([x, y], [vx, vy]);
    const gPlus = vg(x + eps * vx, y + eps * vy).grad;
    const gMinus = vg(x - eps * vx, y - eps * vy).grad;
    assert(approx(hv[0], (gPlus[0] - gMinus[0]) / (2 * eps), 1e-4), `hvp[0]: ${hv[0]}`);
    assert(approx(hv[1], (gPlus[1] - gMinus[1]) / (2 * eps), 1e-4), `hvp[1]: ${hv[1]}`);
    console.log('  [PASS] scalar + branching + Math.* grad/jvp/vjp/hvp');
}

// 2. Formal SMT/algebraic verification certificate directly on a JS function!
{
    const cert = ad.verify((x, y) => (x > 0 ? x * x * y + 2 * y : x * y - y * y), { exportSmt2: true });
    assert(cert.ok === true, `verify failed: ${cert.diagnostic}`);
    assert(cert.dualityProven === true, 'dualityProven');
    assert(cert.nanSafe === true, 'nanSafe');
    assert(cert.smt2.length > 20, 'exported SMT2');
    console.log(`  [PASS] bro.ad.verify: duality=${cert.dualityMethod} nan=${cert.nanMethod}`);
}

// 3. Revolve binomial checkpointing on a 1,500-iteration dynamic JS `for` loop!
{
    function longSim(x, steps) {
        let s = x;
        for (let i = 0; i < steps; i++) {
            s = 0.99 * s + 0.005 * x * x;
        }
        return s;
    }
    const gSim = ad.grad(longSim, {
        paramKinds: ['f64', 'i32'],
        checkpointSlots: 16,
        checkpointSegLen: 16,
    });
    const x = 1.6, steps = 1500;
    const p = Math.pow(0.99, steps);
    const expected = p + (1 - p) * x;
    const got = gSim(x, steps);
    assert(approx(got, expected, 1e-7), `revolve 1500-iter JS loop: ${got} vs ${expected}`);
    console.log(`  [PASS] 1500-iter dynamic JS loop with Revolve checkpointing: ${got.toFixed(6)}`);
}

// 4. Float64Array buffer input + interprocedural nested helper function!
{
    function weightedEnergy(w, x) {
        function quad(a, b) {
            return a * b * b + 0.25 * a * a;
        }
        let sum = 0;
        for (let i = 0; i < w.length; i++) {
            sum += quad(w[i], x[i]);
        }
        return sum;
    }
    const gEnergy = ad.grad(weightedEnergy);
    const w = new Float64Array([0.5, -1.2, 0.8, 2.0]);
    const x = new Float64Array([1.0, 0.7, -0.4, 1.5]);
    const [dw, dx] = gEnergy(w, x);
    assert(dw instanceof Float64Array && dw.length === 4, 'dw is Float64Array(4)');
    assert(dx instanceof Float64Array && dx.length === 4, 'dx is Float64Array(4)');
    for (let i = 0; i < 4; i++) {
        // d/dw = x^2 + 0.5*w, d/dx = 2*w*x
        assert(approx(dw[i], x[i] * x[i] + 0.5 * w[i], 1e-10), `dw[${i}]`);
        assert(approx(dx[i], 2 * w[i] * x[i], 1e-10), `dx[${i}]`);
    }
    console.log('  [PASS] Float64Array + nested interprocedural JS helper grad');
}

// 5. Gradient-descent optimization of a plain JS spring-damper trajectory controller!
{
    function springLoss(k, c) {
        let pos = 0.0;
        let vel = 1.0;
        const dt = 0.05;
        for (let step = 0; step < 60; step++) {
            const acc = -k * (pos - 1.0) - c * vel;
            vel = vel + dt * acc;
            pos = pos + dt * vel;
        }
        const dp = pos - 1.0;
        return dp * dp + vel * vel;
    }
    const vg = ad.valueAndGrad(springLoss);
    let k = 1.0, c = 0.2;
    const loss0 = vg(k, c).value;
    for (let it = 0; it < 40; it++) {
        const { grad } = vg(k, c);
        k -= 0.8 * grad[0];
        c -= 0.8 * grad[1];
    }
    const lossEnd = vg(k, c).value;
    assert(lossEnd < loss0 * 0.05, `spring optimization did not converge: ${loss0} -> ${lossEnd}`);
    console.log(`  [PASS] JS spring-damper control optimization: loss ${loss0.toFixed(4)} -> ${lossEnd.toFixed(6)} (k=${k.toFixed(2)}, c=${c.toFixed(2)})`);
}

console.log('test_js_autodiff OK');
