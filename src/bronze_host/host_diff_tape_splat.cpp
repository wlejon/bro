// GPU-resident differentiable 3D EWA Gaussian splatting for DiffTape:
//   tape.splatRender(splatsTensor, cameraOrScene, width, height) -> (W*H, 4) FP32 GpuTensor
//
// Uses canonical `(N, 16)` row layout matching `GaussianSplatNode::setExternalSplatBuffer`:
//   [0..3]:  center.x, center.y, center.z, opacity
//   [4..7]:  scale.x,  scale.y,  scale.z,  0
//   [8..11]: quat.x,   quat.y,   quat.z,   quat.w
//   [12..15]: color.r, color.g,  color.b,  0
//
// `splat_project_fwd` is differentiated automatically by `brokernel::compile_vjp`
// (`splat_project_fwd_vjp`), paired with an exact O(1)-register front-to-back
// transmittance VJP in `splat_raster_bwd`.

#include "bronze_host/host_diff_tape_internal.h"
#include "bronze_host/native_scene_internal.h"
#include "scene/depth_policy.h"
#include "scene/scene_graph.h"

#include <bromath/mat.h>
#include <bromath/vec.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

constexpr const char* kSplatProjectSrc = R"(
@kernel @grid(1)
pub fn splat_project_fwd(
    g: grid<1>,
    splats: read_store<f32, 1>,
    cam: read_store<f32, 1>,
    proj_out: write_store<f32, 1>,
    n_splats: i32
) {
    let i: i32 = g.x();
    if (i >= n_splats) { return; }

    let sb: i32 = i * 16;
    let pb: i32 = i * 12;

    let px: f32 = splats[sb + 0];
    let py: f32 = splats[sb + 1];
    let pz: f32 = splats[sb + 2];
    let raw_op: f32 = splats[sb + 3];

    let raw_sx: f32 = splats[sb + 4];
    let raw_sy: f32 = splats[sb + 5];
    let raw_sz: f32 = splats[sb + 6];

    let qx0: f32 = splats[sb + 8];
    let qy0: f32 = splats[sb + 9];
    let qz0: f32 = splats[sb + 10];
    let qw0: f32 = splats[sb + 11];

    let raw_cr: f32 = splats[sb + 12];
    let raw_cg: f32 = splats[sb + 13];
    let raw_cb: f32 = splats[sb + 14];

    // Column-major view matrix in cam[0..15]
    let v00: f32 = cam[0];  let v10: f32 = cam[1];  let v20: f32 = cam[2];
    let v01: f32 = cam[4];  let v11: f32 = cam[5];  let v21: f32 = cam[6];
    let v02: f32 = cam[8];  let v12: f32 = cam[9];  let v22: f32 = cam[10];
    let v03: f32 = cam[12]; let v13: f32 = cam[13]; let v23: f32 = cam[14];

    let fx: f32 = cam[16];
    let fy: f32 = cam[17];
    let vp_w: f32 = cam[18];
    let vp_h: f32 = cam[19];

    let cx: f32 = v00 * px + v01 * py + v02 * pz + v03;
    let cy: f32 = v10 * px + v11 * py + v12 * pz + v13;
    let cz: f32 = v20 * px + v21 * py + v22 * pz + v23;

    if (cz < -0.01) {
        let q_len: f32 = sqrt(qx0 * qx0 + qy0 * qy0 + qz0 * qz0 + qw0 * qw0 + 1.0e-12);
        let inv_q: f32 = 1.0 / q_len;
        let qx: f32 = qx0 * inv_q;
        let qy: f32 = qy0 * inv_q;
        let qz: f32 = qz0 * inv_q;
        let qw: f32 = qw0 * inv_q;

        let xx: f32 = qx * qx; let yy: f32 = qy * qy; let zz: f32 = qz * qz;
        let xy: f32 = qx * qy; let xz: f32 = qx * qz; let yz: f32 = qy * qz;
        let wx: f32 = qw * qx; let wy: f32 = qw * qy; let wz: f32 = qw * qz;

        let sx: f32 = max(raw_sx, 1.0e-4);
        let sy: f32 = max(raw_sy, 1.0e-4);
        let sz: f32 = max(raw_sz, 1.0e-4);

        // RS = R(q) * diag(sx, sy, sz)
        let rs00: f32 = (1.0 - 2.0 * (yy + zz)) * sx;
        let rs10: f32 = (2.0 * (xy + wz)) * sx;
        let rs20: f32 = (2.0 * (xz - wy)) * sx;

        let rs01: f32 = (2.0 * (xy - wz)) * sy;
        let rs11: f32 = (1.0 - 2.0 * (xx + zz)) * sy;
        let rs21: f32 = (2.0 * (yz + wx)) * sy;

        let rs02: f32 = (2.0 * (xz + wy)) * sz;
        let rs12: f32 = (2.0 * (yz - wx)) * sz;
        let rs22: f32 = (1.0 - 2.0 * (xx + yy)) * sz;

        // M = W_view * RS
        let m00: f32 = v00 * rs00 + v01 * rs10 + v02 * rs20;
        let m01: f32 = v00 * rs01 + v01 * rs11 + v02 * rs21;
        let m02: f32 = v00 * rs02 + v01 * rs12 + v02 * rs22;

        let m10: f32 = v10 * rs00 + v11 * rs10 + v12 * rs20;
        let m11: f32 = v10 * rs01 + v11 * rs11 + v12 * rs21;
        let m12: f32 = v10 * rs02 + v11 * rs12 + v12 * rs22;

        let m20: f32 = v20 * rs00 + v21 * rs10 + v22 * rs20;
        let m21: f32 = v20 * rs01 + v21 * rs11 + v22 * rs21;
        let m22: f32 = v20 * rs02 + v21 * rs12 + v22 * rs22;

        // Sigma_cam = M * M^T (symmetric 3x3)
        let s00: f32 = m00 * m00 + m01 * m01 + m02 * m02;
        let s01: f32 = m00 * m10 + m01 * m11 + m02 * m12;
        let s02: f32 = m00 * m20 + m01 * m21 + m02 * m22;
        let s11: f32 = m10 * m10 + m11 * m11 + m12 * m12;
        let s12: f32 = m10 * m20 + m11 * m21 + m12 * m22;
        let s22: f32 = m20 * m20 + m21 * m21 + m22 * m22;

        // EWA 2x3 Jacobian J at (cx, cy, cz) matching draw/gaussian_splat.bk
        let inv_cz: f32 = 1.0 / cz;
        let inv_cz2: f32 = inv_cz * inv_cz;
        let j00: f32 = fx * inv_cz;
        let j02: f32 = -(fx * cx) * inv_cz2;
        let j11: f32 = fy * inv_cz;
        let j12: f32 = -(fy * cy) * inv_cz2;

        let t00: f32 = j00 * s00 + j02 * s02;
        let t01: f32 = j00 * s01 + j02 * s12;
        let t02: f32 = j00 * s02 + j02 * s22;

        let t11: f32 = j11 * s11 + j12 * s12;
        let t12: f32 = j11 * s12 + j12 * s22;

        let a: f32 = t00 * j00 + t02 * j02 + 0.3;
        let b: f32 = t01 * j11 + t02 * j12;
        let d: f32 = t11 * j11 + t12 * j12 + 0.3;

        // The splat's area on screen before the 0.3 px^2 pixel filter widened
        // it, |ax x ay| of its screen axes: it is as much fainter as it is wider.
        let ax0: f32 = j00 * m00 + j02 * m20;
        let ax1: f32 = j00 * m01 + j02 * m21;
        let ax2: f32 = j00 * m02 + j02 * m22;
        let ay0: f32 = j11 * m10 + j12 * m20;
        let ay1: f32 = j11 * m11 + j12 * m21;
        let ay2: f32 = j11 * m12 + j12 * m22;
        let n0: f32 = ax1 * ay2 - ax2 * ay1;
        let n1: f32 = ax2 * ay0 - ax0 * ay2;
        let n2: f32 = ax0 * ay1 - ax1 * ay0;

        let det: f32 = max(a * d - b * b, 1.0e-12);
        let keep: f32 = min(sqrt((n0 * n0 + n1 * n1 + n2 * n2 + 1.0e-12) / det), 1.0);
        let inv_det: f32 = 1.0 / det;
        let cx_i: f32 = d * inv_det;
        let cy_i: f32 = -b * inv_det;
        let cz_i: f32 = a * inv_det;

        let mx: f32 = 0.5 * vp_w - fx * cx * inv_cz;
        let my: f32 = 0.5 * vp_h - fy * cy * inv_cz;

        let mid: f32 = 0.5 * (a + d);
        let disc: f32 = sqrt(max(mid * mid - det, 0.0));
        let rad: f32 = 3.0 * sqrt(max(mid + disc, 0.0));

        let op: f32 = clamp(raw_op, 0.0, 1.0) * keep;
        // (Colours are carried as given, of either sign, so a pass can draw
        // depth, normals or any per-splat value as well as light.)
        let cr: f32 = raw_cr;
        let cg: f32 = raw_cg;
        let cb: f32 = raw_cb;

        proj_out[pb + 0] = cz;
        proj_out[pb + 1] = mx;
        proj_out[pb + 2] = my;
        proj_out[pb + 3] = rad;
        proj_out[pb + 4] = cx_i;
        proj_out[pb + 5] = cy_i;
        proj_out[pb + 6] = cz_i;
        proj_out[pb + 7] = op;
        proj_out[pb + 8] = cr;
        proj_out[pb + 9] = cg;
        proj_out[pb + 10] = cb;
        proj_out[pb + 11] = 1.0;
    } else {
        proj_out[pb + 0] = 0.0;
        proj_out[pb + 1] = 0.0;
        proj_out[pb + 2] = 0.0;
        proj_out[pb + 3] = 0.0;
        proj_out[pb + 4] = 0.0;
        proj_out[pb + 5] = 0.0;
        proj_out[pb + 6] = 0.0;
        proj_out[pb + 7] = 0.0;
        proj_out[pb + 8] = 0.0;
        proj_out[pb + 9] = 0.0;
        proj_out[pb + 10] = 0.0;
        proj_out[pb + 11] = 0.0;
    }
}
)";

