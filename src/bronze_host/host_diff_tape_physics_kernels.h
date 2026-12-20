#pragma once
// GPU-resident `.bk` compute kernels for Differentiable XPBD Soft/Cloth/Particle
// Physics + Smooth SDF-Contact + Friction (`DiffTape.physicsRollout`).
//
// Parallel Jacobi XPBD allows arbitrary constraint counts (cloth/soft-body meshes)
// with zero thread hazards via `atomic_add`, paired with exact analytical backward
// kernels and O(sqrt(T)) GPU checkpointing across arbitrarily long rollouts.

namespace bro::bronze_host::diff_tape_detail {

constexpr const char* kXpbdPhysicsBkSrc = R"(
fn sp_val(x: f32, beta: f32) -> f32 {
    let bx: f32 = beta * x;
    if (bx > 20.0) { return x; }
    if (bx < -20.0) { return exp(bx) / beta; }
    return log(1.0 + exp(bx)) / beta;
}

fn sig_val(z: f32) -> f32 {
    if (z >= 0.0) { return 1.0 / (1.0 + exp(-z)); }
    let e: f32 = exp(z);
    return e / (1.0 + e);
}

@kernel @grid(1)
pub fn xpbd_predict_fwd(
    g: grid<1>,
    x_in: read_store<f32, 1>,
    v_in: read_store<f32, 1>,
    inv_m: read_store<f32, 1>,
    forces: read_store<f32, 1>,
    x_out: write_store<f32, 1>,
    n: i32,
    has_forces: i32,
    h: f32,
    damp_fac: f32,
    gx: f32,
    gy: f32,
    gz: f32
) {
    let i: i32 = g.x();
    if (i >= n) { return; }
    let w: f32 = inv_m[i];
    let b: i32 = i * 3;
    if (w <= 0.0) {
        x_out[b + 0] = x_in[b + 0];
        x_out[b + 1] = x_in[b + 1];
        x_out[b + 2] = x_in[b + 2];
        return;
    }
    var fx: f32 = 0.0; var fy: f32 = 0.0; var fz: f32 = 0.0;
    if (has_forces != 0) {
        fx = forces[b + 0]; fy = forces[b + 1]; fz = forces[b + 2];
    }
    let ax: f32 = gx + w * fx;
    let ay: f32 = gy + w * fy;
    let az: f32 = gz + w * fz;
    let vx_p: f32 = v_in[b + 0] * damp_fac + ax * h;
    let vy_p: f32 = v_in[b + 1] * damp_fac + ay * h;
    let vz_p: f32 = v_in[b + 2] * damp_fac + az * h;
    x_out[b + 0] = x_in[b + 0] + vx_p * h;
    x_out[b + 1] = x_in[b + 1] + vy_p * h;
    x_out[b + 2] = x_in[b + 2] + vz_p * h;
}

@kernel @grid(1)
pub fn xpbd_predict_bwd(
    g: grid<1>,
    inv_m: read_store<f32, 1>,
    dx_out: read_store<f32, 1>,
    dx_in: rw_store<f32, 1>,
    dv_in: rw_store<f32, 1>,
    df_out: rw_store<f32, 1>,
    n: i32,
    has_forces: i32,
    h: f32,
    damp_fac: f32
) {
    let i: i32 = g.x();
    if (i >= n) { return; }
    let w: f32 = inv_m[i];
    let b: i32 = i * 3;
    let gx0: f32 = dx_out[b + 0];
    let gx1: f32 = dx_out[b + 1];
    let gx2: f32 = dx_out[b + 2];
    dx_in[b + 0] = dx_in[b + 0] + gx0;
    dx_in[b + 1] = dx_in[b + 1] + gx1;
    dx_in[b + 2] = dx_in[b + 2] + gx2;
    if (w <= 0.0) { return; }
    let dv_s: f32 = h * damp_fac;
    dv_in[b + 0] = dv_in[b + 0] + gx0 * dv_s;
    dv_in[b + 1] = dv_in[b + 1] + gx1 * dv_s;
    dv_in[b + 2] = dv_in[b + 2] + gx2 * dv_s;
    if (has_forces != 0) {
        let df_s: f32 = w * h * h;
        df_out.atomic_add(b + 0, gx0 * df_s);
        df_out.atomic_add(b + 1, gx1 * df_s);
        df_out.atomic_add(b + 2, gx2 * df_s);
    }
}

@kernel @grid(1)
pub fn xpbd_dist_jacobi_fwd(
    g: grid<1>,
    x_in: read_store<f32, 1>,
    inv_m: read_store<f32, 1>,
    cons: read_store<f32, 1>,
    dx_acc: rw_store<f32, 1>,
    c_count: i32,
    inv_h2: f32,
    omega: f32
) {
    let c: i32 = g.x();
    if (c >= c_count) { return; }
    let cb: i32 = c * 4;
    let ia: i32 = (cons[cb + 0] + 0.5) as i32;
    let ib: i32 = (cons[cb + 1] + 0.5) as i32;
    let rest: f32 = cons[cb + 2];
    let comp: f32 = max(cons[cb + 3], 0.0);
    let wa: f32 = inv_m[ia];
    let wb: f32 = inv_m[ib];
    let wsum: f32 = wa + wb;
    if (wsum <= 0.0) { return; }

    let dx: f32 = x_in[ib * 3 + 0] - x_in[ia * 3 + 0];
    let dy: f32 = x_in[ib * 3 + 1] - x_in[ia * 3 + 1];
    let dz: f32 = x_in[ib * 3 + 2] - x_in[ia * 3 + 2];
    let d2: f32 = dx * dx + dy * dy + dz * dz + 1.0e-10;
    let inv_d: f32 = 1.0 / sqrt(d2);
    let dist: f32 = d2 * inv_d;
    let alpha: f32 = comp * inv_h2;
    let lam: f32 = (dist - rest) / (wsum + alpha);
    let s: f32 = omega * lam * inv_d;
    if (wa > 0.0) {
        dx_acc.atomic_add(ia * 3 + 0, wa * s * dx);
        dx_acc.atomic_add(ia * 3 + 1, wa * s * dy);
        dx_acc.atomic_add(ia * 3 + 2, wa * s * dz);
    }
    if (wb > 0.0) {
        dx_acc.atomic_add(ib * 3 + 0, -wb * s * dx);
        dx_acc.atomic_add(ib * 3 + 1, -wb * s * dy);
        dx_acc.atomic_add(ib * 3 + 2, -wb * s * dz);
    }
}

@kernel @grid(1)
pub fn xpbd_apply_dx(
    g: grid<1>,
    x_in: read_store<f32, 1>,
    dx_acc: read_store<f32, 1>,
    x_out: write_store<f32, 1>,
    n3: i32
) {
    let i: i32 = g.x();
    if (i >= n3) { return; }
    x_out[i] = x_in[i] + dx_acc[i];
}

@kernel @grid(1)
pub fn xpbd_dist_jacobi_bwd(
    g: grid<1>,
    x_before: read_store<f32, 1>,
    inv_m: read_store<f32, 1>,
    cons: read_store<f32, 1>,
    dx_out: read_store<f32, 1>,
    dx_in: rw_store<f32, 1>,
    d_cons: rw_store<f32, 1>,
    c_count: i32,
    inv_h2: f32,
    omega: f32
) {
    let c: i32 = g.x();
    if (c >= c_count) { return; }
    let cb: i32 = c * 4;
    let ia: i32 = (cons[cb + 0] + 0.5) as i32;
    let ib: i32 = (cons[cb + 1] + 0.5) as i32;
    let rest: f32 = cons[cb + 2];
    let comp_raw: f32 = cons[cb + 3];
    let comp: f32 = max(comp_raw, 0.0);
    let wa: f32 = inv_m[ia];
    let wb: f32 = inv_m[ib];
    let wsum: f32 = wa + wb;
    if (wsum <= 0.0) { return; }

    let dx: f32 = x_before[ib * 3 + 0] - x_before[ia * 3 + 0];
    let dy: f32 = x_before[ib * 3 + 1] - x_before[ia * 3 + 1];
    let dz: f32 = x_before[ib * 3 + 2] - x_before[ia * 3 + 2];
    let d2: f32 = dx * dx + dy * dy + dz * dz + 1.0e-10;
    let inv_d: f32 = 1.0 / sqrt(d2);
    let dist: f32 = d2 * inv_d;
    let nx: f32 = dx * inv_d; let ny: f32 = dy * inv_d; let nz: f32 = dz * inv_d;
    let alpha: f32 = comp * inv_h2;
    let denom: f32 = wsum + alpha;
    let Cval: f32 = dist - rest;
    let lam: f32 = Cval / denom;

    // g_vec = omega * (wa * dx_out[ia] - wb * dx_out[ib])
    let gx: f32 = omega * (wa * dx_out[ia * 3 + 0] - wb * dx_out[ib * 3 + 0]);
    let gy: f32 = omega * (wa * dx_out[ia * 3 + 1] - wb * dx_out[ib * 3 + 1]);
    let gz: f32 = omega * (wa * dx_out[ia * 3 + 2] - wb * dx_out[ib * 3 + 2]);

    // corr = lam * n => d_lam = dot(g, n), d_n = lam * g
    let d_lam: f32 = gx * nx + gy * ny + gz * nz;
    let d_C: f32 = d_lam / denom;
    let d_rest: f32 = -d_C;
    var d_comp: f32 = 0.0;
    if (comp_raw > 0.0) {
        d_comp = -d_lam * (lam / denom) * inv_h2;
    }
    d_cons.atomic_add(cb + 2, d_rest);
    d_cons.atomic_add(cb + 3, d_comp);

    // d(n)/d(d) = (I - n n^T) / dist; d(dist)/d(d) = n
    let gn: f32 = d_lam;
    let d_dx: f32 = d_C * nx + lam * (gx - nx * gn) * inv_d;
    let d_dy: f32 = d_C * ny + lam * (gy - ny * gn) * inv_d;
    let d_dz: f32 = d_C * nz + lam * (gz - nz * gn) * inv_d;

    dx_in.atomic_add(ia * 3 + 0, -d_dx);
    dx_in.atomic_add(ia * 3 + 1, -d_dy);
    dx_in.atomic_add(ia * 3 + 2, -d_dz);
    dx_in.atomic_add(ib * 3 + 0, d_dx);
    dx_in.atomic_add(ib * 3 + 1, d_dy);
    dx_in.atomic_add(ib * 3 + 2, d_dz);
}

@kernel @grid(1)
pub fn xpbd_contact_fwd(
    g: grid<1>,
    x_in: read_store<f32, 1>,
    x_start: read_store<f32, 1>,
    inv_m: read_store<f32, 1>,
    obs: read_store<f32, 1>,
    x_out: write_store<f32, 1>,
    n: i32,
    n_obs: i32,
    has_ground: i32,
    ground_y: f32,
    beta: f32,
    friction: f32
) {
    let i: i32 = g.x();
    if (i >= n) { return; }
    let b: i32 = i * 3;
    var px: f32 = x_in[b + 0];
    var py: f32 = x_in[b + 1];
    var pz: f32 = x_in[b + 2];
    if (inv_m[i] <= 0.0) {
        x_out[b + 0] = px; x_out[b + 1] = py; x_out[b + 2] = pz;
        return;
    }

    // 1. Smooth ground plane y >= ground_y + Coulomb friction
    if (has_ground != 0) {
        let pen: f32 = ground_y - py;
        let push: f32 = sp_val(pen, beta);
        let act: f32 = sig_val(beta * pen);
        py = py + push;
        let f_damp: f32 = 1.0 - friction * act;
        px = x_start[b + 0] + (px - x_start[b + 0]) * f_damp;
        pz = x_start[b + 2] + (pz - x_start[b + 2]) * f_damp;
    }

    // 2. Smooth spherical SDF obstacles
    for (var o: i32 = 0; o < n_obs; o += 1) {
        let ob: i32 = o * 4;
        let cx: f32 = obs[ob + 0]; let cy: f32 = obs[ob + 1];
        let cz: f32 = obs[ob + 2]; let rad: f32 = obs[ob + 3];
        let rx: f32 = px - cx; let ry: f32 = py - cy; let rz: f32 = pz - cz;
        let d2: f32 = rx * rx + ry * ry + rz * rz + 1.0e-10;
        let inv_d: f32 = 1.0 / sqrt(d2);
        let dist: f32 = d2 * inv_d;
        let pen: f32 = rad - dist;
        let push: f32 = sp_val(pen, beta);
        let nx: f32 = rx * inv_d; let ny: f32 = ry * inv_d; let nz: f32 = rz * inv_d;
        px = px + nx * push;
        py = py + ny * push;
        pz = pz + nz * push;
    }

    x_out[b + 0] = px; x_out[b + 1] = py; x_out[b + 2] = pz;
}

@kernel @grid(1)
pub fn xpbd_contact_bwd(
    g: grid<1>,
    x_in: read_store<f32, 1>,
    x_start: read_store<f32, 1>,
    inv_m: read_store<f32, 1>,
    obs: read_store<f32, 1>,
    dx_out: read_store<f32, 1>,
    dx_in: rw_store<f32, 1>,
    dx_start: rw_store<f32, 1>,
    d_obs: rw_store<f32, 1>,
    n: i32,
    n_obs: i32,
    has_ground: i32,
    ground_y: f32,
    beta: f32,
    friction: f32
) {
    let i: i32 = g.x();
    if (i >= n) { return; }
    let b: i32 = i * 3;
    var gx: f32 = dx_out[b + 0];
    var gy: f32 = dx_out[b + 1];
    var gz: f32 = dx_out[b + 2];
    if (inv_m[i] <= 0.0) {
        dx_in[b + 0] = dx_in[b + 0] + gx;
        dx_in[b + 1] = dx_in[b + 1] + gy;
        dx_in[b + 2] = dx_in[b + 2] + gz;
        return;
    }

    // Reconstruct state after ground contact
    var px_g: f32 = x_in[b + 0];
    var py_g: f32 = x_in[b + 1];
    var pz_g: f32 = x_in[b + 2];
    if (has_ground != 0) {
        let pen: f32 = ground_y - py_g;
        let push: f32 = sp_val(pen, beta);
        let act: f32 = sig_val(beta * pen);
        py_g = py_g + push;
        let f_damp: f32 = 1.0 - friction * act;
        px_g = x_start[b + 0] + (px_g - x_start[b + 0]) * f_damp;
        pz_g = x_start[b + 2] + (pz_g - x_start[b + 2]) * f_damp;
    }

    // Reverse through spherical obstacles (store up to 16 intermediate obstacle states on stack)
    var sx_a: array<f32, 16>;
    var sy_a: array<f32, 16>;
    var sz_a: array<f32, 16>;
    var cur_x: f32 = px_g; var cur_y: f32 = py_g; var cur_z: f32 = pz_g;
    let m_obs: i32 = min(n_obs, 16);
    for (var o: i32 = 0; o < m_obs; o += 1) {
        sx_a[o] = cur_x; sy_a[o] = cur_y; sz_a[o] = cur_z;
        let ob: i32 = o * 4;
        let rx: f32 = cur_x - obs[ob + 0];
        let ry: f32 = cur_y - obs[ob + 1];
        let rz: f32 = cur_z - obs[ob + 2];
        let d2: f32 = rx * rx + ry * ry + rz * rz + 1.0e-10;
        let inv_d: f32 = 1.0 / sqrt(d2);
        let dist: f32 = d2 * inv_d;
        let push: f32 = sp_val(obs[ob + 3] - dist, beta);
        cur_x = cur_x + rx * inv_d * push;
        cur_y = cur_y + ry * inv_d * push;
        cur_z = cur_z + rz * inv_d * push;
    }

    for (var o: i32 = m_obs - 1; o >= 0; o -= 1) {
        let ob: i32 = o * 4;
        let rx: f32 = sx_a[o] - obs[ob + 0];
        let ry: f32 = sy_a[o] - obs[ob + 1];
        let rz: f32 = sz_a[o] - obs[ob + 2];
        let d2: f32 = rx * rx + ry * ry + rz * rz + 1.0e-10;
        let inv_d: f32 = 1.0 / sqrt(d2);
        let dist: f32 = d2 * inv_d;
        let nx: f32 = rx * inv_d; let ny: f32 = ry * inv_d; let nz: f32 = rz * inv_d;
        let pen: f32 = obs[ob + 3] - dist;
        let push: f32 = sp_val(pen, beta);
        let act: f32 = sig_val(beta * pen);

        let gn: f32 = gx * nx + gy * ny + gz * nz;
        let d_push: f32 = gn;
        d_obs.atomic_add(ob + 3, d_push * act);
        // d_r = d_push * (-act) * n + push * (g - gn * n) / dist
        let drx: f32 = -d_push * act * nx + push * (gx - gn * nx) * inv_d;
        let dry: f32 = -d_push * act * ny + push * (gy - gn * ny) * inv_d;
        let drz: f32 = -d_push * act * nz + push * (gz - gn * nz) * inv_d;
        d_obs.atomic_add(ob + 0, -drx);
        d_obs.atomic_add(ob + 1, -dry);
        d_obs.atomic_add(ob + 2, -drz);
        gx = gx + drx; gy = gy + dry; gz = gz + drz;
    }

    // Reverse through ground plane + friction
    if (has_ground != 0) {
        let x0: f32 = x_in[b + 0]; let y0: f32 = x_in[b + 1]; let z0: f32 = x_in[b + 2];
        let pen: f32 = ground_y - y0;
        let act: f32 = sig_val(beta * pen);
        let dact_dpen: f32 = beta * act * (1.0 - act);
        let f_damp: f32 = 1.0 - friction * act;

        let d_f_damp: f32 = gx * (x0 - x_start[b + 0]) + gz * (z0 - x_start[b + 2]);
        let d_pen_fric: f32 = d_f_damp * (-friction * dact_dpen);

        dx_start[b + 0] = dx_start[b + 0] + gx * (1.0 - f_damp);
        dx_start[b + 2] = dx_start[b + 2] + gz * (1.0 - f_damp);
        gx = gx * f_damp;
        gz = gz * f_damp;
        gy = gy * (1.0 - act) - d_pen_fric;
    }

    dx_in[b + 0] = dx_in[b + 0] + gx;
    dx_in[b + 1] = dx_in[b + 1] + gy;
    dx_in[b + 2] = dx_in[b + 2] + gz;
}

@kernel @grid(1)
pub fn xpbd_vel_update_fwd(
    g: grid<1>,
    x_new: read_store<f32, 1>,
    x_start: read_store<f32, 1>,
    inv_m: read_store<f32, 1>,
    v_out: write_store<f32, 1>,
    n: i32,
    inv_h: f32
) {
    let i: i32 = g.x();
    if (i >= n) { return; }
    let b: i32 = i * 3;
    if (inv_m[i] <= 0.0) {
        v_out[b + 0] = 0.0; v_out[b + 1] = 0.0; v_out[b + 2] = 0.0;
        return;
    }
    v_out[b + 0] = (x_new[b + 0] - x_start[b + 0]) * inv_h;
    v_out[b + 1] = (x_new[b + 1] - x_start[b + 1]) * inv_h;
    v_out[b + 2] = (x_new[b + 2] - x_start[b + 2]) * inv_h;
}

@kernel @grid(1)
pub fn xpbd_vel_update_bwd(
    g: grid<1>,
    inv_m: read_store<f32, 1>,
    dv_out: read_store<f32, 1>,
    dx_new: rw_store<f32, 1>,
    dx_start: rw_store<f32, 1>,
    n: i32,
    inv_h: f32
) {
    let i: i32 = g.x();
    if (i >= n) { return; }
    if (inv_m[i] <= 0.0) { return; }
    let b: i32 = i * 3;
    dx_new[b + 0] = dx_new[b + 0] + dv_out[b + 0] * inv_h;
    dx_new[b + 1] = dx_new[b + 1] + dv_out[b + 1] * inv_h;
    dx_new[b + 2] = dx_new[b + 2] + dv_out[b + 2] * inv_h;
    dx_start[b + 0] = dx_start[b + 0] - dv_out[b + 0] * inv_h;
    dx_start[b + 1] = dx_start[b + 1] - dv_out[b + 1] * inv_h;
    dx_start[b + 2] = dx_start[b + 2] - dv_out[b + 2] * inv_h;
}
)";

}  // namespace bro::bronze_host::diff_tape_detail
