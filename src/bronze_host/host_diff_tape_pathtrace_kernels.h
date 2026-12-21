#pragma once
// GPU-resident `.bk` O(1)-memory Path-Replay Backpropagation (PRB) multi-bounce
// path tracer over flat-BVH triangle meshes AND analytic spheres.
//
// BVH node layout (8 floats per node):
//   [0..2]: bmin.xyz,  [3]: leftChild (or triStart when [7] < 0)
//   [4..6]: bmax.xyz,  [7]: rightChild (or -triCount when leaf)

namespace bro::bronze_host::diff_tape_detail {

// (In pieces, `)" R"(`: MSVC takes no string literal over 16 KB. Keep each under ~15 KB.)
constexpr const char* kPathTraceBkSrc = R"(
fn pt_hash(x: u32) -> u32 {
    var v: u32 = x * 747796405u + 2891336453u;
    let w: u32 = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
    return (w >> 22u) ^ w;
}

fn pt_rand01(state: u32) -> f32 {
    return ((pt_hash(state) >> 8u) as f32) * (1.0 / 16777216.0);
}

fn aabb_hit(
    rox: f32, roy: f32, roz: f32,
    idx: f32, idy: f32, idz: f32,
    bminx: f32, bminy: f32, bminz: f32,
    bmaxx: f32, bmaxy: f32, bmaxz: f32,
    t_max: f32
) -> bool {
    let tx1: f32 = (bminx - rox) * idx;
    let tx2: f32 = (bmaxx - rox) * idx;
    var tmin: f32 = min(tx1, tx2);
    var tmax: f32 = max(tx1, tx2);

    let ty1: f32 = (bminy - roy) * idy;
    let ty2: f32 = (bmaxy - roy) * idy;
    tmin = max(tmin, min(ty1, ty2));
    tmax = min(tmax, max(ty1, ty2));

    let tz1: f32 = (bminz - roz) * idz;
    let tz2: f32 = (bmaxz - roz) * idz;
    tmin = max(tmin, min(tz1, tz2));
    tmax = min(tmax, max(tz1, tz2));

    return tmax >= max(tmin, 0.0) && tmin < t_max;
}

@kernel @grid(1)
pub fn pt_primal_fwd(
    g: grid<1>,
    spheres: read_store<f32, 1>,
    verts: read_store<f32, 1>,
    tri_idx: read_store<i32, 1>,
    tri_mat: read_store<i32, 1>,
    bvh_nodes: read_store<f32, 1>,
    mats: read_store<f32, 1>,
    light: read_store<f32, 1>,
    cam: read_store<f32, 1>,
    out_img: write_store<f32, 1>,
    n_spheres: i32,
    n_bvh_nodes: i32,
    width: i32,
    height: i32,
    spp: i32,
    max_bounces: i32,
    seed: i32,
    shadow_soft: f32
) {
    let pix: i32 = g.x();
    let total: i32 = width * height;
    if (pix >= total) { return; }

    let ex: f32 = cam[0]; let ey: f32 = cam[1]; let ez: f32 = cam[2];
    let lx_c: f32 = cam[3]; let ly_c: f32 = cam[4]; let lz_c: f32 = cam[5];
    let ux: f32 = cam[6]; let uy: f32 = cam[7]; let uz: f32 = cam[8];
    let fov: f32 = min(max(cam[9], 0.1), 3.0);

    let rfx: f32 = lx_c - ex; let rfy: f32 = ly_c - ey; let rfz: f32 = lz_c - ez;
    let inv_f: f32 = 1.0 / sqrt(rfx * rfx + rfy * rfy + rfz * rfz + 1.0e-12);
    let fx: f32 = rfx * inv_f; let fy: f32 = rfy * inv_f; let fz: f32 = rfz * inv_f;
    let rrx: f32 = fy * uz - fz * uy; let rry: f32 = fz * ux - fx * uz; let rrz: f32 = fx * uy - fy * ux;
    let inv_r: f32 = 1.0 / sqrt(rrx * rrx + rry * rry + rrz * rrz + 1.0e-12);
    let rx: f32 = rrx * inv_r; let ry: f32 = rry * inv_r; let rz: f32 = rrz * inv_r;
    let rux: f32 = ry * fz - rz * fy; let ruy: f32 = rz * fx - rx * fz; let ruz: f32 = rx * fy - ry * fx;
    let inv_u: f32 = 1.0 / sqrt(rux * rux + ruy * ruy + ruz * ruz + 1.0e-12);
    let cux: f32 = rux * inv_u; let cuy: f32 = ruy * inv_u; let cuz: f32 = ruz * inv_u;

    let half_h: f32 = tan(0.5 * fov);
    let aspect: f32 = (width as f32) / (height as f32);
    let half_w: f32 = half_h * aspect;

    let x_i: i32 = pix % width;
    let y_i: i32 = pix / width;
    let ndc_x: f32 = ((x_i as f32) + 0.5) / (width as f32) * 2.0 - 1.0;
    let ndc_y: f32 = 1.0 - ((y_i as f32) + 0.5) / (height as f32) * 2.0;

    let lpx: f32 = light[0]; let lpy: f32 = light[1]; let lpz: f32 = light[2];
    let lcr: f32 = light[3]; let lcg: f32 = light[4]; let lcb: f32 = light[5];
    let inv_pi: f32 = 0.31830988618;
    let two_pi: f32 = 6.28318530718;
    let inv_spp: f32 = 1.0 / (spp as f32);

    var acc_r: f32 = 0.0; var acc_g: f32 = 0.0; var acc_b: f32 = 0.0;
    var stack: array<i32, 32>;

    for (var s: i32 = 0; s < spp; s += 1) {
        var rng: u32 = ((seed as u32) * 1973u) ^ ((pix as u32) * 9277u) ^ ((s as u32) * 26699u) ^ 1337u;
        var rox: f32 = ex; var roy: f32 = ey; var roz: f32 = ez;
        let drx0: f32 = fx + rx * (ndc_x * half_w) + cux * (ndc_y * half_h);
        let dry0: f32 = fy + ry * (ndc_x * half_w) + cuy * (ndc_y * half_h);
        let drz0: f32 = fz + rz * (ndc_x * half_w) + cuz * (ndc_y * half_h);
        let inv_d0: f32 = 1.0 / sqrt(drx0 * drx0 + dry0 * dry0 + drz0 * drz0 + 1.0e-12);
        var rdx: f32 = drx0 * inv_d0; var rdy: f32 = dry0 * inv_d0; var rdz: f32 = drz0 * inv_d0;

        var br: f32 = 1.0; var bg: f32 = 1.0; var bb: f32 = 1.0;

        for (var b: i32 = 0; b < max_bounces; b += 1) {
            var best_t: f32 = 1.0e9;
            var hit_mat: i32 = -1;
            var hit_kind: i32 = 0; // 1 = sphere, 2 = tri
            var hit_id: i32 = -1;
            var hnx: f32 = 0.0; var hny: f32 = 1.0; var hnz: f32 = 0.0;

            // 1. Spheres
            for (var si: i32 = 0; si < n_spheres; si += 1) {
                let cx: f32 = spheres[si * 4 + 0]; let cy: f32 = spheres[si * 4 + 1];
                let cz: f32 = spheres[si * 4 + 2]; let rad: f32 = spheres[si * 4 + 3];
                let ocx: f32 = rox - cx; let ocy: f32 = roy - cy; let ocz: f32 = roz - cz;
                let bv: f32 = ocx * rdx + ocy * rdy + ocz * rdz;
                let cv: f32 = ocx * ocx + ocy * ocy + ocz * ocz - rad * rad;
                let disc: f32 = bv * bv - cv;
                if (disc > 1.0e-8) {
                    let t: f32 = -bv - sqrt(disc);
                    if (t > 1.0e-4 && t < best_t) {
                        best_t = t;
                        hit_mat = si;
                        hit_kind = 1;
                        hit_id = si;
                        let px_h: f32 = rox + rdx * t - cx;
                        let py_h: f32 = roy + rdy * t - cy;
                        let pz_h: f32 = roz + rdz * t - cz;
                        let inv_nh: f32 = 1.0 / sqrt(px_h * px_h + py_h * py_h + pz_h * pz_h + 1.0e-12);
                        hnx = px_h * inv_nh; hny = py_h * inv_nh; hnz = pz_h * inv_nh;
                    }
                }
            }

            // 2. Flat BVH triangles
            if (n_bvh_nodes > 0) {
                let idx_r: f32 = 1.0 / (rdx + select(abs(rdx) < 1.0e-12, 1.0e-12, 0.0));
                let idy_r: f32 = 1.0 / (rdy + select(abs(rdy) < 1.0e-12, 1.0e-12, 0.0));
                let idz_r: f32 = 1.0 / (rdz + select(abs(rdz) < 1.0e-12, 1.0e-12, 0.0));
                var sp: i32 = 0;
                stack[0] = 0;
                sp = 1;
                while (sp > 0) {
                    sp -= 1;
                    let ni: i32 = stack[sp];
                    let nb: i32 = ni * 8;
                    if (!aabb_hit(rox, roy, roz, idx_r, idy_r, idz_r,
                                  bvh_nodes[nb + 0], bvh_nodes[nb + 1], bvh_nodes[nb + 2],
                                  bvh_nodes[nb + 4], bvh_nodes[nb + 5], bvh_nodes[nb + 6], best_t)) {
                        continue;
                    }
                    let c_or_r: f32 = bvh_nodes[nb + 7];
                    if (c_or_r < 0.0) {
                        let start: i32 = bvh_nodes[nb + 3] as i32;
                        let cnt: i32 = (-c_or_r) as i32;
                        for (var ti: i32 = start; ti < start + cnt; ti += 1) {
                            let i0: i32 = tri_idx[ti * 3 + 0];
                            let i1: i32 = tri_idx[ti * 3 + 1];
                            let i2: i32 = tri_idx[ti * 3 + 2];
                            let v0x: f32 = verts[i0 * 3 + 0]; let v0y: f32 = verts[i0 * 3 + 1]; let v0z: f32 = verts[i0 * 3 + 2];
                            let e1x: f32 = verts[i1 * 3 + 0] - v0x; let e1y: f32 = verts[i1 * 3 + 1] - v0y; let e1z: f32 = verts[i1 * 3 + 2] - v0z;
                            let e2x: f32 = verts[i2 * 3 + 0] - v0x; let e2y: f32 = verts[i2 * 3 + 1] - v0y; let e2z: f32 = verts[i2 * 3 + 2] - v0z;
                            let pvx: f32 = rdy * e2z - rdz * e2y;
                            let pvy: f32 = rdz * e2x - rdx * e2z;
                            let pvz: f32 = rdx * e2y - rdy * e2x;
                            let det: f32 = e1x * pvx + e1y * pvy + e1z * pvz;
                            if (abs(det) < 1.0e-8) { continue; }
                            let inv_det: f32 = 1.0 / det;
                            let tvx: f32 = rox - v0x; let tvy: f32 = roy - v0y; let tvz: f32 = roz - v0z;
                            let u_b: f32 = (tvx * pvx + tvy * pvy + tvz * pvz) * inv_det;
                            if (u_b < 0.0 || u_b > 1.0) { continue; }
                            let qvx: f32 = tvy * e1z - tvz * e1y;
                            let qvy: f32 = tvz * e1x - tvx * e1z;
                            let qvz: f32 = tvx * e1y - tvy * e1x;
                            let v_b: f32 = (rdx * qvx + rdy * qvy + rdz * qvz) * inv_det;
                            if (v_b < 0.0 || u_b + v_b > 1.0) { continue; }
                            let t: f32 = (e2x * qvx + e2y * qvy + e2z * qvz) * inv_det;
                            if (t > 1.0e-4 && t < best_t) {
                                best_t = t;
                                hit_mat = tri_mat[ti];
                                hit_kind = 2;
                                hit_id = ti;
                                let fnx: f32 = e1y * e2z - e1z * e2y;
                                let fny: f32 = e1z * e2x - e1x * e2z;
                                let fnz: f32 = e1x * e2y - e1y * e2x;
                                let inv_nh: f32 = 1.0 / sqrt(fnx * fnx + fny * fny + fnz * fnz + 1.0e-12);
                                hnx = fnx * inv_nh; hny = fny * inv_nh; hnz = fnz * inv_nh;
                                if (hnx * rdx + hny * rdy + hnz * rdz > 0.0) {
                                    hnx = -hnx; hny = -hny; hnz = -hnz;
                                }
                            }
                        }
                    } else {
                        if (sp + 2 <= 32) {
                            stack[sp] = bvh_nodes[nb + 3] as i32; sp += 1;
                            stack[sp] = c_or_r as i32; sp += 1;
                        }
                    }
                }
            }

            if (hit_mat < 0) {
                let sky: f32 = 0.05 + 0.08 * max(rdy, 0.0);
                acc_r += br * sky * 0.7; acc_g += bg * sky * 0.85; acc_b += bb * sky;
                break;
            }

            let hpx: f32 = rox + rdx * best_t;
            let hpy: f32 = roy + rdy * best_t;
            let hpz: f32 = roz + rdz * best_t;

            let mb: i32 = hit_mat * 6;
            let ar: f32 = mats[mb + 0]; let ag: f32 = mats[mb + 1]; let ab: f32 = mats[mb + 2];
            let er: f32 = mats[mb + 3]; let eg: f32 = mats[mb + 4]; let eb: f32 = mats[mb + 5];

            // Emission
            acc_r += br * er; acc_g += bg * eg; acc_b += bb * eb;

            // Direct NEE lighting with soft sphere + hard BVH shadow visibility
            let to_lx: f32 = lpx - hpx; let to_ly: f32 = lpy - hpy; let to_lz: f32 = lpz - hpz;
            let d2: f32 = to_lx * to_lx + to_ly * to_ly + to_lz * to_lz + 1.0e-6;
            let inv_dl: f32 = 1.0 / sqrt(d2);
            let dl: f32 = d2 * inv_dl;
            let ldx: f32 = to_lx * inv_dl; let ldy: f32 = to_ly * inv_dl; let ldz: f32 = to_lz * inv_dl;
            let ndl: f32 = max(hnx * ldx + hny * ldy + hnz * ldz, 0.0);

            if (ndl > 0.0) {
                var vis: f32 = 1.0;
                let srox: f32 = hpx + hnx * 1.0e-3;
                let sroy: f32 = hpy + hny * 1.0e-3;
                let sroz: f32 = hpz + hnz * 1.0e-3;
                for (var si: i32 = 0; si < n_spheres; si += 1) {
                    if (hit_kind == 1 && si == hit_id) { continue; }
                    let cx: f32 = spheres[si * 4 + 0]; let cy: f32 = spheres[si * 4 + 1];
                    let cz: f32 = spheres[si * 4 + 2]; let rad: f32 = spheres[si * 4 + 3];
                    let vx_s: f32 = cx - srox; let vy_s: f32 = cy - sroy; let vz_s: f32 = cz - sroz;
                    let proj_s: f32 = vx_s * ldx + vy_s * ldy + vz_s * ldz;
                    if (proj_s > 0.0 && proj_s < dl) {
                        let px_c: f32 = vx_s - ldx * proj_s;
                        let py_c: f32 = vy_s - ldy * proj_s;
                        let pz_c: f32 = vz_s - ldz * proj_s;
                        let dist_c: f32 = sqrt(px_c * px_c + py_c * py_c + pz_c * pz_c + 1.0e-12);
                        let z_s: f32 = min(max((dist_c - rad) / shadow_soft, -20.0), 20.0);
                        vis = vis * (1.0 / (1.0 + exp(-z_s)));
                    }
                }
                if (n_bvh_nodes > 0 && vis > 1.0e-4) {
                    let idx_s: f32 = 1.0 / (ldx + select(abs(ldx) < 1.0e-12, 1.0e-12, 0.0));
                    let idy_s: f32 = 1.0 / (ldy + select(abs(ldy) < 1.0e-12, 1.0e-12, 0.0));
                    let idz_s: f32 = 1.0 / (ldz + select(abs(ldz) < 1.0e-12, 1.0e-12, 0.0));
                    var sp2: i32 = 0;
)" R"(
                    stack[0] = 0; sp2 = 1;
                    while (sp2 > 0 && vis > 0.0) {
                        sp2 -= 1;
                        let ni: i32 = stack[sp2];
                        let nb: i32 = ni * 8;
                        if (!aabb_hit(srox, sroy, sroz, idx_s, idy_s, idz_s,
                                      bvh_nodes[nb + 0], bvh_nodes[nb + 1], bvh_nodes[nb + 2],
                                      bvh_nodes[nb + 4], bvh_nodes[nb + 5], bvh_nodes[nb + 6], dl)) {
                            continue;
                        }
                        let c_or_r: f32 = bvh_nodes[nb + 7];
                        if (c_or_r < 0.0) {
                            let start: i32 = bvh_nodes[nb + 3] as i32;
                            let cnt: i32 = (-c_or_r) as i32;
                            for (var ti: i32 = start; ti < start + cnt; ti += 1) {
                                if (hit_kind == 2 && ti == hit_id) { continue; }
                                let i0: i32 = tri_idx[ti * 3 + 0];
                                let i1: i32 = tri_idx[ti * 3 + 1];
                                let i2: i32 = tri_idx[ti * 3 + 2];
                                let v0x: f32 = verts[i0 * 3 + 0]; let v0y: f32 = verts[i0 * 3 + 1]; let v0z: f32 = verts[i0 * 3 + 2];
                                let e1x: f32 = verts[i1 * 3 + 0] - v0x; let e1y: f32 = verts[i1 * 3 + 1] - v0y; let e1z: f32 = verts[i1 * 3 + 2] - v0z;
                                let e2x: f32 = verts[i2 * 3 + 0] - v0x; let e2y: f32 = verts[i2 * 3 + 1] - v0y; let e2z: f32 = verts[i2 * 3 + 2] - v0z;
                                let pvx: f32 = ldy * e2z - ldz * e2y;
                                let pvy: f32 = ldz * e2x - ldx * e2z;
                                let pvz: f32 = ldx * e2y - ldy * e2x;
                                let det: f32 = e1x * pvx + e1y * pvy + e1z * pvz;
                                if (abs(det) < 1.0e-8) { continue; }
                                let inv_det: f32 = 1.0 / det;
                                let tvx: f32 = srox - v0x; let tvy: f32 = sroy - v0y; let tvz: f32 = sroz - v0z;
                                let u_b: f32 = (tvx * pvx + tvy * pvy + tvz * pvz) * inv_det;
                                if (u_b < 0.0 || u_b > 1.0) { continue; }
                                let qvx: f32 = tvy * e1z - tvz * e1y;
                                let qvy: f32 = tvz * e1x - tvx * e1z;
                                let qvz: f32 = tvx * e1y - tvy * e1x;
                                let v_b: f32 = (ldx * qvx + ldy * qvy + ldz * qvz) * inv_det;
                                if (v_b < 0.0 || u_b + v_b > 1.0) { continue; }
                                let t_sh: f32 = (e2x * qvx + e2y * qvy + e2z * qvz) * inv_det;
                                if (t_sh > 1.0e-4 && t_sh < dl - 1.0e-3) { vis = 0.0; break; }
                            }
                        } else if (sp2 + 2 <= 32) {
                            stack[sp2] = bvh_nodes[nb + 3] as i32; sp2 += 1;
                            stack[sp2] = c_or_r as i32; sp2 += 1;
                        }
                    }
                }
                let geom: f32 = (ndl * vis * inv_pi) / d2;
                acc_r += br * ar * lcr * geom;
                acc_g += bg * ag * lcg * geom;
                acc_b += bb * ab * lcb * geom;
            }

            br = br * ar; bg = bg * ag; bb = bb * ab;
            // Deterministic cosine hemisphere bounce
            rng = pt_hash(rng);
            let u1: f32 = pt_rand01(rng);
            rng = pt_hash(rng);
            let u2: f32 = pt_rand01(rng);
            let rr: f32 = sqrt(max(u1, 1.0e-7));
            let phi: f32 = two_pi * u2;
            let lx_h: f32 = rr * cos(phi);
            let ly_h: f32 = rr * sin(phi);
            let lz_h: f32 = sqrt(max(1.0 - u1, 1.0e-7));
            var upx: f32 = 0.0; var upy: f32 = 1.0; var upz: f32 = 0.0;
            if (abs(hny) >= 0.95) { upx = 1.0; upy = 0.0; }
            let ttx: f32 = upy * hnz - upz * hny;
            let tty: f32 = upz * hnx - upx * hnz;
            let ttz: f32 = upx * hny - upy * hnx;
            let inv_t: f32 = 1.0 / sqrt(ttx * ttx + tty * tty + ttz * ttz + 1.0e-12);
            let tx_h: f32 = ttx * inv_t; let ty_h: f32 = tty * inv_t; let tz_h: f32 = ttz * inv_t;
            let bx_h: f32 = hny * tz_h - hnz * ty_h;
            let by_h: f32 = hnz * tx_h - hnx * tz_h;
            let bz_h: f32 = hnx * ty_h - hny * tx_h;
            let ndx: f32 = tx_h * lx_h + bx_h * ly_h + hnx * lz_h;
            let ndy: f32 = ty_h * lx_h + by_h * ly_h + hny * lz_h;
            let ndz: f32 = tz_h * lx_h + bz_h * ly_h + hnz * lz_h;
            let inv_nd: f32 = 1.0 / sqrt(ndx * ndx + ndy * ndy + ndz * ndz + 1.0e-12);
            rox = hpx + hnx * 1.0e-3; roy = hpy + hny * 1.0e-3; roz = hpz + hnz * 1.0e-3;
            rdx = ndx * inv_nd; rdy = ndy * inv_nd; rdz = ndz * inv_nd;
        }
    }

    let ob: i32 = pix * 3;
    out_img[ob + 0] = acc_r * inv_spp;
    out_img[ob + 1] = acc_g * inv_spp;
    out_img[ob + 2] = acc_b * inv_spp;
}

@kernel @grid(1)
pub fn pt_replay_bwd(
    g: grid<1>,
    spheres: read_store<f32, 1>,
    verts: read_store<f32, 1>,
    tri_idx: read_store<i32, 1>,
    tri_mat: read_store<i32, 1>,
    bvh_nodes: read_store<f32, 1>,
    mats: read_store<f32, 1>,
    light: read_store<f32, 1>,
    cam: read_store<f32, 1>,
    d_out_img: read_store<f32, 1>,
    d_mats: rw_store<f32, 1>,
    d_light: rw_store<f32, 1>,
    d_verts: rw_store<f32, 1>,
    n_spheres: i32,
    n_bvh_nodes: i32,
    width: i32,
    height: i32,
    spp: i32,
    max_bounces: i32,
    seed: i32,
    shadow_soft: f32
) {
    let pix: i32 = g.x();
    let total: i32 = width * height;
    if (pix >= total) { return; }

    let ob: i32 = pix * 3;
    let inv_spp: f32 = 1.0 / (spp as f32);
    let d_lr: f32 = d_out_img[ob + 0] * inv_spp;
    let d_lg: f32 = d_out_img[ob + 1] * inv_spp;
    let d_lb: f32 = d_out_img[ob + 2] * inv_spp;
    if (d_lr == 0.0 && d_lg == 0.0 && d_lb == 0.0) { return; }

    let ex: f32 = cam[0]; let ey: f32 = cam[1]; let ez: f32 = cam[2];
    let lx_c: f32 = cam[3]; let ly_c: f32 = cam[4]; let lz_c: f32 = cam[5];
    let ux: f32 = cam[6]; let uy: f32 = cam[7]; let uz: f32 = cam[8];
    let fov: f32 = min(max(cam[9], 0.1), 3.0);

    let rfx: f32 = lx_c - ex; let rfy: f32 = ly_c - ey; let rfz: f32 = lz_c - ez;
    let inv_f: f32 = 1.0 / sqrt(rfx * rfx + rfy * rfy + rfz * rfz + 1.0e-12);
    let fx: f32 = rfx * inv_f; let fy: f32 = rfy * inv_f; let fz: f32 = rfz * inv_f;
    let rrx: f32 = fy * uz - fz * uy; let rry: f32 = fz * ux - fx * uz; let rrz: f32 = fx * uy - fy * ux;
    let inv_r: f32 = 1.0 / sqrt(rrx * rrx + rry * rry + rrz * rrz + 1.0e-12);
    let rx: f32 = rrx * inv_r; let ry: f32 = rry * inv_r; let rz: f32 = rrz * inv_r;
    let rux: f32 = ry * fz - rz * fy; let ruy: f32 = rz * fx - rx * fz; let ruz: f32 = rx * fy - ry * fx;
    let inv_u: f32 = 1.0 / sqrt(rux * rux + ruy * ruy + ruz * ruz + 1.0e-12);
    let cux: f32 = rux * inv_u; let cuy: f32 = ruy * inv_u; let cuz: f32 = ruz * inv_u;

    let half_h: f32 = tan(0.5 * fov);
    let aspect: f32 = (width as f32) / (height as f32);
    let half_w: f32 = half_h * aspect;
    let x_i: i32 = pix % width;
    let y_i: i32 = pix / width;
    let ndc_x: f32 = ((x_i as f32) + 0.5) / (width as f32) * 2.0 - 1.0;
    let ndc_y: f32 = 1.0 - ((y_i as f32) + 0.5) / (height as f32) * 2.0;

    let lpx: f32 = light[0]; let lpy: f32 = light[1]; let lpz: f32 = light[2];
    let lcr: f32 = light[3]; let lcg: f32 = light[4]; let lcb: f32 = light[5];
    let inv_pi: f32 = 0.31830988618;
    let two_pi: f32 = 6.28318530718;

    var stack: array<i32, 32>;

    for (var s: i32 = 0; s < spp; s += 1) {
        let seed_s: u32 = ((seed as u32) * 1973u) ^ ((pix as u32) * 9277u) ^ ((s as u32) * 26699u) ^ 1337u;
        let drx0: f32 = fx + rx * (ndc_x * half_w) + cux * (ndc_y * half_h);
        let dry0: f32 = fy + ry * (ndc_x * half_w) + cuy * (ndc_y * half_h);
        let drz0: f32 = fz + rz * (ndc_x * half_w) + cuz * (ndc_y * half_h);
        let inv_d0: f32 = 1.0 / sqrt(drx0 * drx0 + dry0 * dry0 + drz0 * drz0 + 1.0e-12);

        // Two-pass O(1)-memory Path-Replay Backprop:
        // pass=0 computes total sample radiance L_tot; pass=1 replays identical RNG & backprops!
        var l_tot_r: f32 = 0.0; var l_tot_g: f32 = 0.0; var l_tot_b: f32 = 0.0;

        for (var pass: i32 = 0; pass < 2; pass += 1) {
            var rng: u32 = seed_s;
            var rox: f32 = ex; var roy: f32 = ey; var roz: f32 = ez;
            var rdx: f32 = drx0 * inv_d0; var rdy: f32 = dry0 * inv_d0; var rdz: f32 = drz0 * inv_d0;
            var br: f32 = 1.0; var bg: f32 = 1.0; var bb: f32 = 1.0;
            var l_rem_r: f32 = l_tot_r; var l_rem_g: f32 = l_tot_g; var l_rem_b: f32 = l_tot_b;

            for (var b: i32 = 0; b < max_bounces; b += 1) {
                var best_t: f32 = 1.0e9;
                var hit_mat: i32 = -1;
                var hit_kind: i32 = 0;
                var hit_id: i32 = -1;
                var hnx: f32 = 0.0; var hny: f32 = 1.0; var hnz: f32 = 0.0;
                var tri_flip: f32 = 1.0;

                for (var si: i32 = 0; si < n_spheres; si += 1) {
                    let cx: f32 = spheres[si * 4 + 0]; let cy: f32 = spheres[si * 4 + 1];
                    let cz: f32 = spheres[si * 4 + 2]; let rad: f32 = spheres[si * 4 + 3];
                    let ocx: f32 = rox - cx; let ocy: f32 = roy - cy; let ocz: f32 = roz - cz;
                    let bv: f32 = ocx * rdx + ocy * rdy + ocz * rdz;
                    let cv: f32 = ocx * ocx + ocy * ocy + ocz * ocz - rad * rad;
                    let disc: f32 = bv * bv - cv;
                    if (disc > 1.0e-8) {
                        let t: f32 = -bv - sqrt(disc);
                        if (t > 1.0e-4 && t < best_t) {
                            best_t = t; hit_mat = si; hit_kind = 1; hit_id = si;
                            let px_h: f32 = rox + rdx * t - cx;
                            let py_h: f32 = roy + rdy * t - cy;
                            let pz_h: f32 = roz + rdz * t - cz;
                            let inv_nh: f32 = 1.0 / sqrt(px_h * px_h + py_h * py_h + pz_h * pz_h + 1.0e-12);
                            hnx = px_h * inv_nh; hny = py_h * inv_nh; hnz = pz_h * inv_nh;
                        }
                    }
                }

                if (n_bvh_nodes > 0) {
                    let idx_r: f32 = 1.0 / (rdx + select(abs(rdx) < 1.0e-12, 1.0e-12, 0.0));
                    let idy_r: f32 = 1.0 / (rdy + select(abs(rdy) < 1.0e-12, 1.0e-12, 0.0));
                    let idz_r: f32 = 1.0 / (rdz + select(abs(rdz) < 1.0e-12, 1.0e-12, 0.0));
                    var sp: i32 = 0; stack[0] = 0; sp = 1;
                    while (sp > 0) {
                        sp -= 1;
                        let ni: i32 = stack[sp];
                        let nb: i32 = ni * 8;
                        if (!aabb_hit(rox, roy, roz, idx_r, idy_r, idz_r,
                                      bvh_nodes[nb + 0], bvh_nodes[nb + 1], bvh_nodes[nb + 2],
                                      bvh_nodes[nb + 4], bvh_nodes[nb + 5], bvh_nodes[nb + 6], best_t)) {
                            continue;
                        }
                        let c_or_r: f32 = bvh_nodes[nb + 7];
                        if (c_or_r < 0.0) {
                            let start: i32 = bvh_nodes[nb + 3] as i32;
                            let cnt: i32 = (-c_or_r) as i32;
                            for (var ti: i32 = start; ti < start + cnt; ti += 1) {
                                let i0: i32 = tri_idx[ti * 3 + 0];
                                let i1: i32 = tri_idx[ti * 3 + 1];
                                let i2: i32 = tri_idx[ti * 3 + 2];
                                let v0x: f32 = verts[i0 * 3 + 0]; let v0y: f32 = verts[i0 * 3 + 1]; let v0z: f32 = verts[i0 * 3 + 2];
                                let e1x: f32 = verts[i1 * 3 + 0] - v0x; let e1y: f32 = verts[i1 * 3 + 1] - v0y; let e1z: f32 = verts[i1 * 3 + 2] - v0z;
                                let e2x: f32 = verts[i2 * 3 + 0] - v0x; let e2y: f32 = verts[i2 * 3 + 1] - v0y; let e2z: f32 = verts[i2 * 3 + 2] - v0z;
                                let pvx: f32 = rdy * e2z - rdz * e2y;
                                let pvy: f32 = rdz * e2x - rdx * e2z;
                                let pvz: f32 = rdx * e2y - rdy * e2x;
                                let det: f32 = e1x * pvx + e1y * pvy + e1z * pvz;
                                if (abs(det) < 1.0e-8) { continue; }
                                let inv_det: f32 = 1.0 / det;
                                let tvx: f32 = rox - v0x; let tvy: f32 = roy - v0y; let tvz: f32 = roz - v0z;
                                let u_b: f32 = (tvx * pvx + tvy * pvy + tvz * pvz) * inv_det;
                                if (u_b < 0.0 || u_b > 1.0) { continue; }
                                let qvx: f32 = tvy * e1z - tvz * e1y;
                                let qvy: f32 = tvz * e1x - tvx * e1z;
                                let qvz: f32 = tvx * e1y - tvy * e1x;
                                let v_b: f32 = (rdx * qvx + rdy * qvy + rdz * qvz) * inv_det;
                                if (v_b < 0.0 || u_b + v_b > 1.0) { continue; }
                                let t: f32 = (e2x * qvx + e2y * qvy + e2z * qvz) * inv_det;
                                if (t > 1.0e-4 && t < best_t) {
                                    best_t = t; hit_mat = tri_mat[ti]; hit_kind = 2; hit_id = ti;
                                    let fnx: f32 = e1y * e2z - e1z * e2y;
                                    let fny: f32 = e1z * e2x - e1x * e2z;
                                    let fnz: f32 = e1x * e2y - e1y * e2x;
                                    let inv_nh: f32 = 1.0 / sqrt(fnx * fnx + fny * fny + fnz * fnz + 1.0e-12);
                                    hnx = fnx * inv_nh; hny = fny * inv_nh; hnz = fnz * inv_nh;
                                    tri_flip = 1.0;
                                    if (hnx * rdx + hny * rdy + hnz * rdz > 0.0) {
                                        hnx = -hnx; hny = -hny; hnz = -hnz; tri_flip = -1.0;
                                    }
                                }
                            }
                        } else if (sp + 2 <= 32) {
                            stack[sp] = bvh_nodes[nb + 3] as i32; sp += 1;
                            stack[sp] = c_or_r as i32; sp += 1;
                        }
                    }
                }

                if (hit_mat < 0) {
                    if (pass == 0) {
                        let sky: f32 = 0.05 + 0.08 * max(rdy, 0.0);
                        l_tot_r += br * sky * 0.7; l_tot_g += bg * sky * 0.85; l_tot_b += bb * sky;
                    }
                    break;
                }

)" R"(
                let hpx: f32 = rox + rdx * best_t;
                let hpy: f32 = roy + rdy * best_t;
                let hpz: f32 = roz + rdz * best_t;
                let mb: i32 = hit_mat * 6;
                let ar: f32 = mats[mb + 0]; let ag: f32 = mats[mb + 1]; let ab: f32 = mats[mb + 2];
                let er: f32 = mats[mb + 3]; let eg: f32 = mats[mb + 4]; let eb: f32 = mats[mb + 5];

                let to_lx: f32 = lpx - hpx; let to_ly: f32 = lpy - hpy; let to_lz: f32 = lpz - hpz;
                let d2: f32 = to_lx * to_lx + to_ly * to_ly + to_lz * to_lz + 1.0e-6;
                let inv_dl: f32 = 1.0 / sqrt(d2);
                let dl: f32 = d2 * inv_dl;
                let ldx: f32 = to_lx * inv_dl; let ldy: f32 = to_ly * inv_dl; let ldz: f32 = to_lz * inv_dl;
                let ndl: f32 = max(hnx * ldx + hny * ldy + hnz * ldz, 0.0);

                var vis: f32 = 1.0;
                if (ndl > 0.0) {
                    let srox: f32 = hpx + hnx * 1.0e-3;
                    let sroy: f32 = hpy + hny * 1.0e-3;
                    let sroz: f32 = hpz + hnz * 1.0e-3;
                    for (var si: i32 = 0; si < n_spheres; si += 1) {
                        if (hit_kind == 1 && si == hit_id) { continue; }
                        let cx: f32 = spheres[si * 4 + 0]; let cy: f32 = spheres[si * 4 + 1];
                        let cz: f32 = spheres[si * 4 + 2]; let rad: f32 = spheres[si * 4 + 3];
                        let vx_s: f32 = cx - srox; let vy_s: f32 = cy - sroy; let vz_s: f32 = cz - sroz;
                        let proj_s: f32 = vx_s * ldx + vy_s * ldy + vz_s * ldz;
                        if (proj_s > 0.0 && proj_s < dl) {
                            let px_c: f32 = vx_s - ldx * proj_s;
                            let py_c: f32 = vy_s - ldy * proj_s;
                            let pz_c: f32 = vz_s - ldz * proj_s;
                            let dist_c: f32 = sqrt(px_c * px_c + py_c * py_c + pz_c * pz_c + 1.0e-12);
                            let z_s: f32 = min(max((dist_c - rad) / shadow_soft, -20.0), 20.0);
                            vis = vis * (1.0 / (1.0 + exp(-z_s)));
                        }
                    }
                    if (n_bvh_nodes > 0 && vis > 1.0e-4) {
                        let idx_s: f32 = 1.0 / (ldx + select(abs(ldx) < 1.0e-12, 1.0e-12, 0.0));
                        let idy_s: f32 = 1.0 / (ldy + select(abs(ldy) < 1.0e-12, 1.0e-12, 0.0));
                        let idz_s: f32 = 1.0 / (ldz + select(abs(ldz) < 1.0e-12, 1.0e-12, 0.0));
                        var sp2: i32 = 0; stack[0] = 0; sp2 = 1;
                        while (sp2 > 0 && vis > 0.0) {
                            sp2 -= 1;
                            let ni: i32 = stack[sp2];
                            let nb: i32 = ni * 8;
                            if (!aabb_hit(srox, sroy, sroz, idx_s, idy_s, idz_s,
                                          bvh_nodes[nb + 0], bvh_nodes[nb + 1], bvh_nodes[nb + 2],
                                          bvh_nodes[nb + 4], bvh_nodes[nb + 5], bvh_nodes[nb + 6], dl)) {
                                continue;
                            }
                            let c_or_r: f32 = bvh_nodes[nb + 7];
                            if (c_or_r < 0.0) {
                                let start: i32 = bvh_nodes[nb + 3] as i32;
                                let cnt: i32 = (-c_or_r) as i32;
                                for (var ti: i32 = start; ti < start + cnt; ti += 1) {
                                    if (hit_kind == 2 && ti == hit_id) { continue; }
                                    let i0: i32 = tri_idx[ti * 3 + 0];
                                    let i1: i32 = tri_idx[ti * 3 + 1];
                                    let i2: i32 = tri_idx[ti * 3 + 2];
                                    let v0x: f32 = verts[i0 * 3 + 0]; let v0y: f32 = verts[i0 * 3 + 1]; let v0z: f32 = verts[i0 * 3 + 2];
                                    let e1x: f32 = verts[i1 * 3 + 0] - v0x; let e1y: f32 = verts[i1 * 3 + 1] - v0y; let e1z: f32 = verts[i1 * 3 + 2] - v0z;
                                    let e2x: f32 = verts[i2 * 3 + 0] - v0x; let e2y: f32 = verts[i2 * 3 + 1] - v0y; let e2z: f32 = verts[i2 * 3 + 2] - v0z;
                                    let pvx: f32 = ldy * e2z - ldz * e2y;
                                    let pvy: f32 = ldz * e2x - ldx * e2z;
                                    let pvz: f32 = ldx * e2y - ldy * e2x;
                                    let det: f32 = e1x * pvx + e1y * pvy + e1z * pvz;
                                    if (abs(det) < 1.0e-8) { continue; }
                                    let inv_det: f32 = 1.0 / det;
                                    let tvx: f32 = srox - v0x; let tvy: f32 = sroy - v0y; let tvz: f32 = sroz - v0z;
                                    let u_b: f32 = (tvx * pvx + tvy * pvy + tvz * pvz) * inv_det;
                                    if (u_b < 0.0 || u_b > 1.0) { continue; }
                                    let qvx: f32 = tvy * e1z - tvz * e1y;
                                    let qvy: f32 = tvz * e1x - tvx * e1z;
                                    let qvz: f32 = tvx * e1y - tvy * e1x;
                                    let v_b: f32 = (ldx * qvx + ldy * qvy + ldz * qvz) * inv_det;
                                    if (v_b < 0.0 || u_b + v_b > 1.0) { continue; }
                                    let t_sh: f32 = (e2x * qvx + e2y * qvy + e2z * qvz) * inv_det;
                                    if (t_sh > 1.0e-4 && t_sh < dl - 1.0e-3) { vis = 0.0; break; }
                                }
                            } else if (sp2 + 2 <= 32) {
                                stack[sp2] = bvh_nodes[nb + 3] as i32; sp2 += 1;
                                stack[sp2] = c_or_r as i32; sp2 += 1;
                            }
                        }
                    }
                }
                let geom: f32 = (ndl * vis * inv_pi) / d2;
                let dir_r: f32 = br * ar * lcr * geom;
                let dir_g: f32 = bg * ag * lcg * geom;
                let dir_b: f32 = bb * ab * lcb * geom;

                if (pass == 0) {
                    l_tot_r += br * er + dir_r;
                    l_tot_g += bg * eg + dir_g;
                    l_tot_b += bb * eb + dir_b;
                } else {
                    // Emission adjoint
                    d_mats.atomic_add(mb + 3, d_lr * br);
                    d_mats.atomic_add(mb + 4, d_lg * bg);
                    d_mats.atomic_add(mb + 5, d_lb * bb);

                    // Path-Replay exact multi-bounce albedo adjoint!
                    let after_er: f32 = l_rem_r - br * er;
                    let after_eg: f32 = l_rem_g - bg * eg;
                    let after_eb: f32 = l_rem_b - bb * eb;
                    let d_ar_v: f32 = select(abs(ar) > 1.0e-5, after_er / ar, br * lcr * geom);
                    let d_ag_v: f32 = select(abs(ag) > 1.0e-5, after_eg / ag, bg * lcg * geom);
                    let d_ab_v: f32 = select(abs(ab) > 1.0e-5, after_eb / ab, bb * lcb * geom);
                    d_mats.atomic_add(mb + 0, d_lr * d_ar_v);
                    d_mats.atomic_add(mb + 1, d_lg * d_ag_v);
                    d_mats.atomic_add(mb + 2, d_lb * d_ab_v);

                    if (ndl > 0.0 && vis > 0.0) {
                        // Light color & position adjoints
                        d_light.atomic_add(3, d_lr * br * ar * geom);
                        d_light.atomic_add(4, d_lg * bg * ag * geom);
                        d_light.atomic_add(5, d_lb * bb * ab * geom);

                        let d_geom: f32 = d_lr * br * ar * lcr + d_lg * bg * ag * lcg + d_lb * bb * ab * lcb;
                        let d_ndl: f32 = d_geom * (vis * inv_pi / d2);
                        let d_d2: f32 = -d_geom * (geom / d2);
                        let d_vis: f32 = d_geom * (ndl * inv_pi / d2);

                        // d(to_l) from ndl and 1/d2
                        let d_ldx: f32 = d_ndl * hnx; let d_ldy: f32 = d_ndl * hny; let d_ldz: f32 = d_ndl * hnz;
                        let ld_dot: f32 = ldx * d_ldx + ldy * d_ldy + ldz * d_ldz;
                        var d_tlx: f32 = (d_ldx - ldx * ld_dot) * inv_dl + d_d2 * 2.0 * to_lx;
                        var d_tly: f32 = (d_ldy - ldy * ld_dot) * inv_dl + d_d2 * 2.0 * to_ly;
                        var d_tlz: f32 = (d_ldz - ldz * ld_dot) * inv_dl + d_d2 * 2.0 * to_lz;

                        // Soft shadow visibility derivative wrt light position (via ldx, ldy, ldz)
                        let srox: f32 = hpx + hnx * 1.0e-3;
                        let sroy: f32 = hpy + hny * 1.0e-3;
                        let sroz: f32 = hpz + hnz * 1.0e-3;
                        for (var si: i32 = 0; si < n_spheres; si += 1) {
                            if (hit_kind == 1 && si == hit_id) { continue; }
                            let cx: f32 = spheres[si * 4 + 0]; let cy: f32 = spheres[si * 4 + 1];
                            let cz: f32 = spheres[si * 4 + 2]; let rad: f32 = spheres[si * 4 + 3];
                            let vx_s: f32 = cx - srox; let vy_s: f32 = cy - sroy; let vz_s: f32 = cz - sroz;
                            let proj_s: f32 = vx_s * ldx + vy_s * ldy + vz_s * ldz;
                            if (proj_s > 0.0 && proj_s < dl) {
                                let px_c: f32 = vx_s - ldx * proj_s;
                                let py_c: f32 = vy_s - ldy * proj_s;
                                let pz_c: f32 = vz_s - ldz * proj_s;
                                let dist_c: f32 = sqrt(px_c * px_c + py_c * py_c + pz_c * pz_c + 1.0e-12);
                                let z_s: f32 = min(max((dist_c - rad) / shadow_soft, -20.0), 20.0);
                                let sv: f32 = 1.0 / (1.0 + exp(-z_s));
                                if (z_s > -20.0 && z_s < 20.0 && sv > 1.0e-6) {
                                    let d_dist: f32 = (d_vis * (vis / sv)) * sv * (1.0 - sv) / shadow_soft;
                                    let inv_dc: f32 = 1.0 / dist_c;
                                    // d(dist_c)/d(ld) = -(proj_s / dist_c) * p_c (since p_c . ld = 0)
                                    let d_sldx: f32 = -d_dist * inv_dc * proj_s * px_c;
                                    let d_sldy: f32 = -d_dist * inv_dc * proj_s * py_c;
                                    let d_sldz: f32 = -d_dist * inv_dc * proj_s * pz_c;
                                    let sld_dot: f32 = ldx * d_sldx + ldy * d_sldy + ldz * d_sldz;
                                    d_tlx += (d_sldx - ldx * sld_dot) * inv_dl;
                                    d_tly += (d_sldy - ldy * sld_dot) * inv_dl;
                                    d_tlz += (d_sldz - ldz * sld_dot) * inv_dl;
                                }
                            }
                        }

                        d_light.atomic_add(0, d_tlx);
                        d_light.atomic_add(1, d_tly);
                        d_light.atomic_add(2, d_tlz);

                        // Vertex normal gradient for triangle hits
                        if (hit_kind == 2 && hit_id >= 0) {
                            let i0: i32 = tri_idx[hit_id * 3 + 0];
                            let i1: i32 = tri_idx[hit_id * 3 + 1];
                            let i2: i32 = tri_idx[hit_id * 3 + 2];
                            let v0x: f32 = verts[i0 * 3 + 0]; let v0y: f32 = verts[i0 * 3 + 1]; let v0z: f32 = verts[i0 * 3 + 2];
                            let e1x: f32 = verts[i1 * 3 + 0] - v0x; let e1y: f32 = verts[i1 * 3 + 1] - v0y; let e1z: f32 = verts[i1 * 3 + 2] - v0z;
                            let e2x: f32 = verts[i2 * 3 + 0] - v0x; let e2y: f32 = verts[i2 * 3 + 1] - v0y; let e2z: f32 = verts[i2 * 3 + 2] - v0z;
                            let fnx: f32 = e1y * e2z - e1z * e2y;
                            let fny: f32 = e1z * e2x - e1x * e2z;
                            let fnz: f32 = e1x * e2y - e1y * e2x;
                            let inv_nh: f32 = 1.0 / sqrt(fnx * fnx + fny * fny + fnz * fnz + 1.0e-12);
                            let unx: f32 = fnx * inv_nh; let uny: f32 = fny * inv_nh; let unz: f32 = fnz * inv_nh;
                            let d_unx: f32 = d_ndl * ldx * tri_flip;
                            let d_uny: f32 = d_ndl * ldy * tri_flip;
                            let d_unz: f32 = d_ndl * ldz * tri_flip;
)" R"(
                            let u_dot: f32 = unx * d_unx + uny * d_uny + unz * d_unz;
                            let d_fnx: f32 = (d_unx - unx * u_dot) * inv_nh;
                            let d_fny: f32 = (d_uny - uny * u_dot) * inv_nh;
                            let d_fnz: f32 = (d_unz - unz * u_dot) * inv_nh;
                            let de1x: f32 = e2y * d_fnz - e2z * d_fny;
                            let de1y: f32 = e2z * d_fnx - e2x * d_fnz;
                            let de1z: f32 = e2x * d_fny - e2y * d_fnx;
                            let de2x: f32 = d_fny * e1z - d_fnz * e1y;
                            let de2y: f32 = d_fnz * e1x - d_fnx * e1z;
                            let de2z: f32 = d_fnx * e1y - d_fny * e1x;
                            d_verts.atomic_add(i0 * 3 + 0, -de1x - de2x);
                            d_verts.atomic_add(i0 * 3 + 1, -de1y - de2y);
                            d_verts.atomic_add(i0 * 3 + 2, -de1z - de2z);
                            d_verts.atomic_add(i1 * 3 + 0, de1x);
                            d_verts.atomic_add(i1 * 3 + 1, de1y);
                            d_verts.atomic_add(i1 * 3 + 2, de1z);
                            d_verts.atomic_add(i2 * 3 + 0, de2x);
                            d_verts.atomic_add(i2 * 3 + 1, de2y);
                            d_verts.atomic_add(i2 * 3 + 2, de2z);
                        }
                    }

                    l_rem_r -= br * er + dir_r;
                    l_rem_g -= bg * eg + dir_g;
                    l_rem_b -= bb * eb + dir_b;
                }

                br = br * ar; bg = bg * ag; bb = bb * ab;
                rng = pt_hash(rng);
                let u1: f32 = pt_rand01(rng);
                rng = pt_hash(rng);
                let u2: f32 = pt_rand01(rng);
                let rr: f32 = sqrt(max(u1, 1.0e-7));
                let phi: f32 = two_pi * u2;
                let lx_h: f32 = rr * cos(phi);
                let ly_h: f32 = rr * sin(phi);
                let lz_h: f32 = sqrt(max(1.0 - u1, 1.0e-7));
                var upx: f32 = 0.0; var upy: f32 = 1.0; var upz: f32 = 0.0;
                if (abs(hny) >= 0.95) { upx = 1.0; upy = 0.0; }
                let ttx: f32 = upy * hnz - upz * hny;
                let tty: f32 = upz * hnx - upx * hnz;
                let ttz: f32 = upx * hny - upy * hnx;
                let inv_t: f32 = 1.0 / sqrt(ttx * ttx + tty * tty + ttz * ttz + 1.0e-12);
                let tx_h: f32 = ttx * inv_t; let ty_h: f32 = tty * inv_t; let tz_h: f32 = ttz * inv_t;
                let bx_h: f32 = hny * tz_h - hnz * ty_h;
                let by_h: f32 = hnz * tx_h - hnx * tz_h;
                let bz_h: f32 = hnx * ty_h - hny * tx_h;
                let ndx: f32 = tx_h * lx_h + bx_h * ly_h + hnx * lz_h;
                let ndy: f32 = ty_h * lx_h + by_h * ly_h + hny * lz_h;
                let ndz: f32 = tz_h * lx_h + bz_h * ly_h + hnz * lz_h;
                let inv_nd: f32 = 1.0 / sqrt(ndx * ndx + ndy * ndy + ndz * ndz + 1.0e-12);
                rox = hpx + hnx * 1.0e-3; roy = hpy + hny * 1.0e-3; roz = hpz + hnz * 1.0e-3;
                rdx = ndx * inv_nd; rdy = ndy * inv_nd; rdz = ndz * inv_nd;
            }
        }
    }
}
)";

}  // namespace bro::bronze_host::diff_tape_detail