constexpr const char* kSplatRasterSrc = R"(
@kernel @grid(1)
pub fn splat_sort_init(
    g: grid<1>,
    proj: read_store<f32, 1>,
    sort_keys: write_store<f32, 1>,
    sort_idx: write_store<i32, 1>,
    n_splats: i32,
    padded: i32
) {
    let i: i32 = g.x();
    if (i >= padded) { return; }
    if (i < n_splats) {
        let valid: f32 = proj[i * 12 + 11];
        if (valid > 0.5) {
            // Ascending by -cam.z => smallest depth (nearest splat) first (front-to-back).
            sort_keys[i] = -proj[i * 12 + 0];
            sort_idx[i] = i;
        } else {
            sort_keys[i] = 1.0e30;
            sort_idx[i] = -1;
        }
    } else {
        sort_keys[i] = 1.0e30;
        sort_idx[i] = -1;
    }
}

@kernel @grid(1)
pub fn splat_sort_step(
    g: grid<1>,
    sort_keys: rw_store<f32, 1>,
    sort_idx: rw_store<i32, 1>,
    padded: i32,
    j_step: i32,
    k_stage: i32
) {
    let tid: i32 = g.x();
    if (tid >= padded) { return; }
    let ixj: i32 = tid ^ j_step;
    if (ixj <= tid || ixj >= padded) { return; }

    let ka: f32 = sort_keys[tid];
    let kb: f32 = sort_keys[ixj];
    let asc: bool = (tid & k_stage) == 0;
    if ((asc && ka > kb) || (!asc && ka < kb)) {
        let ia: i32 = sort_idx[tid];
        let ib: i32 = sort_idx[ixj];
        sort_keys[tid] = kb;
        sort_keys[ixj] = ka;
        sort_idx[tid] = ib;
        sort_idx[ixj] = ia;
    }
}

