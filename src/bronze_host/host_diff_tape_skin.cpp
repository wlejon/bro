// GPU-Resident Differentiable Skeletal Skinning (`tape.skinMesh`):
// Supports both Linear Blend Skinning (`mode: 'lbs'`) and volume-preserving
// Dual-Quaternion Skinning (`mode: 'dqs'`) with exact `.bk` GPU forward and
// reverse-mode VJP kernels (zero CPU round-trip on Vulkan and Metal).
// Connects directly to `stepDynamics` (`positions`, `quaternions`) -> `skinMesh`
// -> `rasterizeMesh` / `traceMeshRays` -> visual losses.

#include "bronze_host/host_diff_tape_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

static const char* kSkinLbsSrc = R"BK(
@kernel @grid(1)
pub fn skin_lbs_fwd(
    g: grid<1>,
    rest_verts: read_store<f32, 1>,
    bone_pos: read_store<f32, 1>,
    bone_quat: read_store<f32, 1>,
    bind_pos: read_store<f32, 1>,
    joint_idx: read_store<f32, 1>,
    joint_w: read_store<f32, 1>,
    out_verts: write_store<f32, 1>,
    num_verts: i32,
    num_bones: i32
) {
    let v: i32 = g.x();
    if v >= num_verts { return; }
    let px: f32 = rest_verts[v * 3 + 0];
    let py: f32 = rest_verts[v * 3 + 1];
    let pz: f32 = rest_verts[v * 3 + 2];

    var ox: f32 = 0.0;
    var oy: f32 = 0.0;
    var oz: f32 = 0.0;
    for (var k: i32 = 0; k < 4; k += 1) {
        let w: f32 = joint_w[v * 4 + k];
        if w != 0.0 {
            let bi: i32 = clamp(joint_idx[v * 4 + k] as i32, 0, num_bones - 1);
            let qx0: f32 = bone_quat[bi * 4 + 0];
            let qy0: f32 = bone_quat[bi * 4 + 1];
            let qz0: f32 = bone_quat[bi * 4 + 2];
            let qw0: f32 = bone_quat[bi * 4 + 3];
            let inv_l: f32 = 1.0 / max(sqrt(qx0 * qx0 + qy0 * qy0 + qz0 * qz0 + qw0 * qw0), 1.0e-8);
            let qx: f32 = qx0 * inv_l;
            let qy: f32 = qy0 * inv_l;
            let qz: f32 = qz0 * inv_l;
            let qw: f32 = qw0 * inv_l;

            let lx: f32 = px - bind_pos[bi * 3 + 0];
            let ly: f32 = py - bind_pos[bi * 3 + 1];
            let lz: f32 = pz - bind_pos[bi * 3 + 2];

            // t = 2 * (q.xyz x l), r = l + qw * t + (q.xyz x t)
            let tx: f32 = 2.0 * (qy * lz - qz * ly);
            let ty: f32 = 2.0 * (qz * lx - qx * lz);
            let tz: f32 = 2.0 * (qx * ly - qy * lx);

            let rx: f32 = lx + qw * tx + (qy * tz - qz * ty) + bone_pos[bi * 3 + 0];
            let ry: f32 = ly + qw * ty + (qz * tx - qx * tz) + bone_pos[bi * 3 + 1];
            let rz: f32 = lz + qw * tz + (qx * ty - qy * tx) + bone_pos[bi * 3 + 2];

            ox = ox + w * rx;
            oy = oy + w * ry;
            oz = oz + w * rz;
        }
    }
    out_verts[v * 3 + 0] = ox;
    out_verts[v * 3 + 1] = oy;
    out_verts[v * 3 + 2] = oz;
}

