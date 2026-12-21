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

    // A loop longer than the verifier unrolls is not checked, and is not reported as proven.
    const loopCert = ad.verify((x) => { let s = x; for (let i = 0; i < 10; i++) s = s * x; return s; });
    assert(loopCert.ok === false && loopCert.dualityProven === false && loopCert.nanSafe === false,
           `an unchecked loop must not verify: ${JSON.stringify(loopCert)}`);
    assert(loopCert.nanMethod.indexOf('not checked') === 0, `nanMethod should say why: ${loopCert.nanMethod}`);
    console.log(`  [PASS] bro.ad.verify leaves an unrolled-too-long loop unproven: ${loopCert.nanMethod}`);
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

// 6. Vector-valued array-literal return: bro.ad.jacobian (blocks [A, B]), vector jvp & vjp
{
    // Nonlinear pendulum discrete step: (x=[theta, omega], u=[torque]) -> [thetaNext, omegaNext]
    function stepPendulum(x, u) {
        const dt = 0.05;
        const th = x[0];
        const om = x[1];
        const acc = -9.81 * Math.sin(th) - 0.2 * om + u[0];
        const om1 = om + dt * acc;
        const th1 = th + dt * om1;
        return [th1, om1];
    }
    const jacFn = ad.jacobian(stepPendulum);
    const x = new Float64Array([0.4, -0.7]);
    const u = new Float64Array([1.2]);
    const jr = jacFn(x, u);
    assert(jr.rows === 2 && jr.cols === 3, `jacobian shape: ${jr.rows}x${jr.cols}`);
    const refVal = stepPendulum(x, u);
    assert(approx(jr.value[0], refVal[0], 1e-12) && approx(jr.value[1], refVal[1], 1e-12), 'vec primal');

    // Verify both A (2x2) and B (2x1) blocks against central finite differences!
    const [A, B] = jr.blocks;
    assert(A.length === 4 && B.length === 2, 'blocks [A, B] lengths');
    const eps = 1e-6;
    for (let j = 0; j < 2; j++) {
        const xp = new Float64Array(x), xm = new Float64Array(x);
        xp[j] += eps; xm[j] -= eps;
        const vp = stepPendulum(xp, u), vm = stepPendulum(xm, u);
        for (let i = 0; i < 2; i++) {
            const fd = (vp[i] - vm[i]) / (2 * eps);
            assert(approx(A[i * 2 + j], fd, 1e-6), `A[${i},${j}]: ${A[i * 2 + j]} vs ${fd}`);
        }
    }
    {
        const vp = stepPendulum(x, [u[0] + eps]), vm = stepPendulum(x, [u[0] - eps]);
        for (let i = 0; i < 2; i++) {
            const fd = (vp[i] - vm[i]) / (2 * eps);
            assert(approx(B[i], fd, 1e-6), `B[${i}]: ${B[i]} vs ${fd}`);
        }
    }

    // Vector JVP and VJP duality check <J*v, w> == <v, J^T*w>
    const vjvp = ad.jvp(stepPendulum);
    const vvjp = ad.vjp(stepPendulum);
    const vx = new Float64Array([0.3, -0.5]), vu = new Float64Array([0.8]);
    const w = new Float64Array([1.4, -0.9]);
    const jv = vjvp([x, u], [vx, vu]).tangent;
    const [gx, gu] = vvjp(x, u).pullback(w);
    const lhs = jv[0] * w[0] + jv[1] * w[1];
    const rhs = vx[0] * gx[0] + vx[1] * gx[1] + vu[0] * gu[0];
    assert(approx(lhs, rhs, 1e-10), `vec JVP/VJP duality: ${lhs} vs ${rhs}`);
    console.log('  [PASS] vector-valued JS AD: jacobian [A, B], vector jvp & vjp');
}

// 7. Dynamic-length explicit output buffer ('out:f64[]') with loop
{
    function elemMap(x, out) {
        for (let i = 0; i < x.length; i++) {
            out[i] = Math.sin(x[i]) + 0.5 * x[i] * x[i];
        }
    }
    const jacFn = ad.jacobian(elemMap, { paramKinds: ['f64[]', 'out:f64[]'] });
    const x = new Float64Array([0.2, -0.5, 1.1]);
    const out = new Float64Array(3);
    const jr = jacFn(x, out);
    assert(jr.rows === 3 && jr.cols === 3, 'out:f64[] jac shape');
    for (let i = 0; i < 3; i++) {
        const expVal = Math.sin(x[i]) + 0.5 * x[i] * x[i];
        const expDiag = Math.cos(x[i]) + x[i];
        assert(approx(out[i], expVal, 1e-12), `out[${i}]`);
        for (let j = 0; j < 3; j++) {
            assert(approx(jr.jacobian[i * 3 + j], i === j ? expDiag : 0.0, 1e-10), `J[${i},${j}]`);
        }
    }
    console.log('  [PASS] dynamic-length out:f64[] buffer AD jacobian');
}

// 8. Exact full Hessian (bro.ad.hessian) on coupled 3D function
{
    function coupled(x) {
        const a = x[0], b = x[1], c = x[2];
        return a * a * b + Math.sin(b * c) + 0.5 * c * c * a;
    }
    const hessFn = ad.hessian(coupled);
    const x = new Float64Array([1.3, -0.4, 0.8]);
    const hr = hessFn(x);
    assert(hr.dim === 3 && hr.hessian.length === 9, 'hessian dim 3x3');
    // Analytical Hessian:
    // f = a^2 b + sin(b c) + 0.5 c^2 a
    // H_aa = 2b, H_ab = 2a, H_ac = c
    // H_bb = -c^2 sin(bc), H_bc = cos(bc) - b c sin(bc)
    // H_cc = -b^2 sin(bc) + a
    const a = x[0], b = x[1], c = x[2];
    const s = Math.sin(b * c), co = Math.cos(b * c);
    const Hexp = [
        2 * b, 2 * a, c,
        2 * a, -c * c * s, co - b * c * s,
        c, co - b * c * s, -b * b * s + a,
    ];
    for (let i = 0; i < 9; i++) {
        assert(approx(hr.hessian[i], Hexp[i], 1e-10), `H[${i}]: ${hr.hessian[i]} vs ${Hexp[i]}`);
    }
    console.log('  [PASS] bro.ad.hessian exact 3x3 coupled Hessian');
}

// 9. Reusable bro.ad.compile handle + zero-marshaling batchValueAndGrad
{
    const compiled = ad.compile((x) => {
        let s = 0;
        for (let i = 0; i < x.length; i++) s += x[i] * x[i] * x[i] - 2 * x[i];
        return s;
    }, { paramKinds: ['f64[]'] });
    const B = 256, D = 4;
    const flat = new Float64Array(B * D);
    for (let i = 0; i < flat.length; i++) flat[i] = ((i % 17) - 8) * 0.25;
    const br = compiled.batchValueAndGrad(flat, B, D);
    assert(br.values.length === B && br.grads.length === B * D, 'batch shapes');
    for (let b = 0; b < B; b++) {
        let expV = 0;
        for (let d = 0; d < D; d++) {
            const v = flat[b * D + d];
            expV += v * v * v - 2 * v;
            assert(approx(br.grads[b * D + d], 3 * v * v - 2, 1e-10), `batch grad[${b},${d}]`);
        }
        assert(approx(br.values[b], expV, 1e-10), `batch val[${b}]`);
    }
    console.log(`  [PASS] bro.ad.compile + batchValueAndGrad (${B}x${D})`);
}

console.log('test_js_autodiff OK');