// The tiles a splat's square reaches along one axis, first and last, a pixel
// to spare; first past last when it is off the image.
fn tiles_along(at: f32, rad: f32, pixels: i32, tile: i32) -> vec2<i32> {
    let lo: f32 = at - rad - 1.0;
    let hi: f32 = at + rad + 1.0;
    if (hi < 0.0 || lo > (pixels as f32)) { return vec2<i32>(1, 0); }
    let last: f32 = (pixels - 1) as f32;
    return vec2<i32>((clamp(lo, 0.0, last) as i32) / tile, (clamp(hi, 0.0, last) as i32) / tile);
}

@kernel @grid(1)
pub fn splat_tile_count(
    g: grid<1>,
    proj: read_store<f32, 1>,
    sort_idx: read_store<i32, 1>,
    counts: rw_store<i32, 1>,
    n_splats: i32,
    width: i32,
    height: i32,
    tile: i32
) {
    let k: i32 = g.x();
    if (k >= n_splats) { return; }
    let idx: i32 = sort_idx[k];
    if (idx < 0) { return; }
    let across: i32 = (width + tile - 1) / tile;
    let xs: vec2<i32> = tiles_along(proj[idx * 12 + 1], proj[idx * 12 + 3], width, tile);
    let ys: vec2<i32> = tiles_along(proj[idx * 12 + 2], proj[idx * 12 + 3], height, tile);
    for (var y: i32 = ys.x; y <= ys.y; y += 1) {
        for (var x: i32 = xs.x; x <= xs.y; x += 1) { counts.atomic_add(y * across + x, 1); }
    }
}

// Each splat's place in the depth order, into the tiles it reaches; `cursor`
// holds where each tile's next one goes.
@kernel @grid(1)
pub fn splat_tile_fill(
    g: grid<1>,
    proj: read_store<f32, 1>,
    sort_idx: read_store<i32, 1>,
    cursor: rw_store<i32, 1>,
    tile_splats: rw_store<i32, 1>,
    n_splats: i32,
    width: i32,
    height: i32,
    tile: i32
) {
    let k: i32 = g.x();
    if (k >= n_splats) { return; }
    let idx: i32 = sort_idx[k];
    if (idx < 0) { return; }
    let across: i32 = (width + tile - 1) / tile;
    let xs: vec2<i32> = tiles_along(proj[idx * 12 + 1], proj[idx * 12 + 3], width, tile);
    let ys: vec2<i32> = tiles_along(proj[idx * 12 + 2], proj[idx * 12 + 3], height, tile);
    for (var y: i32 = ys.x; y <= ys.y; y += 1) {
        for (var x: i32 = xs.x; x <= xs.y; x += 1) {
            let at: i32 = cursor.atomic_add(y * across + x, 1);
            tile_splats[at] = k;
        }
    }
}

// A tile's places put in order (a heap sort: the fill leaves them in any),
// then each turned into the splat that has it.
@kernel @grid(1)
pub fn splat_tile_order(
    g: grid<1>,
    tile_starts: read_store<i32, 1>,
    sort_idx: read_store<i32, 1>,
    tile_splats: rw_store<i32, 1>,
    n_tiles: i32
) {
    let t: i32 = g.x();
    if (t >= n_tiles) { return; }
    let base: i32 = tile_starts[t];
    let n: i32 = tile_starts[t + 1] - base;
    var start: i32 = n / 2;
    var end: i32 = n;
    while (end > 1) {
        var v: i32 = 0;
        if (start > 0) {
            start -= 1;
            v = tile_splats[base + start];
        } else {
            end -= 1;
            v = tile_splats[base + end];
            tile_splats[base + end] = tile_splats[base];
            if (end == 1) {
                tile_splats[base] = v;
                break;
            }
        }
        var hole: i32 = start;
        while (hole * 2 + 1 < end) {
            var child: i32 = hole * 2 + 1;
            var c: i32 = tile_splats[base + child];
            if (child + 1 < end) {
                let other: i32 = tile_splats[base + child + 1];
                if (other > c) {
                    child += 1;
                    c = other;
                }
            }
            if (c <= v) { break; }
            tile_splats[base + hole] = c;
            hole = child;
        }
        tile_splats[base + hole] = v;
    }
    for (var i: i32 = 0; i < n; i += 1) { tile_splats[base + i] = sort_idx[tile_splats[base + i]]; }
}