@kernel @grid(1)
pub fn skin_lbs_bwd(
    g: grid<1>,
    rest_verts: read_store<f32, 1>,
    bone_pos: read_store<f32, 1>,
    bone_quat: read_store<f32, 1>,
    bind_pos: read_store<f32, 1>,
    joint_idx: read_store<f32, 1>,
    joint_w: read_store<f32, 1>,
    d_out: read_store<f32, 1>,
    d_rest: write_store<f32, 1>,
    d_weights: write_store<f32, 1>,
    d_bone_pos: rw_store<f32, 1>,
    d_bone_quat: rw_store<f32, 1>,
    num_verts: i32,
    num_bones: i32
) {
    let v: i32 = g.x();
    if v >= num_verts { return; }
    let px: f32 = rest_verts[v * 3 + 0];
    let py: f32 = rest_verts[v * 3 + 1];
    let pz: f32 = rest_verts[v * 3 + 2];
    let gox: f32 = d_out[v * 3 + 0];
    let goy: f32 = d_out[v * 3 + 1];
    let goz: f32 = d_out[v * 3 + 2];

    var gpx: f32 = 0.0;
    var gpy: f32 = 0.0;
    var gpz: f32 = 0.0;

    for (var k: i32 = 0; k < 4; k += 1) {
        let w: f32 = joint_w[v * 4 + k];
        let bi: i32 = clamp(joint_idx[v * 4 + k] as i32, 0, num_bones - 1);
        let qx0: f32 = bone_quat[bi * 4 + 0];
        let qy0: f32 = bone_quat[bi * 4 + 1];
        let qz0: f32 = bone_quat[bi * 4 + 2];
        let qw0: f32 = bone_quat[bi * 4 + 3];
        let inv_l: f32 = 1.0 / max(sqrt(qx0 * qx0 + qy0 * qy0 + qz0 * qz0 + qw0 * qw0), 1.0e-8);
        let qx: f32 = qx0 * inv_l;
        let qy: f32 = qy0 * inv_l;
        let qz: f32 = qz0 * inv_l;
        let qw: f32 = qw0 * inv_l;

        let lx: f32 = px - bind_pos[bi * 3 + 0];
        let ly: f32 = py - bind_pos[bi * 3 + 1];
        let lz: f32 = pz - bind_pos[bi * 3 + 2];

        let tx: f32 = 2.0 * (qy * lz - qz * ly);
        let ty: f32 = 2.0 * (qz * lx - qx * lz);
        let tz: f32 = 2.0 * (qx * ly - qy * lx);

        let rx: f32 = lx + qw * tx + (qy * tz - qz * ty) + bone_pos[bi * 3 + 0];
        let ry: f32 = ly + qw * ty + (qz * tx - qx * tz) + bone_pos[bi * 3 + 1];
        let rz: f32 = lz + qw * tz + (qx * ty - qy * tx) + bone_pos[bi * 3 + 2];

        d_weights[v * 4 + k] = gox * rx + goy * ry + goz * rz;

        if w != 0.0 {
            let grx: f32 = w * gox;
            let gry: f32 = w * goy;
            let grz: f32 = w * goz;

            d_bone_pos.atomic_add(bi * 3 + 0, grx);
            d_bone_pos.atomic_add(bi * 3 + 1, gry);
            d_bone_pos.atomic_add(bi * 3 + 2, grz);

            let gqw: f32 = grx * tx + gry * ty + grz * tz;
            let gtx: f32 = qw * grx + (gry * qz - grz * qy);
            let gty: f32 = qw * gry + (grz * qx - grx * qz);
            let gtz: f32 = qw * grz + (grx * qy - gry * qx);

            let gqx: f32 = (ty * grz - tz * gry) + 2.0 * (ly * gtz - lz * gty);
            let gqy: f32 = (tz * grx - tx * grz) + 2.0 * (lz * gtx - lx * gtz);
            let gqz: f32 = (tx * gry - ty * grx) + 2.0 * (lx * gty - ly * gtx);

            let qdot: f32 = gqx * qx + gqy * qy + gqz * qz + gqw * qw;
            d_bone_quat.atomic_add(bi * 4 + 0, (gqx - qdot * qx) * inv_l);
            d_bone_quat.atomic_add(bi * 4 + 1, (gqy - qdot * qy) * inv_l);
            d_bone_quat.atomic_add(bi * 4 + 2, (gqz - qdot * qz) * inv_l);
            d_bone_quat.atomic_add(bi * 4 + 3, (gqw - qdot * qw) * inv_l);

            gpx = gpx + grx + 2.0 * (gty * qz - gtz * qy);
            gpy = gpy + gry + 2.0 * (gtz * qx - gtx * qz);
            gpz = gpz + grz + 2.0 * (gtx * qy - gty * qx);
        }
    }
    d_rest[v * 3 + 0] = gpx;
    d_rest[v * 3 + 1] = gpy;
    d_rest[v * 3 + 2] = gpz;
}

)BK";