// (Groups of 256: of 64, a picture of 2048 x 2048 is one more than the 65535
// groups a dispatch may be.)
@kernel @grid(1) @workgroup_size(256, 1, 1)
pub fn splat_raster_fwd(
    g: grid<1>,
    proj: read_store<f32, 1>,
    tile_starts: read_store<i32, 1>,
    tile_splats: read_store<i32, 1>,
    cam: read_store<f32, 1>,
    out_img: write_store<f32, 1>,
    out_T: write_store<f32, 1>,
    width: i32,
    first: i32,
    last_pix: i32,
    tile: i32
) {
    let pix: i32 = first + g.x();
    if (pix >= last_pix) { return; }

    let px: f32 = ((pix % width) as f32) + 0.5;
    let py: f32 = ((pix / width) as f32) + 0.5;

    var acc_r: f32 = 0.0;
    var acc_g: f32 = 0.0;
    var acc_b: f32 = 0.0;
    var T: f32 = 1.0;

    let t_at: i32 = (pix / width) / tile * ((width + tile - 1) / tile) + (pix % width) / tile;
    let last: i32 = tile_starts[t_at + 1];
    for (var k: i32 = tile_starts[t_at]; k < last; k += 1) {
        let pb: i32 = tile_splats[k] * 12;
        let mx: f32 = proj[pb + 1];
        let my: f32 = proj[pb + 2];
        let rad: f32 = proj[pb + 3];
        let dx: f32 = px - mx;
        let dy: f32 = py - my;
        if (abs(dx) > rad || abs(dy) > rad) { continue; }

        let cx_i: f32 = proj[pb + 4];
        let cy_i: f32 = proj[pb + 5];
        let cz_i: f32 = proj[pb + 6];
        let power: f32 = -0.5 * (cx_i * dx * dx + 2.0 * cy_i * dx * dy + cz_i * dy * dy);
        if (power > 0.0) { continue; }

        let op: f32 = proj[pb + 7];
        let g_val: f32 = exp(power);
        if (g_val < (1.0 / 255.0)) { continue; }
        let alpha_raw: f32 = op * g_val;
        let alpha: f32 = min(alpha_raw, 0.999);

        let w: f32 = T * alpha;
        acc_r += w * proj[pb + 8];
        acc_g += w * proj[pb + 9];
        acc_b += w * proj[pb + 10];
        T = T * (1.0 - alpha);
        if (T < 1.0e-4) { break; }
    }

    let bg_r: f32 = cam[20];
    let bg_g: f32 = cam[21];
    let bg_b: f32 = cam[22];
    let bg_a: f32 = cam[23];
    let ob: i32 = pix * 4;
    out_img[ob + 0] = acc_r + T * bg_r;
    out_img[ob + 1] = acc_g + T * bg_g;
    out_img[ob + 2] = acc_b + T * bg_b;
    out_img[ob + 3] = 1.0 - T + T * bg_a;
    out_T[pix] = T;
}

@kernel @grid(1) @workgroup_size(256, 1, 1)
pub fn splat_raster_bwd(
    g: grid<1>,
    proj: read_store<f32, 1>,
    tile_starts: read_store<i32, 1>,
    tile_splats: read_store<i32, 1>,
    cam: read_store<f32, 1>,
    out_img: read_store<f32, 1>,
    out_T: read_store<f32, 1>,
    d_out_img: read_store<f32, 1>,
    d_proj: rw_store<f32, 1>,
    width: i32,
    first: i32,
    last_pix: i32,
    tile: i32
) {
    let pix: i32 = first + g.x();
    if (pix >= last_pix) { return; }

    let ob: i32 = pix * 4;
    let dL_r: f32 = d_out_img[ob + 0];
    let dL_g: f32 = d_out_img[ob + 1];
    let dL_b: f32 = d_out_img[ob + 2];
    let dL_a: f32 = d_out_img[ob + 3];
    if (dL_r == 0.0 && dL_g == 0.0 && dL_b == 0.0 && dL_a == 0.0) { return; }

    let final_r: f32 = out_img[ob + 0];
    let final_g: f32 = out_img[ob + 1];
    let final_b: f32 = out_img[ob + 2];
    let T_final: f32 = out_T[pix];
    let bg_a: f32 = cam[23];

    let px: f32 = ((pix % width) as f32) + 0.5;
    let py: f32 = ((pix / width) as f32) + 0.5;

    var pref_r: f32 = 0.0;
    var pref_g: f32 = 0.0;
    var pref_b: f32 = 0.0;
    var T: f32 = 1.0;

    let t_at: i32 = (pix / width) / tile * ((width + tile - 1) / tile) + (pix % width) / tile;
    let last: i32 = tile_starts[t_at + 1];
    for (var k: i32 = tile_starts[t_at]; k < last; k += 1) {
        let pb: i32 = tile_splats[k] * 12;
        let mx: f32 = proj[pb + 1];
        let my: f32 = proj[pb + 2];
        let rad: f32 = proj[pb + 3];
        let dx: f32 = px - mx;
        let dy: f32 = py - my;
        if (abs(dx) > rad || abs(dy) > rad) { continue; }

        let cx_i: f32 = proj[pb + 4];
        let cy_i: f32 = proj[pb + 5];
        let cz_i: f32 = proj[pb + 6];
        let power: f32 = -0.5 * (cx_i * dx * dx + 2.0 * cy_i * dx * dy + cz_i * dy * dy);
        if (power > 0.0) { continue; }

        let op: f32 = proj[pb + 7];
        let g_val: f32 = exp(power);
        if (g_val < (1.0 / 255.0)) { continue; }
        let alpha_raw: f32 = op * g_val;
        let alpha: f32 = min(alpha_raw, 0.999);
        let one_minus_a: f32 = 1.0 - alpha;

        let cr: f32 = proj[pb + 8];
        let cg: f32 = proj[pb + 9];
        let cb: f32 = proj[pb + 10];
        let w: f32 = T * alpha;

        if (dL_r != 0.0) { d_proj.atomic_add(pb + 8, dL_r * w); }
        if (dL_g != 0.0) { d_proj.atomic_add(pb + 9, dL_g * w); }
        if (dL_b != 0.0) { d_proj.atomic_add(pb + 10, dL_b * w); }

        let after_r: f32 = final_r - pref_r - w * cr;
        let after_g: f32 = final_g - pref_g - w * cg;
        let after_b: f32 = final_b - pref_b - w * cb;

        let inv_oma: f32 = 1.0 / one_minus_a;
        let dL_da: f32 = dL_r * (T * cr - after_r * inv_oma)
                       + dL_g * (T * cg - after_g * inv_oma)
                       + dL_b * (T * cb - after_b * inv_oma)
                       + dL_a * (T_final * (1.0 - bg_a) * inv_oma);

        if (alpha_raw < 0.999 && dL_da != 0.0) {
            d_proj.atomic_add(pb + 7, dL_da * g_val);
            let dL_dpow: f32 = dL_da * alpha_raw;
            d_proj.atomic_add(pb + 4, dL_dpow * (-0.5 * dx * dx));
            d_proj.atomic_add(pb + 5, dL_dpow * (-dx * dy));
            d_proj.atomic_add(pb + 6, dL_dpow * (-0.5 * dy * dy));
            d_proj.atomic_add(pb + 1, dL_dpow * (cx_i * dx + cy_i * dy));
            d_proj.atomic_add(pb + 2, dL_dpow * (cy_i * dx + cz_i * dy));
        }

        pref_r += w * cr;
        pref_g += w * cg;
        pref_b += w * cb;
        T = T * one_minus_a;
        if (T < 1.0e-4) { break; }
    }
}
)";