static const char* kSkinDqsSrc = R"BK(
@kernel @grid(1)
pub fn skin_dqs_fwd(
    g: grid<1>,
    rest_verts: read_store<f32, 1>,
    bone_pos: read_store<f32, 1>,
    bone_quat: read_store<f32, 1>,
    bind_pos: read_store<f32, 1>,
    joint_idx: read_store<f32, 1>,
    joint_w: read_store<f32, 1>,
    out_verts: write_store<f32, 1>,
    num_verts: i32,
    num_bones: i32
) {
    let v: i32 = g.x();
    if v >= num_verts { return; }
    let px: f32 = rest_verts[v * 3 + 0];
    let py: f32 = rest_verts[v * 3 + 1];
    let pz: f32 = rest_verts[v * 3 + 2];

    // Reference quaternion from first active joint for antipodal sign alignment
    var refx: f32 = 0.0; var refy: f32 = 0.0; var refz: f32 = 0.0; var refw: f32 = 1.0;
    var has_ref: i32 = 0;
    for (var k: i32 = 0; k < 4; k += 1) {
        if has_ref == 0 && joint_w[v * 4 + k] != 0.0 {
            let bi: i32 = clamp(joint_idx[v * 4 + k] as i32, 0, num_bones - 1);
            refx = bone_quat[bi * 4 + 0];
            refy = bone_quat[bi * 4 + 1];
            refz = bone_quat[bi * 4 + 2];
            refw = bone_quat[bi * 4 + 3];
            has_ref = 1;
        }
    }

    var qrx: f32 = 0.0; var qry: f32 = 0.0; var qrz: f32 = 0.0; var qrw: f32 = 0.0;
    var qdx: f32 = 0.0; var qdy: f32 = 0.0; var qdz: f32 = 0.0; var qdw: f32 = 0.0;

    for (var k: i32 = 0; k < 4; k += 1) {
        let w_raw: f32 = joint_w[v * 4 + k];
        if w_raw != 0.0 {
            let bi: i32 = clamp(joint_idx[v * 4 + k] as i32, 0, num_bones - 1);
            let qx0: f32 = bone_quat[bi * 4 + 0];
            let qy0: f32 = bone_quat[bi * 4 + 1];
            let qz0: f32 = bone_quat[bi * 4 + 2];
            let qw0: f32 = bone_quat[bi * 4 + 3];
            let inv_l: f32 = 1.0 / max(sqrt(qx0 * qx0 + qy0 * qy0 + qz0 * qz0 + qw0 * qw0), 1.0e-8);
            let qx: f32 = qx0 * inv_l;
            let qy: f32 = qy0 * inv_l;
            let qz: f32 = qz0 * inv_l;
            let qw: f32 = qw0 * inv_l;

            var sgn: f32 = 1.0;
            if qx * refx + qy * refy + qz * refz + qw * refw < 0.0 { sgn = -1.0; }
            let w: f32 = w_raw * sgn;

            // Effective translation t_eff = bone_pos - R(q) * bind_pos
            let bx: f32 = bind_pos[bi * 3 + 0];
            let by: f32 = bind_pos[bi * 3 + 1];
            let bz: f32 = bind_pos[bi * 3 + 2];
            let btx: f32 = 2.0 * (qy * bz - qz * by);
            let bty: f32 = 2.0 * (qz * bx - qx * bz);
            let btz: f32 = 2.0 * (qx * by - qy * bx);
            let tx: f32 = bone_pos[bi * 3 + 0] - (bx + qw * btx + (qy * btz - qz * bty));
            let ty: f32 = bone_pos[bi * 3 + 1] - (by + qw * bty + (qz * btx - qx * btz));
            let tz: f32 = bone_pos[bi * 3 + 2] - (bz + qw * btz + (qx * bty - qy * btx));

            // Dual part d = 0.5 * (t, 0) * q
            let dx: f32 = 0.5 * (tx * qw + ty * qz - tz * qy);
            let dy: f32 = 0.5 * (-tx * qz + ty * qw + tz * qx);
            let dz: f32 = 0.5 * (tx * qy - ty * qx + tz * qw);
            let dw: f32 = 0.5 * (-tx * qx - ty * qy - tz * qz);

            qrx = qrx + w * qx; qry = qry + w * qy; qrz = qrz + w * qz; qrw = qrw + w * qw;
            qdx = qdx + w * dx; qdy = qdy + w * dy; qdz = qdz + w * dz; qdw = qdw + w * dw;
        }
    }

    let inv_n: f32 = 1.0 / max(sqrt(qrx * qrx + qry * qry + qrz * qrz + qrw * qrw), 1.0e-8);
    let rx: f32 = qrx * inv_n; let ry: f32 = qry * inv_n; let rz: f32 = qrz * inv_n; let rw: f32 = qrw * inv_n;
    let dx0: f32 = qdx * inv_n; let dy0: f32 = qdy * inv_n; let dz0: f32 = qdz * inv_n; let dw0: f32 = qdw * inv_n;
    let cdot: f32 = rx * dx0 + ry * dy0 + rz * dz0 + rw * dw0;
    let hx: f32 = dx0 - cdot * rx; let hy: f32 = dy0 - cdot * ry; let hz: f32 = dz0 - cdot * rz; let hw: f32 = dw0 - cdot * rw;

    // t_out = 2 * (rw * h.xyz - hw * r.xyz + r.xyz x h.xyz)
    let tox: f32 = 2.0 * (rw * hx - hw * rx + (ry * hz - rz * hy));
    let toy: f32 = 2.0 * (rw * hy - hw * ry + (rz * hx - rx * hz));
    let toz: f32 = 2.0 * (rw * hz - hw * rz + (rx * hy - ry * hx));

    // p_out = R(r) * p + t_out
    let ptx: f32 = 2.0 * (ry * pz - rz * py);
    let pty: f32 = 2.0 * (rz * px - rx * pz);
    let ptz: f32 = 2.0 * (rx * py - ry * px);
    out_verts[v * 3 + 0] = px + rw * ptx + (ry * ptz - rz * pty) + tox;
    out_verts[v * 3 + 1] = py + rw * pty + (rz * ptx - rx * ptz) + toy;
    out_verts[v * 3 + 2] = pz + rw * ptz + (rx * pty - ry * ptx) + toz;
}

@kernel @grid(1)
pub fn skin_dqs_bwd(
    g: grid<1>,
    rest_verts: read_store<f32, 1>,
    bone_pos: read_store<f32, 1>,
    bone_quat: read_store<f32, 1>,
    bind_pos: read_store<f32, 1>,
    joint_idx: read_store<f32, 1>,
    joint_w: read_store<f32, 1>,
    d_out: read_store<f32, 1>,
    d_rest: write_store<f32, 1>,
    d_weights: write_store<f32, 1>,
    d_bone_pos: rw_store<f32, 1>,
    d_bone_quat: rw_store<f32, 1>,
    num_verts: i32,
    num_bones: i32
) {
    let v: i32 = g.x();
    if v >= num_verts { return; }
    let px: f32 = rest_verts[v * 3 + 0];
    let py: f32 = rest_verts[v * 3 + 1];
    let pz: f32 = rest_verts[v * 3 + 2];
    let gox: f32 = d_out[v * 3 + 0];
    let goy: f32 = d_out[v * 3 + 1];
    let goz: f32 = d_out[v * 3 + 2];

    var refx: f32 = 0.0; var refy: f32 = 0.0; var refz: f32 = 0.0; var refw: f32 = 1.0;
    var has_ref: i32 = 0;
    for (var k: i32 = 0; k < 4; k += 1) {
        if has_ref == 0 && joint_w[v * 4 + k] != 0.0 {
            let bi: i32 = clamp(joint_idx[v * 4 + k] as i32, 0, num_bones - 1);
            refx = bone_quat[bi * 4 + 0]; refy = bone_quat[bi * 4 + 1];
            refz = bone_quat[bi * 4 + 2]; refw = bone_quat[bi * 4 + 3];
            has_ref = 1;
        }
    }

    // Recompute blended Qr, Qd
    var qrx: f32 = 0.0; var qry: f32 = 0.0; var qrz: f32 = 0.0; var qrw: f32 = 0.0;
    var qdx: f32 = 0.0; var qdy: f32 = 0.0; var qdz: f32 = 0.0; var qdw: f32 = 0.0;
    for (var k: i32 = 0; k < 4; k += 1) {
        let w_raw: f32 = joint_w[v * 4 + k];
        if w_raw != 0.0 {
            let bi: i32 = clamp(joint_idx[v * 4 + k] as i32, 0, num_bones - 1);
            let qx0: f32 = bone_quat[bi * 4 + 0]; let qy0: f32 = bone_quat[bi * 4 + 1];
            let qz0: f32 = bone_quat[bi * 4 + 2]; let qw0: f32 = bone_quat[bi * 4 + 3];
            let inv_l: f32 = 1.0 / max(sqrt(qx0 * qx0 + qy0 * qy0 + qz0 * qz0 + qw0 * qw0), 1.0e-8);
            let qx: f32 = qx0 * inv_l; let qy: f32 = qy0 * inv_l;
            let qz: f32 = qz0 * inv_l; let qw: f32 = qw0 * inv_l;
            var sgn: f32 = 1.0;
            if qx * refx + qy * refy + qz * refz + qw * refw < 0.0 { sgn = -1.0; }
            let w: f32 = w_raw * sgn;
            let bx: f32 = bind_pos[bi * 3 + 0]; let by: f32 = bind_pos[bi * 3 + 1]; let bz: f32 = bind_pos[bi * 3 + 2];
            let btx: f32 = 2.0 * (qy * bz - qz * by);
            let bty: f32 = 2.0 * (qz * bx - qx * bz);
            let btz: f32 = 2.0 * (qx * by - qy * bx);
            let tx: f32 = bone_pos[bi * 3 + 0] - (bx + qw * btx + (qy * btz - qz * bty));
            let ty: f32 = bone_pos[bi * 3 + 1] - (by + qw * bty + (qz * btx - qx * btz));
            let tz: f32 = bone_pos[bi * 3 + 2] - (bz + qw * btz + (qx * bty - qy * btx));
            let dx: f32 = 0.5 * (tx * qw + ty * qz - tz * qy);
            let dy: f32 = 0.5 * (-tx * qz + ty * qw + tz * qx);
            let dz: f32 = 0.5 * (tx * qy - ty * qx + tz * qw);
            let dw: f32 = 0.5 * (-tx * qx - ty * qy - tz * qz);
            qrx = qrx + w * qx; qry = qry + w * qy; qrz = qrz + w * qz; qrw = qrw + w * qw;
            qdx = qdx + w * dx; qdy = qdy + w * dy; qdz = qdz + w * dz; qdw = qdw + w * dw;
        }
    }

    let inv_n: f32 = 1.0 / max(sqrt(qrx * qrx + qry * qry + qrz * qrz + qrw * qrw), 1.0e-8);
    let rx: f32 = qrx * inv_n; let ry: f32 = qry * inv_n; let rz: f32 = qrz * inv_n; let rw: f32 = qrw * inv_n;
    let dx0: f32 = qdx * inv_n; let dy0: f32 = qdy * inv_n; let dz0: f32 = qdz * inv_n; let dw0: f32 = qdw * inv_n;
    let cdot: f32 = rx * dx0 + ry * dy0 + rz * dz0 + rw * dw0;
    let hx: f32 = dx0 - cdot * rx; let hy: f32 = dy0 - cdot * ry; let hz: f32 = dz0 - cdot * rz; let hw: f32 = dw0 - cdot * rw;

    // 1. Pullback through p_out = R(r) * p + t_out
    let ptx: f32 = 2.0 * (ry * pz - rz * py);
    let pty: f32 = 2.0 * (rz * px - rx * pz);
    let ptz: f32 = 2.0 * (rx * py - ry * px);
    let gptx: f32 = rw * gox + (goy * rz - goz * ry);
    let gpty: f32 = rw * goy + (goz * rx - gox * rz);
    let gptz: f32 = rw * goz + (gox * ry - goy * rx);

    d_rest[v * 3 + 0] = gox + 2.0 * (gpty * rz - gptz * ry);
    d_rest[v * 3 + 1] = goy + 2.0 * (gptz * rx - gptx * rz);
    d_rest[v * 3 + 2] = goz + 2.0 * (gptx * ry - gpty * rx);

    var grw: f32 = gox * ptx + goy * pty + goz * ptz;
    var grx: f32 = (pty * goz - ptz * goy) + 2.0 * (py * gptz - pz * gpty);
    var gry: f32 = (ptz * gox - ptx * goz) + 2.0 * (pz * gptx - px * gptz);
    var grz: f32 = (ptx * goy - pty * gox) + 2.0 * (px * gpty - py * gptx);

    // 2. Pullback through t_out = 2 * (rw * h.xyz - hw * r.xyz + r.xyz x h.xyz)
    let g2x: f32 = 2.0 * gox; let g2y: f32 = 2.0 * goy; let g2z: f32 = 2.0 * goz;
    grw = grw + g2x * hx + g2y * hy + g2z * hz;
    let ghw: f32 = -(g2x * rx + g2y * ry + g2z * rz);
    grx = grx - hw * g2x + (hy * g2z - hz * g2y);
    gry = gry - hw * g2y + (hz * g2x - hx * g2z);
    grz = grz - hw * g2z + (hx * g2y - hy * g2x);
    let ghx: f32 = rw * g2x + (g2y * rz - g2z * ry);
    let ghy: f32 = rw * g2y + (g2z * rx - g2x * rz);
    let ghz: f32 = rw * g2z + (g2x * ry - g2y * rx);

    // 3. Pullback through h = d0 - cdot * r, cdot = r . d0
    let gcdot: f32 = -(ghx * rx + ghy * ry + ghz * rz + ghw * rw);
    grx = grx - cdot * ghx + gcdot * dx0;
    gry = gry - cdot * ghy + gcdot * dy0;
    grz = grz - cdot * ghz + gcdot * dz0;
    grw = grw - cdot * ghw + gcdot * dw0;
    let gd0x: f32 = ghx + gcdot * rx;
    let gd0y: f32 = ghy + gcdot * ry;
    let gd0z: f32 = ghz + gcdot * rz;
    let gd0w: f32 = ghw + gcdot * rw;

    // 4. Pullback through r = Qr * inv_n, d0 = Qd * inv_n
    let ginv_n: f32 = (grx * qrx + gry * qry + grz * qrz + grw * qrw) +
                      (gd0x * qdx + gd0y * qdy + gd0z * qdz + gd0w * qdw);
    // d(inv_n)/d(Qr) = -inv_n^2 * r
    let s_r: f32 = -ginv_n * inv_n * inv_n;
    let gqrx: f32 = grx * inv_n + s_r * rx;
    let gqry: f32 = gry * inv_n + s_r * ry;
    let gqrz: f32 = grz * inv_n + s_r * rz;
    let gqrw: f32 = grw * inv_n + s_r * rw;
    let gqdx: f32 = gd0x * inv_n;
    let gqdy: f32 = gd0y * inv_n;
    let gqdz: f32 = gd0z * inv_n;
    let gqdw: f32 = gd0w * inv_n;

    // 5. Pullback into each joint's weight, bone_pos, and bone_quat
    for (var k: i32 = 0; k < 4; k += 1) {
        let w_raw: f32 = joint_w[v * 4 + k];
        let bi: i32 = clamp(joint_idx[v * 4 + k] as i32, 0, num_bones - 1);
        let qx0: f32 = bone_quat[bi * 4 + 0]; let qy0: f32 = bone_quat[bi * 4 + 1];
        let qz0: f32 = bone_quat[bi * 4 + 2]; let qw0: f32 = bone_quat[bi * 4 + 3];
        let inv_l: f32 = 1.0 / max(sqrt(qx0 * qx0 + qy0 * qy0 + qz0 * qz0 + qw0 * qw0), 1.0e-8);
        let qx: f32 = qx0 * inv_l; let qy: f32 = qy0 * inv_l;
        let qz: f32 = qz0 * inv_l; let qw: f32 = qw0 * inv_l;

        var sgn: f32 = 1.0;
        if qx * refx + qy * refy + qz * refz + qw * refw < 0.0 { sgn = -1.0; }
        let w: f32 = w_raw * sgn;

        let bx: f32 = bind_pos[bi * 3 + 0]; let by: f32 = bind_pos[bi * 3 + 1]; let bz: f32 = bind_pos[bi * 3 + 2];
        let btx: f32 = 2.0 * (qy * bz - qz * by);
        let bty: f32 = 2.0 * (qz * bx - qx * bz);
        let btz: f32 = 2.0 * (qx * by - qy * bx);
        let tx: f32 = bone_pos[bi * 3 + 0] - (bx + qw * btx + (qy * btz - qz * bty));
        let ty: f32 = bone_pos[bi * 3 + 1] - (by + qw * bty + (qz * btx - qx * btz));
        let tz: f32 = bone_pos[bi * 3 + 2] - (bz + qw * btz + (qx * bty - qy * btx));

        let dx: f32 = 0.5 * (tx * qw + ty * qz - tz * qy);
        let dy: f32 = 0.5 * (-tx * qz + ty * qw + tz * qx);
        let dz: f32 = 0.5 * (tx * qy - ty * qx + tz * qw);
        let dw: f32 = 0.5 * (-tx * qx - ty * qy - tz * qz);

        d_weights[v * 4 + k] = sgn * ((gqrx * qx + gqry * qy + gqrz * qz + gqrw * qw) +
                                      (gqdx * dx + gqdy * dy + gqdz * dz + gqdw * dw));

        if w_raw != 0.0 {
            let gdx: f32 = 0.5 * w * gqdx;
            let gdy: f32 = 0.5 * w * gqdy;
            let gdz: f32 = 0.5 * w * gqdz;
            let gdw: f32 = 0.5 * w * gqdw;

            // Pullback through d = 0.5 * (t, 0) * q
            let gtx: f32 = gdx * qw - gdy * qz + gdz * qy - gdw * qx;
            let gty: f32 = gdx * qz + gdy * qw - gdz * qx - gdw * qy;
            let gtz: f32 = -gdx * qy + gdy * qx + gdz * qw - gdw * qz;

            d_bone_pos.atomic_add(bi * 3 + 0, gtx);
            d_bone_pos.atomic_add(bi * 3 + 1, gty);
            d_bone_pos.atomic_add(bi * 3 + 2, gtz);

            var gqx: f32 = w * gqrx + gdy * tz - gdz * ty - gdw * tx;
            var gqy: f32 = w * gqry + gdz * tx - gdx * tz - gdw * ty;
            var gqz: f32 = w * gqrz + gdx * ty - gdy * tx - gdw * tz;
            var gqw: f32 = w * gqrw + gdx * tx + gdy * ty + gdz * tz;

            // Pullback through t = bone_pos - R(q) * bind_pos => g(R(q)*bind_pos) = -gt
            let grbx: f32 = -gtx; let grby: f32 = -gty; let grbz: f32 = -gtz;
            gqw = gqw + grbx * btx + grby * bty + grbz * btz;
            let gbtx: f32 = qw * grbx + (grby * qz - grbz * qy);
            let gbty: f32 = qw * grby + (grbz * qx - grbx * qz);
            let gbtz: f32 = qw * grbz + (grbx * qy - grby * qx);
            gqx = gqx + (bty * grbz - btz * grby) + 2.0 * (by * gbtz - bz * gbty);
            gqy = gqy + (btz * grbx - btx * grbz) + 2.0 * (bz * gbtx - bx * gbtz);
            gqz = gqz + (btx * grby - bty * grbx) + 2.0 * (bx * gbty - by * gbtx);

            let qdot: f32 = gqx * qx + gqy * qy + gqz * qz + gqw * qw;
            d_bone_quat.atomic_add(bi * 4 + 0, (gqx - qdot * qx) * inv_l);
            d_bone_quat.atomic_add(bi * 4 + 1, (gqy - qdot * qy) * inv_l);
            d_bone_quat.atomic_add(bi * 4 + 2, (gqz - qdot * qz) * inv_l);
            d_bone_quat.atomic_add(bi * 4 + 3, (gqw - qdot * qw) * inv_l);
        }
    }
}
)BK";