struct SplatKernelSet {
    std::shared_ptr<const brokernel::CompileResult> projMod;
    std::shared_ptr<const brokernel::CompileResult> projVjpMod;
    std::shared_ptr<const brokernel::CompileResult> rasterMod;
    const brokernel::CompiledKernel* projFwd = nullptr;
    const brokernel::CompiledKernel* projVjp = nullptr;
    const brokernel::CompiledKernel* sortInit = nullptr;
    const brokernel::CompiledKernel* sortStep = nullptr;
    const brokernel::CompiledKernel* tileCount = nullptr;
    const brokernel::CompiledKernel* tileFill = nullptr;
    const brokernel::CompiledKernel* tileOrder = nullptr;
    const brokernel::CompiledKernel* rasterFwd = nullptr;
    const brokernel::CompiledKernel* rasterBwd = nullptr;
};

const SplatKernelSet* getSplatKernels(std::string* err) {
    static std::mutex s_mu;
    static SplatKernelSet s_set;
    static bool s_ready = false;
    std::lock_guard<std::mutex> lock(s_mu);
    if (s_ready) return &s_set;

    brokernel::Compiler compiler;
    brokernel::CompileOptions copts;
    copts.compile_cpu = true;
    copts.compile_all_functions = true;

    auto pm = std::make_shared<brokernel::CompileResult>(
        compiler.compile_source(kSplatProjectSrc, "diff_tape_splat_proj.bk", copts));
    if (!pm->ok) {
        if (err) *err = "splat_project_fwd compile failed: " + pm->diagnostics.format_all();
        return nullptr;
    }
    brokernel::CompileResult::VjpOptions vopts;
    vopts.store_params = {"splats"};
    vopts.grid_dim = 1u;
    auto pvm = std::make_shared<brokernel::CompileResult>(
        pm->compile_vjp("splat_project_fwd", vopts));
    if (!pvm->ok) {
        if (err) *err = "splat_project_fwd VJP synthesis failed: " + pvm->diagnostics.format_all();
        return nullptr;
    }
    auto rm = std::make_shared<brokernel::CompileResult>(
        compiler.compile_source(kSplatRasterSrc, "diff_tape_splat_raster.bk", copts));
    if (!rm->ok) {
        if (err) *err = "splat_raster compile failed: " + rm->diagnostics.format_all();
        return nullptr;
    }

    s_set.projFwd = pm->find_kernel("splat_project_fwd");
    s_set.projVjp = pvm->find_kernel("splat_project_fwd_vjp");
    if (!s_set.projVjp && !pvm->kernels.empty()) s_set.projVjp = &pvm->kernels.front();
    s_set.sortInit = rm->find_kernel("splat_sort_init");
    s_set.sortStep = rm->find_kernel("splat_sort_step");
    s_set.tileCount = rm->find_kernel("splat_tile_count");
    s_set.tileFill = rm->find_kernel("splat_tile_fill");
    s_set.tileOrder = rm->find_kernel("splat_tile_order");
    s_set.rasterFwd = rm->find_kernel("splat_raster_fwd");
    s_set.rasterBwd = rm->find_kernel("splat_raster_bwd");
    if (!s_set.projFwd || !s_set.projVjp || !s_set.sortInit || !s_set.sortStep ||
        !s_set.tileCount || !s_set.tileFill || !s_set.tileOrder || !s_set.rasterFwd || !s_set.rasterBwd) {
        if (err) *err = "missing compiled splat kernel entry point";
        return nullptr;
    }
    s_set.projMod = std::move(pm);
    s_set.projVjpMod = std::move(pvm);
    s_set.rasterMod = std::move(rm);
    s_ready = true;
    return &s_set;
}

uint32_t nextPow2AtLeast2(uint32_t n) {
    uint32_t p = 2u;
    while (p < n && p < (1u << 24u)) p <<= 1u;
    return p;
}

// The image's rows in bands of about equal work, `starts` being where each
// tile's list starts. A system stops a dispatch that keeps the GPU from its
// other work for long (macOS after some tenths of a second, when the screen is
// waiting), so both the forward and backward passes give it a band at a time.
std::vector<int> splatBands(std::span<const int32_t> starts, int width, int height, int tile) {
    constexpr int64_t kMaxAsked = int64_t(1) << 28; // pixels times the splats each asks
    const int across = (width + tile - 1) / tile;
    std::vector<int> bands{0};
    int64_t asked = 0;
    for (int y = 0; y < height; ++y) {
        const size_t row = static_cast<size_t>(y / tile) * across;
        const int64_t here = int64_t(starts[row + across] - starts[row]) * tile;
        if (asked > 0 && asked + here > kMaxAsked) {
            bands.push_back(y);
            asked = 0;
        }
        asked += here;
    }
    bands.push_back(height);
    return bands;
}

// Which splats reach each tile of the image, nearest first, so a pixel asks
// only those. Tiles grow until the lists fit: wide splats reach every tile.
bool listSplatsByTile(const SplatKernelSet& ks, SplatRenderOpData& data, brotensor::Device dev, std::string* err) {
    constexpr int kTile = 16;
    constexpr int64_t kMaxListed = int64_t(1) << 26;
    auto tItem = [](brotensor::Tensor* t) { KernelDispatchItem it; it.tensor = t; return it; };
    auto iItem = [](int32_t v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
    const brokernel::GridShape bySplat(static_cast<uint32_t>(data.splatCount));

    for (int tile = kTile;; tile *= 2) {
        const int tiles = ((data.width + tile - 1) / tile) * ((data.height + tile - 1) / tile);
        brotensor::Tensor counts = brotensor::Tensor::zeros_on(dev, tiles, 1, brotensor::Dtype::INT32);
        const std::array<KernelDispatchItem, 7> countItems = {
            tItem(&data.projBuf), tItem(&data.sortIdx), tItem(&counts), iItem(data.splatCount),
            iItem(data.width), iItem(data.height), iItem(tile),
        };
        if (!dispatchCompiledKernelOnTensors(*ks.tileCount, bySplat, countItems, false, err)) return false;
        std::vector<int32_t> starts(static_cast<size_t>(tiles) + 1);
        counts.copy_to_host_raw(starts.data(), static_cast<size_t>(tiles) * sizeof(int32_t));
        int64_t listed = 0;
        for (int t = 0; t < tiles; ++t) {
            const int32_t here = starts[t];
            starts[t] = static_cast<int32_t>(std::min<int64_t>(listed, INT32_MAX));
            listed += here;
        }
        if (listed > kMaxListed && tiles > 1) continue;
        starts[tiles] = static_cast<int32_t>(listed);

        data.tileSize = tile;
        data.bands = splatBands(starts, data.width, data.height, tile);
        data.tileStarts = brotensor::Tensor::from_raw_bytes_on(
            dev, starts.data(), tiles + 1, 1, brotensor::Dtype::INT32, starts.size() * sizeof(int32_t));
        brotensor::Tensor cursor = brotensor::Tensor::from_raw_bytes_on(
            dev, starts.data(), tiles + 1, 1, brotensor::Dtype::INT32, starts.size() * sizeof(int32_t));
        data.tileSplats = brotensor::Tensor::empty_on(
            dev, static_cast<int>(std::max<int64_t>(listed, 1)), 1, brotensor::Dtype::INT32);
        const std::array<KernelDispatchItem, 8> fillItems = {
            tItem(&data.projBuf), tItem(&data.sortIdx), tItem(&cursor), tItem(&data.tileSplats),
            iItem(data.splatCount), iItem(data.width), iItem(data.height), iItem(tile),
        };
        if (!dispatchCompiledKernelOnTensors(*ks.tileFill, bySplat, fillItems, false, err)) return false;
        const std::array<KernelDispatchItem, 4> orderItems = {
            tItem(&data.tileStarts), tItem(&data.sortIdx), tItem(&data.tileSplats), iItem(tiles),
        };
        return dispatchCompiledKernelOnTensors(*ks.tileOrder, brokernel::GridShape(static_cast<uint32_t>(tiles)),
                                               orderItems, false, err);
    }
}

bool readVec3Opt(Value obj, const char* key, bromath::Vec3& out) {
    Value v = ev::getProperty(obj, key);
    if (!ev::isObject(v)) return false;
    std::vector<float> tmp;
    if (!readSceneFloats(v, tmp) || tmp.size() < 3) return false;
    out = {tmp[0], tmp[1], tmp[2]};
    return true;
}

bromath::Mat4 flipToVulkanClip(const bromath::Mat4& proj) {
    bromath::Mat4 out = proj;
    for (int c = 0; c < 4; ++c) out.at(1, c) = -out.at(1, c);
    return out;
}

bool parseSplatCamera(Value camVal, int width, int height, std::array<float, 24>& outCam, std::string& err) {
    outCam.fill(0.0f);
    const float aspect = static_cast<float>(width) / static_cast<float>(std::max(height, 1));
    bromath::Mat4 view = bromath::midentity();
    bromath::Mat4 proj = flipToVulkanClip(scene::makePerspective(50.0f * 3.14159265f / 180.0f, aspect, 0.1f, 100.0f));
    float bg[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    if (scene::SceneGraph* g = unwrapSceneGraph(camVal)) {
        view = g->viewMatrix();
        if (g->cameraIsPerspective()) {
            proj = flipToVulkanClip(
                scene::makePerspective(g->viewFovY(), aspect, g->cameraNearZ(), g->cameraFarZ()));
        } else {
            proj = flipToVulkanClip(g->projectionMatrix());
        }
    } else if (ev::isObject(camVal)) {
        ev::Persistent root(camVal);
        std::vector<float> viewArr, projArr;
        if (readSceneFloats(ev::getProperty(root.get(), "view"), viewArr) && viewArr.size() >= 16) {
            std::memcpy(view.data, viewArr.data(), 16 * sizeof(float));
        } else {
            bromath::Vec3 eye{0.0f, 0.0f, 4.0f};
            bromath::Vec3 target{0.0f, 0.0f, 0.0f};
            bromath::Vec3 up{0.0f, 1.0f, 0.0f};
            if (!readVec3Opt(root.get(), "position", eye)) readVec3Opt(root.get(), "eye", eye);
            readVec3Opt(root.get(), "target", target);
            readVec3Opt(root.get(), "up", up);
            view = bromath::mlookAt(eye, target, up);
        }
        if (readSceneFloats(ev::getProperty(root.get(), "proj"), projArr) && projArr.size() >= 16) {
            std::memcpy(proj.data, projArr.data(), 16 * sizeof(float));
        } else {
            double fov = readOptDouble(root.get(), "fovY", -1.0);
            if (!(fov > 0.0)) fov = readOptDouble(root.get(), "fov", 50.0);
            if (fov > 3.2) fov = fov * (3.14159265358979323846 / 180.0);
            const float nearZ = static_cast<float>(std::max(1e-4, readOptDouble(root.get(), "near", 0.1)));
            const float farZ = static_cast<float>(std::max(nearZ + 0.1, readOptDouble(root.get(), "far", 100.0)));
            proj = flipToVulkanClip(scene::makePerspective(static_cast<float>(fov), aspect, nearZ, farZ));
        }
        std::vector<float> bgArr;
        if (readSceneFloats(ev::getProperty(root.get(), "background"), bgArr) && bgArr.size() >= 3) {
            bg[0] = bgArr[0];
            bg[1] = bgArr[1];
            bg[2] = bgArr[2];
            bg[3] = bgArr.size() >= 4 ? bgArr[3] : 1.0f;
        }
    } else {
        err = "camera argument must be a SceneGraph or camera options object";
        return false;
    }

    std::memcpy(outCam.data(), view.data, 16 * sizeof(float));
    outCam[16] = 0.5f * static_cast<float>(width) * std::fabs(proj.data[0]);
    outCam[17] = 0.5f * static_cast<float>(height) * proj.data[5];
    outCam[18] = static_cast<float>(width);
    outCam[19] = static_cast<float>(height);
    outCam[20] = bg[0];
    outCam[21] = bg[1];
    outCam[22] = bg[2];
    outCam[23] = bg[3];
    return true;
}

} // namespace

bool parseSplatCameraPublic(Value camVal, int width, int height, std::array<float, 24>& outCam, std::string& err) {
    return parseSplatCamera(camVal, width, height, outCam, err);
}

Value executeGpuSplatRender(DiffTapeState& st, Value splatsJs, brotensor::Tensor* splats,
                            const std::array<float, 24>& camArr, int width, int height) {
    std::string err;
    const SplatKernelSet* ks = getSplatKernels(&err);
    if (!ks) return ev::throwError("DiffTape.splatRender: " + err);
    try {
        const brotensor::Device dev = splats->device;
        const int nSplats = splats->rows;
        const uint32_t padded = nextPow2AtLeast2(static_cast<uint32_t>(nSplats));
        const int totalPixels = width * height;

        auto data = std::make_shared<SplatRenderOpData>();
        data->width = width;
        data->height = height;
        data->splatCount = nSplats;
        data->camParams = brotensor::Tensor::from_host_on(dev, camArr.data(), 24, 1);
        data->projBuf = brotensor::Tensor::zeros_on(dev, nSplats, 12, brotensor::Dtype::FP32);
        data->sortKeys = brotensor::Tensor::empty_on(dev, static_cast<int>(padded), 1, brotensor::Dtype::FP32);
        data->sortIdx = brotensor::Tensor::empty_on(dev, static_cast<int>(padded), 1, brotensor::Dtype::INT32);
        data->outT = brotensor::Tensor::empty_on(dev, totalPixels, 1, brotensor::Dtype::FP32);

        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st.allocArenaOutput(dev, totalPixels, 4, brotensor::Dtype::FP32, outPtr);

        auto tItem = [](brotensor::Tensor* t) { KernelDispatchItem it; it.tensor = t; return it; };
        auto iItem = [](int32_t v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };

        const std::array<KernelDispatchItem, 4> projItems = {
            tItem(splats), tItem(&data->camParams), tItem(&data->projBuf), iItem(nSplats),
        };
        if (!dispatchCompiledKernelOnTensors(*ks->projFwd, brokernel::GridShape(static_cast<uint32_t>(nSplats)), projItems, false, &err)) {
            return ev::throwError("DiffTape.splatRender: projFwd failed: " + err);
        }

        const std::array<KernelDispatchItem, 5> initItems = {
            tItem(&data->projBuf), tItem(&data->sortKeys), tItem(&data->sortIdx),
            iItem(nSplats), iItem(static_cast<int32_t>(padded)),
        };
        if (!dispatchCompiledKernelOnTensors(*ks->sortInit, brokernel::GridShape(padded), initItems, false, &err)) {
            return ev::throwError("DiffTape.splatRender: sortInit failed: " + err);
        }
        for (uint32_t k = 2u; k <= padded; k <<= 1u) {
            for (uint32_t j = k >> 1u; j > 0u; j >>= 1u) {
                const std::array<KernelDispatchItem, 5> stepItems = {
                    tItem(&data->sortKeys), tItem(&data->sortIdx),
                    iItem(static_cast<int32_t>(padded)),
                    iItem(static_cast<int32_t>(j)),
                    iItem(static_cast<int32_t>(k)),
                };
                if (!dispatchCompiledKernelOnTensors(*ks->sortStep, brokernel::GridShape(padded), stepItems, false, &err)) {
                    return ev::throwError("DiffTape.splatRender: sortStep failed: " + err);
                }
            }
        }

        if (!listSplatsByTile(*ks, *data, dev, &err)) {
            return ev::throwError("DiffTape.splatRender: tiling failed: " + err);
        }
        // Submit tiling separately from rasterFwd bands so no single command buffer trips the GPU watchdog.
        if (data->bands.size() > 2) brotensor::sync(dev);
        for (size_t b = 0; b + 1 < data->bands.size(); ++b) {
            const int first = data->bands[b] * width, last = data->bands[b + 1] * width;
            const std::array<KernelDispatchItem, 10> rastItems = {
                tItem(&data->projBuf), tItem(&data->tileStarts), tItem(&data->tileSplats), tItem(&data->camParams),
                tItem(outPtr), tItem(&data->outT), iItem(width), iItem(first), iItem(last), iItem(data->tileSize),
            };
            if (!dispatchCompiledKernelOnTensors(*ks->rasterFwd, brokernel::GridShape(static_cast<uint32_t>(last - first)), rastItems, false, &err)) {
                return ev::throwError("DiffTape.splatRender: rasterFwd failed: " + err);
            }
            if (data->bands.size() > 2) brotensor::sync(dev);
        }

        const int inSlot = st.ensureSlot(splatsJs, splats);
        const int outSlot = st.ensureSlot(outVal, outPtr, st.slots[inSlot].requiresGrad);
        TapeOp op;
        op.kind = OpKind::SplatRender;
        op.in0 = inSlot;
        op.outSlot = outSlot;
        op.splatData = std::move(data);
        if (st.recording) st.ops.push_back(std::move(op));
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.splatRender: ") + ex.what());
    }
}

Value js_tapeSplatRender(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.splatRender");
    if (args.size() < 4 || !ev::isNumber(args[2]) || !ev::isNumber(args[3])) {
        return ev::throwTypeError("DiffTape.splatRender: expects (splatsTensor, cameraOrScene, width, height)");
    }
    brotensor::Tensor* splats = requireTapeTensor(args[0], "DiffTape.splatRender");
    if (splats->dtype != brotensor::Dtype::FP32 || splats->cols != 16 || splats->rows <= 0) {
        return ev::throwRangeError("DiffTape.splatRender: splatsTensor must be an (N, 16) FP32 tensor with N > 0");
    }
    const int width = static_cast<int>(ev::toDouble(args[2]));
    const int height = static_cast<int>(ev::toDouble(args[3]));
    if (width <= 0 || height <= 0 || width > 2048 || height > 2048) {
        return ev::throwRangeError("DiffTape.splatRender: width and height must be in [1, 2048]");
    }

    std::array<float, 24> camArr{};
    std::string err;
    if (!parseSplatCamera(args[1], width, height, camArr, err)) {
        return ev::throwTypeError("DiffTape.splatRender: " + err);
    }
    return executeGpuSplatRender(*st, args[0], splats, camArr, width, height);
}

bool backwardSplatRenderOp(DiffTapeState& st, const TapeOp& op, std::string* err) {
    if (op.outSlot < 0 || op.in0 < 0 || !op.splatData) return true;
    if (!st.slots[op.outSlot].hasGrad || !st.slots[op.in0].requiresGrad) return true;

    const SplatKernelSet* ks = getSplatKernels(err);
    if (!ks) return false;

    SplatRenderOpData& data = *op.splatData;
    brotensor::Tensor* splats = st.slots[op.in0].value;
    brotensor::Tensor* outImg = st.slots[op.outSlot].value;
    brotensor::Tensor& dOutImg = st.slots[op.outSlot].grad;
    const brotensor::Device dev = splats->device;
    const int nSplats = data.splatCount;

    brotensor::Tensor dProj = brotensor::Tensor::zeros_on(dev, nSplats, 12, brotensor::Dtype::FP32);
    brotensor::Tensor dSplats = brotensor::Tensor::zeros_on(dev, nSplats, 16, brotensor::Dtype::FP32);

    auto tItem = [](brotensor::Tensor* t) { KernelDispatchItem it; it.tensor = t; return it; };
    auto iItem = [](int32_t v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };

    // 1. Exact O(1)-register front-to-back transmittance VJP -> dProj
    for (size_t b = 0; b + 1 < data.bands.size(); ++b) {
        const int first = data.bands[b] * data.width, last = data.bands[b + 1] * data.width;
        const std::array<KernelDispatchItem, 12> bwdRastItems = {
            tItem(&data.projBuf), tItem(&data.tileStarts), tItem(&data.tileSplats), tItem(&data.camParams),
            tItem(outImg), tItem(&data.outT), tItem(&dOutImg), tItem(&dProj),
            iItem(data.width), iItem(first), iItem(last), iItem(data.tileSize),
        };
        if (!dispatchCompiledKernelOnTensors(*ks->rasterBwd, brokernel::GridShape(static_cast<uint32_t>(last - first)),
                                             bwdRastItems, false, err)) {
            return false;
        }
        // Each band its own submission: recorded together they would be one.
        if (data.bands.size() > 2) brotensor::sync(dev);
    }

    // 2. Automatically synthesized brokernel VJP of splat_project_fwd -> dSplats
    // VJP signature: (splats, cam, d_proj_out, n_splats, d_splats)
    const std::array<KernelDispatchItem, 5> bwdProjItems = {
        tItem(splats), tItem(&data.camParams), tItem(&dProj), iItem(nSplats), tItem(&dSplats),
    };
    if (!dispatchCompiledKernelOnTensors(*ks->projVjp, brokernel::GridShape(static_cast<uint32_t>(nSplats)), bwdProjItems, false, err)) {
        return false;
    }

    st.accumulateGrad(op.in0, dSplats);
    return true;
}

} // namespace bro::bronze_host::diff_tape_detail