struct SkinKernelCache {
    std::mutex mu;
    bool built = false;
    std::shared_ptr<brokernel::CompileResult> mod;
    const brokernel::CompiledKernel* lbsFwd = nullptr;
    const brokernel::CompiledKernel* lbsBwd = nullptr;
    const brokernel::CompiledKernel* dqsFwd = nullptr;
    const brokernel::CompiledKernel* dqsBwd = nullptr;

    bool ensure(std::string& err) {
        std::lock_guard<std::mutex> lk(mu);
        if (built) return true;
        brokernel::Compiler compiler;
        brokernel::CompileOptions copts;
        copts.compile_cpu = true;
        copts.compile_all_functions = true;
        const std::string fullSrc = std::string(kSkinLbsSrc) + kSkinDqsSrc;
        auto m = std::make_shared<brokernel::CompileResult>(
            compiler.compile_source(fullSrc, "diff_tape_skin.bk", copts));
        if (!m->ok) {
            err = "skinMesh .bk compile failed: " + m->diagnostics.format_all();
            return false;
        }
        lbsFwd = m->find_kernel("skin_lbs_fwd");
        lbsBwd = m->find_kernel("skin_lbs_bwd");
        dqsFwd = m->find_kernel("skin_dqs_fwd");
        dqsBwd = m->find_kernel("skin_dqs_bwd");
        if (!lbsFwd || !lbsBwd || !dqsFwd || !dqsBwd) {
            err = "skinMesh: missing compiled kernel entry point";
            return false;
        }
        mod = std::move(m);
        built = true;
        return true;
    }
};

SkinKernelCache& skinCache() {
    static SkinKernelCache* c = new SkinKernelCache();
    return *c;
}

inline KernelDispatchItem tItem(brotensor::Tensor* t) {
    return KernelDispatchItem{t, brokernel::KernelArg{0}};
}

inline KernelDispatchItem iItem(int32_t v) {
    return KernelDispatchItem{nullptr, brokernel::KernelArg{v}};
}

// tape.skinMesh(restVerts, bonePos, boneQuat, jointIndices, jointWeights, opts?) -> GpuTensor (V, 3)
Value js_tapeSkinMesh(Value self, std::span<const Value> args) {
    auto* st = tapeOf(self, "DiffTape.skinMesh");
    if (!st) return ev::undefined();
    if (args.size() < 5) {
        return ev::throwTypeError(
            "DiffTape.skinMesh: expects (restVerts, bonePos, boneQuat, jointIndices, jointWeights, opts?)");
    }

    brotensor::Tensor* restT = requireTapeTensor(args[0], "DiffTape.skinMesh");
    brotensor::Tensor* bPosT = requireTapeTensor(args[1], "DiffTape.skinMesh");
    brotensor::Tensor* bQuatT = requireTapeTensor(args[2], "DiffTape.skinMesh");
    brotensor::Tensor* jIdxT = requireTapeTensor(args[3], "DiffTape.skinMesh");
    brotensor::Tensor* jWT = requireTapeTensor(args[4], "DiffTape.skinMesh");
    if (!restT || !bPosT || !bQuatT || !jIdxT || !jWT) return ev::undefined();

    const int V = restT->rows;
    const int B = bPosT->rows;
    if (restT->cols != 3 || bPosT->cols != 3 || bQuatT->rows != B || bQuatT->cols != 4 ||
        jIdxT->rows != V || jIdxT->cols != 4 || jWT->rows != V || jWT->cols != 4 || V <= 0 || B <= 0) {
        return ev::throwRangeError(
            "DiffTape.skinMesh: expects restVerts(V,3), bonePos(B,3), boneQuat(B,4), jointIndices(V,4), jointWeights(V,4)");
    }

    bool useDqs = false;
    brotensor::Tensor* bindPosOpt = nullptr;
    if (args.size() >= 6 && ev::isObject(args[5])) {
        const ev::Options oP(args[5], "DiffTape.skinMesh", {"mode", "bindPositions"});
        Value mV = oP.get("mode");
        if (ev::isString(mV) && ev::toUtf8(mV) == "dqs") useDqs = true;
        Value bpV = oP.get("bindPositions");
        if (ev::isObject(bpV)) {
            bindPosOpt = brotensor::api::getTensorFromHandle(bpV);
            if (bindPosOpt && (bindPosOpt->rows != B || bindPosOpt->cols != 3)) {
                return ev::throwRangeError("DiffTape.skinMesh: bindPositions must be (B, 3)");
            }
        }
    }

    std::string kerr;
    if (!skinCache().ensure(kerr)) return ev::throwError(kerr);

    const brotensor::Device dev = restT->device;
    std::vector<float> zeroBind(static_cast<size_t>(B * 3), 0.0f);
    brotensor::Tensor bindBuf = bindPosOpt
        ? (bindPosOpt->device == dev ? *bindPosOpt : bindPosOpt->to(dev))
        : brotensor::Tensor::from_host_on(dev, zeroBind.data(), B, 3);

    brotensor::Tensor* outPtr = nullptr;
    Value outJs = st->allocArenaOutput(dev, V, 3, brotensor::Dtype::FP32, outPtr);
    if (!outPtr) return ev::undefined();

    const auto* fwdKern = useDqs ? skinCache().dqsFwd : skinCache().lbsFwd;
    const std::array<KernelDispatchItem, 9> fwdItems = {
        tItem(restT), tItem(bPosT), tItem(bQuatT), tItem(&bindBuf),
        tItem(jIdxT), tItem(jWT), tItem(outPtr), iItem(V), iItem(B),
    };
    if (!dispatchCompiledKernelOnTensors(*fwdKern, brokernel::GridShape(static_cast<uint32_t>(V)),
                                         fwdItems, false, &kerr)) {
        return ev::throwError("DiffTape.skinMesh forward failed: " + kerr);
    }

    const int restSlot = st->ensureSlot(args[0], restT, false);
    const int bPosSlot = st->ensureSlot(args[1], bPosT, false);
    const int bQuatSlot = st->ensureSlot(args[2], bQuatT, false);
    const int jWSlot = st->ensureSlot(args[4], jWT, false);
    const bool anyReq = st->slots[restSlot].requiresGrad || st->slots[bPosSlot].requiresGrad ||
                        st->slots[bQuatSlot].requiresGrad || st->slots[jWSlot].requiresGrad;
    const int outSlot = st->ensureSlot(outJs, outPtr, anyReq);

    if (anyReq && st->recording) {
        struct SavedSkin {
            brotensor::Device dev;
            bool useDqs;
            int V, B;
            int restSlot, bPosSlot, bQuatSlot, jWSlot, outSlot;
            brotensor::Tensor restT, bPosT, bQuatT, bindT, jIdxT, jWT;
        };
        auto sv = std::make_shared<SavedSkin>(SavedSkin{
            dev, useDqs, V, B, restSlot, bPosSlot, bQuatSlot, jWSlot, outSlot,
            *restT, *bPosT, *bQuatT, bindBuf, *jIdxT, *jWT,
        });

        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = outSlot;
        op.customBackward = [sv](DiffTapeState& tapeSt, const TapeOp&, std::string* bwdErr) -> bool {
            if (!tapeSt.slots[sv->outSlot].hasGrad) return true;
            brotensor::Tensor dOut = tapeSt.slots[sv->outSlot].grad;
            if (dOut.device != sv->dev) dOut = dOut.to(sv->dev);

            brotensor::Tensor dRest = brotensor::Tensor::zeros_on(sv->dev, sv->V, 3, brotensor::Dtype::FP32);
            brotensor::Tensor dW = brotensor::Tensor::zeros_on(sv->dev, sv->V, 4, brotensor::Dtype::FP32);
            brotensor::Tensor dBPos = brotensor::Tensor::zeros_on(sv->dev, sv->B, 3, brotensor::Dtype::FP32);
            brotensor::Tensor dBQuat = brotensor::Tensor::zeros_on(sv->dev, sv->B, 4, brotensor::Dtype::FP32);

            const auto* bwdKern = sv->useDqs ? skinCache().dqsBwd : skinCache().lbsBwd;
            const std::array<KernelDispatchItem, 13> bwdItems = {
                tItem(&sv->restT), tItem(&sv->bPosT), tItem(&sv->bQuatT), tItem(&sv->bindT),
                tItem(&sv->jIdxT), tItem(&sv->jWT), tItem(&dOut),
                tItem(&dRest), tItem(&dW), tItem(&dBPos), tItem(&dBQuat),
                iItem(sv->V), iItem(sv->B),
            };
            std::string err;
            if (!dispatchCompiledKernelOnTensors(*bwdKern, brokernel::GridShape(static_cast<uint32_t>(sv->V)),
                                                 bwdItems, false, &err)) {
                if (bwdErr) *bwdErr = "DiffTape.skinMesh backward failed: " + err;
                return false;
            }
            if (tapeSt.slots[sv->restSlot].requiresGrad) tapeSt.accumulateGrad(sv->restSlot, dRest);
            if (tapeSt.slots[sv->jWSlot].requiresGrad) tapeSt.accumulateGrad(sv->jWSlot, dW);
            if (tapeSt.slots[sv->bPosSlot].requiresGrad) tapeSt.accumulateGrad(sv->bPosSlot, dBPos);
            if (tapeSt.slots[sv->bQuatSlot].requiresGrad) tapeSt.accumulateGrad(sv->bQuatSlot, dBQuat);
            return true;
        };
        st->ops.push_back(std::move(op));
    }
    return outJs;
}

} // namespace

void registerDiffTapeSkinMethods(ev::ObjectBuilder& b) {
    b.def("skinMesh", 5, js_tapeSkinMesh);
    registerDiffTapeFkMethods(b);
}

} // namespace bro::bronze_host::diff_tape_detail
