#pragma once
// GPU-resident `.bk` compute kernels for tiled differentiable SoftRas + Cook-Torrance
// GGX PBR + bilinear UV-texture + multi-light mesh rasterization.
//
// `mesh_project_fwd` is differentiated automatically via `brokernel::compile_vjp`
// (Brass MIR AD), producing exact GPU/CPU vertex and camera projection gradients.
// `mesh_tile_count` / `mesh_tile_fill` bin triangles into 16x16 screen tiles.
// `mesh_raster_fwd` / `mesh_raster_bwd` evaluate forward & exact analytical backward
// tiled shading with zero CPU readback.

namespace bro::bronze_host::diff_tape_detail {

constexpr const char* kMeshProjectBkSrc = R"(
@kernel @grid(1)
pub fn mesh_project_fwd(
    g: grid<1>,
    verts: read_store<f32, 1>,
    cam: read_store<f32, 1>,
    proj_out: write_store<f32, 1>,
    n_verts: i32,
    aspect: f32
) {
    let i: i32 = g.x();
    if (i >= n_verts) { return; }

    let ex: f32 = cam[0]; let ey: f32 = cam[1]; let ez: f32 = cam[2];
    let lx: f32 = cam[3]; let ly: f32 = cam[4]; let lz: f32 = cam[5];
    let ux: f32 = cam[6]; let uy: f32 = cam[7]; let uz: f32 = cam[8];
    let fov: f32 = min(max(cam[9], 0.1), 3.0);

    let rfx: f32 = lx - ex; let rfy: f32 = ly - ey; let rfz: f32 = lz - ez;
    let inv_f: f32 = 1.0 / sqrt(rfx * rfx + rfy * rfy + rfz * rfz + 1.0e-12);
    let fx: f32 = rfx * inv_f; let fy: f32 = rfy * inv_f; let fz: f32 = rfz * inv_f;

    // right = normalize(cross(fwd, worldUp))
    let rrx: f32 = fy * uz - fz * uy;
    let rry: f32 = fz * ux - fx * uz;
    let rrz: f32 = fx * uy - fy * ux;
    let inv_r: f32 = 1.0 / sqrt(rrx * rrx + rry * rry + rrz * rrz + 1.0e-12);
    let rx: f32 = rrx * inv_r; let ry: f32 = rry * inv_r; let rz: f32 = rrz * inv_r;

    // up = normalize(cross(right, fwd))
    let rux: f32 = ry * fz - rz * fy;
    let ruy: f32 = rz * fx - rx * fz;
    let ruz: f32 = rx * fy - ry * fx;
    let inv_u: f32 = 1.0 / sqrt(rux * rux + ruy * ruy + ruz * ruz + 1.0e-12);
    let cux: f32 = rux * inv_u; let cuy: f32 = ruy * inv_u; let cuz: f32 = ruz * inv_u;

    let flen: f32 = 1.0 / tan(0.5 * fov);

    let vb: i32 = i * 3;
    let dx: f32 = verts[vb + 0] - ex;
    let dy: f32 = verts[vb + 1] - ey;
    let dz: f32 = verts[vb + 2] - ez;

    let cx: f32 = dx * rx + dy * ry + dz * rz;
    let cy: f32 = dx * cux + dy * cuy + dz * cuz;
    let cz: f32 = max(dx * fx + dy * fy + dz * fz, 1.0e-3);

    let pb: i32 = i * 4;
    proj_out[pb + 0] = (cx * flen / aspect) / cz;
    proj_out[pb + 1] = (cy * flen) / cz;
    proj_out[pb + 2] = cz;
    proj_out[pb + 3] = 1.0;
}
)";

// (In pieces, `)" R"(`: MSVC takes no string literal over 16 KB. Keep each under ~15 KB.)
constexpr const char* kMeshRasterBkSrc = R"(
@kernel @grid(1)
pub fn mesh_tile_count(
    g: grid<1>,
    proj: read_store<f32, 1>,
    indices: read_store<i32, 1>,
    tile_counts: rw_store<i32, 1>,
    n_tris: i32,
    width: i32,
    height: i32,
    tile: i32,
    halo_ndc: f32
) {
    let f: i32 = g.x();
    if (f >= n_tris) { return; }
    let i0: i32 = indices[f * 3 + 0];
    let i1: i32 = indices[f * 3 + 1];
    let i2: i32 = indices[f * 3 + 2];

    let x0: f32 = proj[i0 * 4 + 0]; let y0: f32 = proj[i0 * 4 + 1];
    let x1: f32 = proj[i1 * 4 + 0]; let y1: f32 = proj[i1 * 4 + 1];
    let x2: f32 = proj[i2 * 4 + 0]; let y2: f32 = proj[i2 * 4 + 1];

    let min_x: f32 = min(x0, min(x1, x2)) - halo_ndc;
    let max_x: f32 = max(x0, max(x1, x2)) + halo_ndc;
    let min_y: f32 = min(y0, min(y1, y2)) - halo_ndc;
    let max_y: f32 = max(y0, max(y1, y2)) + halo_ndc;

    let wf: f32 = width as f32;
    let hf: f32 = height as f32;
    let px0: i32 = max(0, ((min_x * 0.5 + 0.5) * wf - 1.0) as i32);
    let px1: i32 = min(width - 1, ((max_x * 0.5 + 0.5) * wf + 1.0) as i32);
    // NDC y = +1 is py = 0, NDC y = -1 is py = height
    let py0: i32 = max(0, ((0.5 - max_y * 0.5) * hf - 1.0) as i32);
    let py1: i32 = min(height - 1, ((0.5 - min_y * 0.5) * hf + 1.0) as i32);
    if (px0 > px1 || py0 > py1) { return; }

    let tiles_x: i32 = (width + tile - 1) / tile;
    let tx0: i32 = px0 / tile; let tx1: i32 = px1 / tile;
    let ty0: i32 = py0 / tile; let ty1: i32 = py1 / tile;
    for (var ty: i32 = ty0; ty <= ty1; ty += 1) {
        for (var tx: i32 = tx0; tx <= tx1; tx += 1) {
            tile_counts.atomic_add(ty * tiles_x + tx, 1);
        }
    }
}

@kernel @grid(1)
pub fn mesh_tile_fill(
    g: grid<1>,
    proj: read_store<f32, 1>,
    indices: read_store<i32, 1>,
    tile_cursors: rw_store<i32, 1>,
    tile_tris: write_store<i32, 1>,
    n_tris: i32,
    width: i32,
    height: i32,
    tile: i32,
    halo_ndc: f32
) {
    let f: i32 = g.x();
    if (f >= n_tris) { return; }
    let i0: i32 = indices[f * 3 + 0];
    let i1: i32 = indices[f * 3 + 1];
    let i2: i32 = indices[f * 3 + 2];

    let x0: f32 = proj[i0 * 4 + 0]; let y0: f32 = proj[i0 * 4 + 1];
    let x1: f32 = proj[i1 * 4 + 0]; let y1: f32 = proj[i1 * 4 + 1];
    let x2: f32 = proj[i2 * 4 + 0]; let y2: f32 = proj[i2 * 4 + 1];

    let min_x: f32 = min(x0, min(x1, x2)) - halo_ndc;
    let max_x: f32 = max(x0, max(x1, x2)) + halo_ndc;
    let min_y: f32 = min(y0, min(y1, y2)) - halo_ndc;
    let max_y: f32 = max(y0, max(y1, y2)) + halo_ndc;

    let wf: f32 = width as f32;
    let hf: f32 = height as f32;
    let px0: i32 = max(0, ((min_x * 0.5 + 0.5) * wf - 1.0) as i32);
    let px1: i32 = min(width - 1, ((max_x * 0.5 + 0.5) * wf + 1.0) as i32);
    let py0: i32 = max(0, ((0.5 - max_y * 0.5) * hf - 1.0) as i32);
    let py1: i32 = min(height - 1, ((0.5 - min_y * 0.5) * hf + 1.0) as i32);
    if (px0 > px1 || py0 > py1) { return; }

    let tiles_x: i32 = (width + tile - 1) / tile;
    let tx0: i32 = px0 / tile; let tx1: i32 = px1 / tile;
    let ty0: i32 = py0 / tile; let ty1: i32 = py1 / tile;
    for (var ty: i32 = ty0; ty <= ty1; ty += 1) {
        for (var tx: i32 = tx0; tx <= tx1; tx += 1) {
            let slot: i32 = tile_cursors.atomic_add(ty * tiles_x + tx, 1);
            tile_tris[slot] = f;
        }
    }
}

@kernel @grid(1)
pub fn mesh_raster_fwd(
    g: grid<1>,
    verts: read_store<f32, 1>,
    proj: read_store<f32, 1>,
    indices: read_store<i32, 1>,
    pbr: read_store<f32, 1>,
    lights: read_store<f32, 1>,
    cam: read_store<f32, 1>,
    uvs: read_store<f32, 1>,
    tex: read_store<f32, 1>,
    tile_starts: read_store<i32, 1>,
    tile_tris: read_store<i32, 1>,
    out_img: write_store<f32, 1>,
    out_aux: write_store<f32, 1>,
    width: i32,
    height: i32,
    tile: i32,
    n_lights: i32,
    tex_w: i32,
    tex_h: i32,
    sigma: f32,
    gamma: f32,
    z_ref: f32,
    bg_r: f32,
    bg_g: f32,
    bg_b: f32
) {
    let pix: i32 = g.x();
    let total: i32 = width * height;
    if (pix >= total) { return; }

    let x_i: i32 = pix % width;
    let y_i: i32 = pix / width;
    let px: f32 = ((x_i as f32) + 0.5) / (width as f32) * 2.0 - 1.0;
    let py: f32 = 1.0 - ((y_i as f32) + 0.5) / (height as f32) * 2.0;

    let tiles_x: i32 = (width + tile - 1) / tile;
    let t_at: i32 = (y_i / tile) * tiles_x + (x_i / tile);
    let t0: i32 = tile_starts[t_at];
    let t1: i32 = tile_starts[t_at + 1];

    let cam_ex: f32 = cam[0]; let cam_ey: f32 = cam[1]; let cam_ez: f32 = cam[2];

    let w_bg: f32 = 1.0e-4;
    var w_sum: f32 = w_bg;
    var acc_r: f32 = w_bg * bg_r;
    var acc_g: f32 = w_bg * bg_g;
    var acc_b: f32 = w_bg * bg_b;
    var prod_1mD: f32 = 1.0;

    let inv_pi: f32 = 0.31830988618;

    for (var k: i32 = t0; k < t1; k += 1) {
        let f: i32 = tile_tris[k];
        let i0: i32 = indices[f * 3 + 0];
        let i1: i32 = indices[f * 3 + 1];
        let i2: i32 = indices[f * 3 + 2];

        let sx0: f32 = proj[i0 * 4 + 0]; let sy0: f32 = proj[i0 * 4 + 1]; let z0: f32 = proj[i0 * 4 + 2];
        let sx1: f32 = proj[i1 * 4 + 0]; let sy1: f32 = proj[i1 * 4 + 1]; let z1: f32 = proj[i1 * 4 + 2];
        let sx2: f32 = proj[i2 * 4 + 0]; let sy2: f32 = proj[i2 * 4 + 1]; let z2: f32 = proj[i2 * 4 + 2];

        // Segment distances to 3 edges
        let ab0x: f32 = sx1 - sx0; let ab0y: f32 = sy1 - sy0;
        let t_e0: f32 = min(max(((px - sx0) * ab0x + (py - sy0) * ab0y) / (ab0x * ab0x + ab0y * ab0y + 1.0e-12), 0.0), 1.0);
        let dx0: f32 = px - (sx0 + t_e0 * ab0x); let dy0: f32 = py - (sy0 + t_e0 * ab0y);
        let d0: f32 = dx0 * dx0 + dy0 * dy0;

        let ab1x: f32 = sx2 - sx1; let ab1y: f32 = sy2 - sy1;
        let t_e1: f32 = min(max(((px - sx1) * ab1x + (py - sy1) * ab1y) / (ab1x * ab1x + ab1y * ab1y + 1.0e-12), 0.0), 1.0);
        let dx1: f32 = px - (sx1 + t_e1 * ab1x); let dy1: f32 = py - (sy1 + t_e1 * ab1y);
        let d1: f32 = dx1 * dx1 + dy1 * dy1;

        let ab2x: f32 = sx0 - sx2; let ab2y: f32 = sy0 - sy2;
        let t_e2: f32 = min(max(((px - sx2) * ab2x + (py - sy2) * ab2y) / (ab2x * ab2x + ab2y * ab2y + 1.0e-12), 0.0), 1.0);
        let dx2: f32 = px - (sx2 + t_e2 * ab2x); let dy2: f32 = py - (sy2 + t_e2 * ab2y);
        let d2: f32 = dx2 * dx2 + dy2 * dy2;

        let min_d2: f32 = min(d0, min(d1, d2));

        let area: f32 = (sx1 - sx0) * (sy2 - sy0) - (sx2 - sx0) * (sy1 - sy0);
        var safe_area: f32 = area;
        if (abs(area) < 1.0e-8) {
            if (area >= 0.0) { safe_area = 1.0e-8; } else { safe_area = -1.0e-8; }
        }
        let inv_a: f32 = 1.0 / safe_area;
        let e0: f32 = (sx1 - px) * (sy2 - py) - (sx2 - px) * (sy1 - py);
        let e1: f32 = (sx2 - px) * (sy0 - py) - (sx0 - px) * (sy2 - py);
        let e2: f32 = (sx0 - px) * (sy1 - py) - (sx1 - px) * (sy0 - py);
        let b0r: f32 = e0 * inv_a; let b1r: f32 = e1 * inv_a; let b2r: f32 = e2 * inv_a;

        var sgn: f32 = -1.0;
        if (b0r >= 0.0 && b1r >= 0.0 && b2r >= 0.0) { sgn = 1.0; }
        let arg: f32 = min(max(sgn * min_d2 / sigma, -30.0), 30.0);
        let D: f32 = 1.0 / (1.0 + exp(-arg));
        if (D < 1.0e-5) { continue; }

        let cb0: f32 = min(max(b0r, 0.0), 1.0);
        let cb1: f32 = min(max(b1r, 0.0), 1.0);
        let cb2: f32 = min(max(b2r, 0.0), 1.0);
        let bsum: f32 = cb0 + cb1 + cb2 + 1.0e-12;
        let b0: f32 = cb0 / bsum; let b1: f32 = cb1 / bsum; let b2: f32 = cb2 / bsum;

        let depth: f32 = b0 * z0 + b1 * z1 + b2 * z2;

        // World positions & face normal
        let p0x: f32 = verts[i0 * 3 + 0]; let p0y: f32 = verts[i0 * 3 + 1]; let p0z: f32 = verts[i0 * 3 + 2];
        let p1x: f32 = verts[i1 * 3 + 0]; let p1y: f32 = verts[i1 * 3 + 1]; let p1z: f32 = verts[i1 * 3 + 2];
        let p2x: f32 = verts[i2 * 3 + 0]; let p2y: f32 = verts[i2 * 3 + 1]; let p2z: f32 = verts[i2 * 3 + 2];

        let u1x: f32 = p1x - p0x; let u1y: f32 = p1y - p0y; let u1z: f32 = p1z - p0z;
        let u2x: f32 = p2x - p0x; let u2y: f32 = p2y - p0y; let u2z: f32 = p2z - p0z;
        let fnx: f32 = u1y * u2z - u1z * u2y;
        let fny: f32 = u1z * u2x - u1x * u2z;
        let fnz: f32 = u1x * u2y - u1y * u2x;
        let inv_n: f32 = 1.0 / sqrt(fnx * fnx + fny * fny + fnz * fnz + 1.0e-12);
        let nx: f32 = fnx * inv_n; let ny: f32 = fny * inv_n; let nz: f32 = fnz * inv_n;

        let wpx: f32 = b0 * p0x + b1 * p1x + b2 * p2x;
        let wpy: f32 = b0 * p0y + b1 * p1y + b2 * p2y;
        let wpz: f32 = b0 * p0z + b1 * p1z + b2 * p2z;
        let vrx: f32 = cam_ex - wpx; let vry: f32 = cam_ey - wpy; let vrz: f32 = cam_ez - wpz;
        let inv_v: f32 = 1.0 / sqrt(vrx * vrx + vry * vry + vrz * vrz + 1.0e-12);
        let vx: f32 = vrx * inv_v; let vy: f32 = vry * inv_v; let vz: f32 = vrz * inv_v;

        // Interpolate vertex PBR attributes
        var ar: f32 = b0 * pbr[i0 * 6 + 0] + b1 * pbr[i1 * 6 + 0] + b2 * pbr[i2 * 6 + 0];
        var ag: f32 = b0 * pbr[i0 * 6 + 1] + b1 * pbr[i1 * 6 + 1] + b2 * pbr[i2 * 6 + 1];
        var ab: f32 = b0 * pbr[i0 * 6 + 2] + b1 * pbr[i1 * 6 + 2] + b2 * pbr[i2 * 6 + 2];
        let rough: f32 = min(max(b0 * pbr[i0 * 6 + 3] + b1 * pbr[i1 * 6 + 3] + b2 * pbr[i2 * 6 + 3], 0.05), 1.0);
        let metal: f32 = min(max(b0 * pbr[i0 * 6 + 4] + b1 * pbr[i1 * 6 + 4] + b2 * pbr[i2 * 6 + 4], 0.0), 1.0);
        let emiss: f32 = b0 * pbr[i0 * 6 + 5] + b1 * pbr[i1 * 6 + 5] + b2 * pbr[i2 * 6 + 5];

        // Optional bilinear UV texture modulation
        if (tex_w > 0 && tex_h > 0) {
            let u_c: f32 = min(max(b0 * uvs[i0 * 2 + 0] + b1 * uvs[i1 * 2 + 0] + b2 * uvs[i2 * 2 + 0], 0.0), 1.0);
            let v_c: f32 = min(max(b0 * uvs[i0 * 2 + 1] + b1 * uvs[i1 * 2 + 1] + b2 * uvs[i2 * 2 + 1], 0.0), 1.0);
            let fx_t: f32 = u_c * ((tex_w - 1) as f32);
            let fy_t: f32 = v_c * ((tex_h - 1) as f32);
            let tx0_i: i32 = min(max(fx_t as i32, 0), tex_w - 1);
            let ty0_i: i32 = min(max(fy_t as i32, 0), tex_h - 1);
            let tx1_i: i32 = min(tx0_i + 1, tex_w - 1);
            let ty1_i: i32 = min(ty0_i + 1, tex_h - 1);
            let wu: f32 = fx_t - (tx0_i as f32);
            let wv: f32 = fy_t - (ty0_i as f32);
            let w00: f32 = (1.0 - wu) * (1.0 - wv);
            let w10: f32 = wu * (1.0 - wv);
            let w01: f32 = (1.0 - wu) * wv;
            let w11: f32 = wu * wv;
            let q00: i32 = (ty0_i * tex_w + tx0_i) * 3;
            let q10: i32 = (ty0_i * tex_w + tx1_i) * 3;
            let q01: i32 = (ty1_i * tex_w + tx0_i) * 3;
            let q11: i32 = (ty1_i * tex_w + tx1_i) * 3;
            let tr: f32 = w00 * tex[q00 + 0] + w10 * tex[q10 + 0] + w01 * tex[q01 + 0] + w11 * tex[q11 + 0];
            let tg: f32 = w00 * tex[q00 + 1] + w10 * tex[q10 + 1] + w01 * tex[q01 + 1] + w11 * tex[q11 + 1];
            let tb: f32 = w00 * tex[q00 + 2] + w10 * tex[q10 + 2] + w01 * tex[q01 + 2] + w11 * tex[q11 + 2];
            ar = ar * tr; ag = ag * tg; ab = ab * tb;
        }

        // Cook-Torrance GGX PBR across all lights
        let alpha_r: f32 = rough * rough;
        let a2: f32 = alpha_r * alpha_r;
        let ndv: f32 = max(nx * vx + ny * vy + nz * vz, 1.0e-4);
        let k_g: f32 = (rough + 1.0) * (rough + 1.0) * 0.125;
        let gv: f32 = ndv / (ndv * (1.0 - k_g) + k_g);
        let f0r: f32 = 0.04 * (1.0 - metal) + ar * metal;
        let f0g: f32 = 0.04 * (1.0 - metal) + ag * metal;
        let f0b: f32 = 0.04 * (1.0 - metal) + ab * metal;
        let diff_s: f32 = (1.0 - metal) * inv_pi;

        var col_r: f32 = emiss * ar;
        var col_g: f32 = emiss * ag;
        var col_b: f32 = emiss * ab;

        for (var li: i32 = 0; li < n_lights; li += 1) {
            let lb: i32 = li * 7;
            let lrx: f32 = lights[lb + 0]; let lry: f32 = lights[lb + 1]; let lrz: f32 = lights[lb + 2];
            let inv_l: f32 = 1.0 / sqrt(lrx * lrx + lry * lry + lrz * lrz + 1.0e-12);
            let lx: f32 = lrx * inv_l; let ly: f32 = lry * inv_l; let lz: f32 = lrz * inv_l;
            let lcr: f32 = lights[lb + 3]; let lcg: f32 = lights[lb + 4]; let lcb: f32 = lights[lb + 5];
            let amb: f32 = lights[lb + 6];

            let hrx: f32 = vx + lx; let hry: f32 = vy + ly; let hrz: f32 = vz + lz;
            let inv_h: f32 = 1.0 / sqrt(hrx * hrx + hry * hry + hrz * hrz + 1.0e-12);
            let hx: f32 = hrx * inv_h; let hy: f32 = hry * inv_h; let hz: f32 = hrz * inv_h;

            let ndl: f32 = max(nx * lx + ny * ly + nz * lz, 0.0);
            let ndh: f32 = max(nx * hx + ny * hy + nz * hz, 0.0);
            let vdh: f32 = min(max(vx * hx + vy * hy + vz * hz, 0.0), 1.0);

            let denom_d: f32 = ndh * ndh * (a2 - 1.0) + 1.0;
            let d_ggx: f32 = a2 * inv_pi / (denom_d * denom_d + 1.0e-8);
            let gl: f32 = ndl / (ndl * (1.0 - k_g) + k_g + 1.0e-8);
            let omv: f32 = 1.0 - vdh;
            let f_pow: f32 = omv * omv * omv * omv * omv;
            let fr: f32 = f0r + (1.0 - f0r) * f_pow;
            let fg: f32 = f0g + (1.0 - f0g) * f_pow;
            let fb: f32 = f0b + (1.0 - f0b) * f_pow;
            let spec_s: f32 = (d_ggx * gv * gl) / (4.0 * ndv * ndl + 1.0e-4);

            col_r += amb * ar + (diff_s * ar + spec_s * fr) * lcr * ndl;
            col_g += amb * ag + (diff_s * ag + spec_s * fg) * lcg * ndl;
            col_b += amb * ab + (diff_s * ab + spec_s * fb) * lcb * ndl;
        }

        let z_exp: f32 = exp(min(max((z_ref - depth) / gamma, -20.0), 20.0));
        let w: f32 = D * z_exp;
        w_sum += w;
        acc_r += w * col_r;
        acc_g += w * col_g;
        acc_b += w * col_b;
        prod_1mD = prod_1mD * (1.0 - D);
    }

    let inv_w: f32 = 1.0 / w_sum;
    let ob: i32 = pix * 4;
    out_img[ob + 0] = acc_r * inv_w;
    out_img[ob + 1] = acc_g * inv_w;
    out_img[ob + 2] = acc_b * inv_w;
    out_img[ob + 3] = 1.0 - prod_1mD;
    out_aux[pix * 2 + 0] = w_sum;
    out_aux[pix * 2 + 1] = prod_1mD;
}
)" R"(
@kernel @grid(1)
pub fn mesh_raster_bwd(
    g: grid<1>,
    verts: read_store<f32, 1>,
    proj: read_store<f32, 1>,
    indices: read_store<i32, 1>,
    pbr: read_store<f32, 1>,
    lights: read_store<f32, 1>,
    cam: read_store<f32, 1>,
    uvs: read_store<f32, 1>,
    tex: read_store<f32, 1>,
    tile_starts: read_store<i32, 1>,
    tile_tris: read_store<i32, 1>,
    out_img: read_store<f32, 1>,
    out_aux: read_store<f32, 1>,
    d_out_img: read_store<f32, 1>,
    d_proj: rw_store<f32, 1>,
    d_verts: rw_store<f32, 1>,
    d_pbr: rw_store<f32, 1>,
    d_lights: rw_store<f32, 1>,
    d_cam: rw_store<f32, 1>,
    d_uvs: rw_store<f32, 1>,
    d_tex: rw_store<f32, 1>,
    width: i32,
    height: i32,
    tile: i32,
    n_lights: i32,
    tex_w: i32,
    tex_h: i32,
    sigma: f32,
    gamma: f32,
    z_ref: f32
) {
    let pix: i32 = g.x();
    let total: i32 = width * height;
    if (pix >= total) { return; }

    let ob: i32 = pix * 4;
    let d_or: f32 = d_out_img[ob + 0];
    let d_og: f32 = d_out_img[ob + 1];
    let d_ob: f32 = d_out_img[ob + 2];
    let d_oa: f32 = d_out_img[ob + 3];
    if (d_or == 0.0 && d_og == 0.0 && d_ob == 0.0 && d_oa == 0.0) { return; }

    let fin_r: f32 = out_img[ob + 0];
    let fin_g: f32 = out_img[ob + 1];
    let fin_b: f32 = out_img[ob + 2];
    let w_sum: f32 = out_aux[pix * 2 + 0];
    let prod_1mD: f32 = out_aux[pix * 2 + 1];
    let inv_w: f32 = 1.0 / w_sum;

    let x_i: i32 = pix % width;
    let y_i: i32 = pix / width;
    let px: f32 = ((x_i as f32) + 0.5) / (width as f32) * 2.0 - 1.0;
    let py: f32 = 1.0 - ((y_i as f32) + 0.5) / (height as f32) * 2.0;

    let tiles_x: i32 = (width + tile - 1) / tile;
    let t_at: i32 = (y_i / tile) * tiles_x + (x_i / tile);
    let t0: i32 = tile_starts[t_at];
    let t1: i32 = tile_starts[t_at + 1];

    let cam_ex: f32 = cam[0]; let cam_ey: f32 = cam[1]; let cam_ez: f32 = cam[2];
    let inv_pi: f32 = 0.31830988618;

    for (var k: i32 = t0; k < t1; k += 1) {
        let f: i32 = tile_tris[k];
        let i0: i32 = indices[f * 3 + 0];
        let i1: i32 = indices[f * 3 + 1];
        let i2: i32 = indices[f * 3 + 2];

        let sx0: f32 = proj[i0 * 4 + 0]; let sy0: f32 = proj[i0 * 4 + 1]; let z0: f32 = proj[i0 * 4 + 2];
        let sx1: f32 = proj[i1 * 4 + 0]; let sy1: f32 = proj[i1 * 4 + 1]; let z1: f32 = proj[i1 * 4 + 2];
        let sx2: f32 = proj[i2 * 4 + 0]; let sy2: f32 = proj[i2 * 4 + 1]; let z2: f32 = proj[i2 * 4 + 2];

        // Edge distances & envelope-theorem partials
        let ab0x: f32 = sx1 - sx0; let ab0y: f32 = sy1 - sy0;
        let t_e0: f32 = min(max(((px - sx0) * ab0x + (py - sy0) * ab0y) / (ab0x * ab0x + ab0y * ab0y + 1.0e-12), 0.0), 1.0);
        let dx0: f32 = px - (sx0 + t_e0 * ab0x); let dy0: f32 = py - (sy0 + t_e0 * ab0y);
        let d0: f32 = dx0 * dx0 + dy0 * dy0;

        let ab1x: f32 = sx2 - sx1; let ab1y: f32 = sy2 - sy1;
        let t_e1: f32 = min(max(((px - sx1) * ab1x + (py - sy1) * ab1y) / (ab1x * ab1x + ab1y * ab1y + 1.0e-12), 0.0), 1.0);
        let dx1: f32 = px - (sx1 + t_e1 * ab1x); let dy1: f32 = py - (sy1 + t_e1 * ab1y);
        let d1: f32 = dx1 * dx1 + dy1 * dy1;

        let ab2x: f32 = sx0 - sx2; let ab2y: f32 = sy0 - sy2;
        let t_e2: f32 = min(max(((px - sx2) * ab2x + (py - sy2) * ab2y) / (ab2x * ab2x + ab2y * ab2y + 1.0e-12), 0.0), 1.0);
        let dx2: f32 = px - (sx2 + t_e2 * ab2x); let dy2: f32 = py - (sy2 + t_e2 * ab2y);
        let d2: f32 = dx2 * dx2 + dy2 * dy2;

        var min_d2: f32 = d0;
        var win_e: i32 = 0;
        if (d1 < min_d2) { min_d2 = d1; win_e = 1; }
        if (d2 < min_d2) { min_d2 = d2; win_e = 2; }

        let area: f32 = (sx1 - sx0) * (sy2 - sy0) - (sx2 - sx0) * (sy1 - sy0);
        var safe_area: f32 = area;
        if (abs(area) < 1.0e-8) {
            if (area >= 0.0) { safe_area = 1.0e-8; } else { safe_area = -1.0e-8; }
        }
        let inv_a: f32 = 1.0 / safe_area;
        let e0: f32 = (sx1 - px) * (sy2 - py) - (sx2 - px) * (sy1 - py);
        let e1: f32 = (sx2 - px) * (sy0 - py) - (sx0 - px) * (sy2 - py);
        let e2: f32 = (sx0 - px) * (sy1 - py) - (sx1 - px) * (sy0 - py);
        let b0r: f32 = e0 * inv_a; let b1r: f32 = e1 * inv_a; let b2r: f32 = e2 * inv_a;

        var sgn: f32 = -1.0;
        if (b0r >= 0.0 && b1r >= 0.0 && b2r >= 0.0) { sgn = 1.0; }
        let arg: f32 = min(max(sgn * min_d2 / sigma, -30.0), 30.0);
        let D: f32 = 1.0 / (1.0 + exp(-arg));
        if (D < 1.0e-5) { continue; }

        let cb0: f32 = min(max(b0r, 0.0), 1.0);
        let cb1: f32 = min(max(b1r, 0.0), 1.0);
        let cb2: f32 = min(max(b2r, 0.0), 1.0);
        let bsum: f32 = cb0 + cb1 + cb2 + 1.0e-12;
        let inv_bsum: f32 = 1.0 / bsum;
        let b0: f32 = cb0 * inv_bsum; let b1: f32 = cb1 * inv_bsum; let b2: f32 = cb2 * inv_bsum;
        let depth: f32 = b0 * z0 + b1 * z1 + b2 * z2;

        // Forward shading recomputation
        let p0x: f32 = verts[i0 * 3 + 0]; let p0y: f32 = verts[i0 * 3 + 1]; let p0z: f32 = verts[i0 * 3 + 2];
        let p1x: f32 = verts[i1 * 3 + 0]; let p1y: f32 = verts[i1 * 3 + 1]; let p1z: f32 = verts[i1 * 3 + 2];
        let p2x: f32 = verts[i2 * 3 + 0]; let p2y: f32 = verts[i2 * 3 + 1]; let p2z: f32 = verts[i2 * 3 + 2];

        let u1x: f32 = p1x - p0x; let u1y: f32 = p1y - p0y; let u1z: f32 = p1z - p0z;
        let u2x: f32 = p2x - p0x; let u2y: f32 = p2y - p0y; let u2z: f32 = p2z - p0z;
        let fnx: f32 = u1y * u2z - u1z * u2y;
        let fny: f32 = u1z * u2x - u1x * u2z;
        let fnz: f32 = u1x * u2y - u1y * u2x;
        let inv_n: f32 = 1.0 / sqrt(fnx * fnx + fny * fny + fnz * fnz + 1.0e-12);
        let nx: f32 = fnx * inv_n; let ny: f32 = fny * inv_n; let nz: f32 = fnz * inv_n;

        let wpx: f32 = b0 * p0x + b1 * p1x + b2 * p2x;
        let wpy: f32 = b0 * p0y + b1 * p1y + b2 * p2y;
        let wpz: f32 = b0 * p0z + b1 * p1z + b2 * p2z;
        let vrx: f32 = cam_ex - wpx; let vry: f32 = cam_ey - wpy; let vrz: f32 = cam_ez - wpz;
        let inv_v: f32 = 1.0 / sqrt(vrx * vrx + vry * vry + vrz * vrz + 1.0e-12);
        let vx: f32 = vrx * inv_v; let vy: f32 = vry * inv_v; let vz: f32 = vrz * inv_v;

        let base_ar: f32 = b0 * pbr[i0 * 6 + 0] + b1 * pbr[i1 * 6 + 0] + b2 * pbr[i2 * 6 + 0];
        let base_ag: f32 = b0 * pbr[i0 * 6 + 1] + b1 * pbr[i1 * 6 + 1] + b2 * pbr[i2 * 6 + 1];
        let base_ab: f32 = b0 * pbr[i0 * 6 + 2] + b1 * pbr[i1 * 6 + 2] + b2 * pbr[i2 * 6 + 2];
        let rough_raw: f32 = b0 * pbr[i0 * 6 + 3] + b1 * pbr[i1 * 6 + 3] + b2 * pbr[i2 * 6 + 3];
        let metal_raw: f32 = b0 * pbr[i0 * 6 + 4] + b1 * pbr[i1 * 6 + 4] + b2 * pbr[i2 * 6 + 4];
        let rough: f32 = min(max(rough_raw, 0.05), 1.0);
        let metal: f32 = min(max(metal_raw, 0.0), 1.0);
        let emiss: f32 = b0 * pbr[i0 * 6 + 5] + b1 * pbr[i1 * 6 + 5] + b2 * pbr[i2 * 6 + 5];

        var tr: f32 = 1.0; var tg: f32 = 1.0; var tb: f32 = 1.0;
        var q00: i32 = 0; var q10: i32 = 0; var q01: i32 = 0; var q11: i32 = 0;
        var wu: f32 = 0.0; var wv: f32 = 0.0;
        var u_raw: f32 = 0.0; var v_raw: f32 = 0.0;
        if (tex_w > 0 && tex_h > 0) {
            u_raw = b0 * uvs[i0 * 2 + 0] + b1 * uvs[i1 * 2 + 0] + b2 * uvs[i2 * 2 + 0];
            v_raw = b0 * uvs[i0 * 2 + 1] + b1 * uvs[i1 * 2 + 1] + b2 * uvs[i2 * 2 + 1];
            let u_c: f32 = min(max(u_raw, 0.0), 1.0);
            let v_c: f32 = min(max(v_raw, 0.0), 1.0);
            let fx_t: f32 = u_c * ((tex_w - 1) as f32);
            let fy_t: f32 = v_c * ((tex_h - 1) as f32);
            let tx0_i: i32 = min(max(fx_t as i32, 0), tex_w - 1);
            let ty0_i: i32 = min(max(fy_t as i32, 0), tex_h - 1);
            let tx1_i: i32 = min(tx0_i + 1, tex_w - 1);
            let ty1_i: i32 = min(ty0_i + 1, tex_h - 1);
            wu = fx_t - (tx0_i as f32);
            wv = fy_t - (ty0_i as f32);
            let w00: f32 = (1.0 - wu) * (1.0 - wv);
            let w10: f32 = wu * (1.0 - wv);
            let w01: f32 = (1.0 - wu) * wv;
            let w11: f32 = wu * wv;
            q00 = (ty0_i * tex_w + tx0_i) * 3;
            q10 = (ty0_i * tex_w + tx1_i) * 3;
            q01 = (ty1_i * tex_w + tx0_i) * 3;
            q11 = (ty1_i * tex_w + tx1_i) * 3;
            tr = w00 * tex[q00 + 0] + w10 * tex[q10 + 0] + w01 * tex[q01 + 0] + w11 * tex[q11 + 0];
            tg = w00 * tex[q00 + 1] + w10 * tex[q10 + 1] + w01 * tex[q01 + 1] + w11 * tex[q11 + 1];
            tb = w00 * tex[q00 + 2] + w10 * tex[q10 + 2] + w01 * tex[q01 + 2] + w11 * tex[q11 + 2];
        }
        let ar: f32 = base_ar * tr;
        let ag: f32 = base_ag * tg;
        let ab: f32 = base_ab * tb;

        let alpha_r: f32 = rough * rough;
        let a2: f32 = alpha_r * alpha_r;
        let ndv_raw: f32 = nx * vx + ny * vy + nz * vz;
        let ndv: f32 = max(ndv_raw, 1.0e-4);
        let k_g: f32 = (rough + 1.0) * (rough + 1.0) * 0.125;
        let gv_den: f32 = ndv * (1.0 - k_g) + k_g;
        let gv: f32 = ndv / gv_den;
        let f0r: f32 = 0.04 * (1.0 - metal) + ar * metal;
        let f0g: f32 = 0.04 * (1.0 - metal) + ag * metal;
        let f0b: f32 = 0.04 * (1.0 - metal) + ab * metal;
        let diff_s: f32 = (1.0 - metal) * inv_pi;

        var col_r: f32 = emiss * ar;
        var col_g: f32 = emiss * ag;
        var col_b: f32 = emiss * ab;
        for (var li: i32 = 0; li < n_lights; li += 1) {
            let lb: i32 = li * 7;
            let lrx: f32 = lights[lb + 0]; let lry: f32 = lights[lb + 1]; let lrz: f32 = lights[lb + 2];
            let inv_l: f32 = 1.0 / sqrt(lrx * lrx + lry * lry + lrz * lrz + 1.0e-12);
            let lx: f32 = lrx * inv_l; let ly: f32 = lry * inv_l; let lz: f32 = lrz * inv_l;
            let lcr: f32 = lights[lb + 3]; let lcg: f32 = lights[lb + 4]; let lcb: f32 = lights[lb + 5];
            let amb: f32 = lights[lb + 6];
            let hrx: f32 = vx + lx; let hry: f32 = vy + ly; let hrz: f32 = vz + lz;
            let inv_h: f32 = 1.0 / sqrt(hrx * hrx + hry * hry + hrz * hrz + 1.0e-12);
            let hx: f32 = hrx * inv_h; let hy: f32 = hry * inv_h; let hz: f32 = hrz * inv_h;
            let ndl: f32 = max(nx * lx + ny * ly + nz * lz, 0.0);
            let ndh: f32 = max(nx * hx + ny * hy + nz * hz, 0.0);
            let vdh: f32 = min(max(vx * hx + vy * hy + vz * hz, 0.0), 1.0);
            let denom_d: f32 = ndh * ndh * (a2 - 1.0) + 1.0;
            let d_ggx: f32 = a2 * inv_pi / (denom_d * denom_d + 1.0e-8);
            let gl: f32 = ndl / (ndl * (1.0 - k_g) + k_g + 1.0e-8);
            let omv: f32 = 1.0 - vdh;
            let f_pow: f32 = omv * omv * omv * omv * omv;
            let fr: f32 = f0r + (1.0 - f0r) * f_pow;
            let fg: f32 = f0g + (1.0 - f0g) * f_pow;
            let fb: f32 = f0b + (1.0 - f0b) * f_pow;
            let spec_s: f32 = (d_ggx * gv * gl) / (4.0 * ndv * ndl + 1.0e-4);
            col_r += amb * ar + (diff_s * ar + spec_s * fr) * lcr * ndl;
            col_g += amb * ag + (diff_s * ag + spec_s * fg) * lcg * ndl;
            col_b += amb * ab + (diff_s * ab + spec_s * fb) * lcb * ndl;
        }

        // Soft-z compositing backward
        let z_arg: f32 = (z_ref - depth) / gamma;
        let z_exp: f32 = exp(min(max(z_arg, -20.0), 20.0));
        let w: f32 = D * z_exp;

        let d_cr: f32 = d_or * w * inv_w;
        let d_cg: f32 = d_og * w * inv_w;
        let d_cb: f32 = d_ob * w * inv_w;
        let d_w: f32 = (d_or * (col_r - fin_r) + d_og * (col_g - fin_g) + d_ob * (col_b - fin_b)) * inv_w;

        var d_D: f32 = d_w * z_exp;
        if (1.0 - D > 1.0e-6) {
            d_D += d_oa * (prod_1mD / (1.0 - D));
        }
        var d_depth: f32 = 0.0;
        if (z_arg > -20.0 && z_arg < 20.0) {
            d_depth = d_w * w * (-1.0 / gamma);
        }

)" R"(
        // Reverse PBR shading wrt (N, V, ar/ag/ab, rough, metal, emiss, lights)
        var d_ar: f32 = d_cr * emiss;
        var d_ag: f32 = d_cg * emiss;
        var d_ab: f32 = d_cb * emiss;
        let d_emiss: f32 = d_cr * ar + d_cg * ag + d_cb * ab;
        var d_rough: f32 = 0.0;
        var d_metal: f32 = 0.0;
        var d_f0r: f32 = 0.0; var d_f0g: f32 = 0.0; var d_f0b: f32 = 0.0;
        var d_nx: f32 = 0.0; var d_ny: f32 = 0.0; var d_nz: f32 = 0.0;
        var d_vx: f32 = 0.0; var d_vy: f32 = 0.0; var d_vz: f32 = 0.0;
        var d_ndv: f32 = 0.0;
        var d_gv: f32 = 0.0;
        var d_kg: f32 = 0.0;
        var d_a2: f32 = 0.0;

        for (var li: i32 = 0; li < n_lights; li += 1) {
            let lb: i32 = li * 7;
            let lrx: f32 = lights[lb + 0]; let lry: f32 = lights[lb + 1]; let lrz: f32 = lights[lb + 2];
            let inv_l: f32 = 1.0 / sqrt(lrx * lrx + lry * lry + lrz * lrz + 1.0e-12);
            let lx: f32 = lrx * inv_l; let ly: f32 = lry * inv_l; let lz: f32 = lrz * inv_l;
            let lcr: f32 = lights[lb + 3]; let lcg: f32 = lights[lb + 4]; let lcb: f32 = lights[lb + 5];
            let amb: f32 = lights[lb + 6];

            let hrx: f32 = vx + lx; let hry: f32 = vy + ly; let hrz: f32 = vz + lz;
            let inv_h: f32 = 1.0 / sqrt(hrx * hrx + hry * hry + hrz * hrz + 1.0e-12);
            let hx: f32 = hrx * inv_h; let hy: f32 = hry * inv_h; let hz: f32 = hrz * inv_h;

            let ndl_raw: f32 = nx * lx + ny * ly + nz * lz;
            let ndh_raw: f32 = nx * hx + ny * hy + nz * hz;
            let vdh_raw: f32 = vx * hx + vy * hy + vz * hz;
            let ndl: f32 = max(ndl_raw, 0.0);
            let ndh: f32 = max(ndh_raw, 0.0);
            let vdh: f32 = min(max(vdh_raw, 0.0), 1.0);

            let denom_d: f32 = ndh * ndh * (a2 - 1.0) + 1.0;
            let d_den2: f32 = denom_d * denom_d + 1.0e-8;
            let d_ggx: f32 = a2 * inv_pi / d_den2;
            let gl_den: f32 = ndl * (1.0 - k_g) + k_g + 1.0e-8;
            let gl: f32 = ndl / gl_den;
            let omv: f32 = 1.0 - vdh;
            let f_pow: f32 = omv * omv * omv * omv * omv;
            let fr: f32 = f0r + (1.0 - f0r) * f_pow;
            let fg: f32 = f0g + (1.0 - f0g) * f_pow;
            let fb: f32 = f0b + (1.0 - f0b) * f_pow;
            let spec_den: f32 = 4.0 * ndv * ndl + 1.0e-4;
            let spec_s: f32 = (d_ggx * gv * gl) / spec_den;

            // Ambient + light color
            d_ar += d_cr * amb; d_ag += d_cg * amb; d_ab += d_cb * amb;
            let d_amb_l: f32 = d_cr * ar + d_cg * ag + d_cb * ab;
            d_lights.atomic_add(lb + 6, d_amb_l);
            d_lights.atomic_add(lb + 3, d_cr * (diff_s * ar + spec_s * fr) * ndl);
            d_lights.atomic_add(lb + 4, d_cg * (diff_s * ag + spec_s * fg) * ndl);
            d_lights.atomic_add(lb + 5, d_cb * (diff_s * ab + spec_s * fb) * ndl);

            let lr_n: f32 = lcr * ndl; let lg_n: f32 = lcg * ndl; let lb_n: f32 = lcb * ndl;
            d_ar += d_cr * diff_s * lr_n;
            d_ag += d_cg * diff_s * lg_n;
            d_ab += d_cb * diff_s * lb_n;
            d_metal += -(d_cr * ar * lr_n + d_cg * ag * lg_n + d_cb * ab * lb_n) * inv_pi;

            let d_spec_s: f32 = d_cr * fr * lr_n + d_cg * fg * lg_n + d_cb * fb * lb_n;
            let d_fr: f32 = d_cr * spec_s * lr_n;
            let d_fg: f32 = d_cg * spec_s * lg_n;
            let d_fb: f32 = d_cb * spec_s * lb_n;
            var d_ndl: f32 = d_cr * (diff_s * ar + spec_s * fr) * lcr
                           + d_cg * (diff_s * ag + spec_s * fg) * lcg
                           + d_cb * (diff_s * ab + spec_s * fb) * lcb;

            d_f0r += d_fr * (1.0 - f_pow);
            d_f0g += d_fg * (1.0 - f_pow);
            d_f0b += d_fb * (1.0 - f_pow);
            let d_fpow: f32 = d_fr * (1.0 - f0r) + d_fg * (1.0 - f0g) + d_fb * (1.0 - f0b);
            var d_vdh: f32 = -5.0 * d_fpow * omv * omv * omv * omv;
            if (vdh_raw <= 0.0 || vdh_raw >= 1.0) { d_vdh = 0.0; }

            let d_dggx: f32 = d_spec_s * (gv * gl) / spec_den;
            d_gv += d_spec_s * (d_ggx * gl) / spec_den;
            let d_gl: f32 = d_spec_s * (d_ggx * gv) / spec_den;
            let d_sden: f32 = -d_spec_s * spec_s / spec_den;
            d_ndv += d_sden * 4.0 * ndl;
            d_ndl += d_sden * 4.0 * ndv;

            d_ndl += d_gl * (k_g + 1.0e-8) / (gl_den * gl_den);
            d_kg += d_gl * (-ndl * (1.0 - ndl)) / (gl_den * gl_den);

            let d_dd: f32 = -d_dggx * d_ggx * (2.0 * denom_d / d_den2);
            d_a2 += d_dggx * (inv_pi / d_den2) + d_dd * (ndh * ndh);
            var d_ndh: f32 = d_dd * 2.0 * ndh * (a2 - 1.0);
            if (ndh_raw <= 0.0) { d_ndh = 0.0; }
            if (ndl_raw <= 0.0) { d_ndl = 0.0; }

            // Backprop H = normalize(V + L)
            let d_hx: f32 = d_ndh * nx + d_vdh * vx;
            let d_hy: f32 = d_ndh * ny + d_vdh * vy;
            let d_hz: f32 = d_ndh * nz + d_vdh * vz;
            let h_dot: f32 = hx * d_hx + hy * d_hy + hz * d_hz;
            let d_hrx: f32 = (d_hx - hx * h_dot) * inv_h;
            let d_hry: f32 = (d_hy - hy * h_dot) * inv_h;
            let d_hrz: f32 = (d_hz - hz * h_dot) * inv_h;

            d_nx += d_ndl * lx + d_ndh * hx;
            d_ny += d_ndl * ly + d_ndh * hy;
            d_nz += d_ndl * lz + d_ndh * hz;
            d_vx += d_vdh * hx + d_hrx;
            d_vy += d_vdh * hy + d_hry;
            d_vz += d_vdh * hz + d_hrz;

            let d_lx: f32 = d_ndl * nx + d_hrx;
            let d_ly: f32 = d_ndl * ny + d_hry;
            let d_lz: f32 = d_ndl * nz + d_hrz;
            let l_dot: f32 = lx * d_lx + ly * d_ly + lz * d_lz;
            d_lights.atomic_add(lb + 0, (d_lx - lx * l_dot) * inv_l);
            d_lights.atomic_add(lb + 1, (d_ly - ly * l_dot) * inv_l);
            d_lights.atomic_add(lb + 2, (d_lz - lz * l_dot) * inv_l);
        }

        // Backprop gv, f0, rough, metal, ndv
        d_ndv += d_gv * k_g / (gv_den * gv_den);
        d_kg += d_gv * (-ndv * (1.0 - ndv)) / (gv_den * gv_den);
        d_rough += d_kg * (rough + 1.0) * 0.25 + d_a2 * 4.0 * rough * rough * rough;
        if (rough_raw <= 0.05 || rough_raw >= 1.0) { d_rough = 0.0; }

        d_ar += d_f0r * metal; d_ag += d_f0g * metal; d_ab += d_f0b * metal;
        d_metal += d_f0r * (ar - 0.04) + d_f0g * (ag - 0.04) + d_f0b * (ab - 0.04);
        if (metal_raw <= 0.0 || metal_raw >= 1.0) { d_metal = 0.0; }

        if (ndv_raw > 1.0e-4) {
            d_nx += d_ndv * vx; d_ny += d_ndv * vy; d_nz += d_ndv * vz;
            d_vx += d_ndv * nx; d_vy += d_ndv * ny; d_vz += d_ndv * nz;
        }

        // Backprop optional bilinear UV texture
        var d_base_ar: f32 = d_ar * tr;
        var d_base_ag: f32 = d_ag * tg;
        var d_base_ab: f32 = d_ab * tb;
        var d_u_c: f32 = 0.0;
        var d_v_c: f32 = 0.0;
        if (tex_w > 0 && tex_h > 0) {
            let d_tr: f32 = d_ar * base_ar;
            let d_tg: f32 = d_ag * base_ag;
            let d_tb: f32 = d_ab * base_ab;
            let w00: f32 = (1.0 - wu) * (1.0 - wv);
            let w10: f32 = wu * (1.0 - wv);
            let w01: f32 = (1.0 - wu) * wv;
            let w11: f32 = wu * wv;
            d_tex.atomic_add(q00 + 0, d_tr * w00); d_tex.atomic_add(q00 + 1, d_tg * w00); d_tex.atomic_add(q00 + 2, d_tb * w00);
            d_tex.atomic_add(q10 + 0, d_tr * w10); d_tex.atomic_add(q10 + 1, d_tg * w10); d_tex.atomic_add(q10 + 2, d_tb * w10);
            d_tex.atomic_add(q01 + 0, d_tr * w01); d_tex.atomic_add(q01 + 1, d_tg * w01); d_tex.atomic_add(q01 + 2, d_tb * w01);
            d_tex.atomic_add(q11 + 0, d_tr * w11); d_tex.atomic_add(q11 + 1, d_tg * w11); d_tex.atomic_add(q11 + 2, d_tb * w11);

            let d_wu: f32 = d_tr * ((1.0 - wv) * (tex[q10 + 0] - tex[q00 + 0]) + wv * (tex[q11 + 0] - tex[q01 + 0]))
                          + d_tg * ((1.0 - wv) * (tex[q10 + 1] - tex[q00 + 1]) + wv * (tex[q11 + 1] - tex[q01 + 1]))
                          + d_tb * ((1.0 - wv) * (tex[q10 + 2] - tex[q00 + 2]) + wv * (tex[q11 + 2] - tex[q01 + 2]));
            let d_wv: f32 = d_tr * ((1.0 - wu) * (tex[q01 + 0] - tex[q00 + 0]) + wu * (tex[q11 + 0] - tex[q10 + 0]))
                          + d_tg * ((1.0 - wu) * (tex[q01 + 1] - tex[q00 + 1]) + wu * (tex[q11 + 1] - tex[q10 + 1]))
                          + d_tb * ((1.0 - wu) * (tex[q01 + 2] - tex[q00 + 2]) + wu * (tex[q11 + 2] - tex[q10 + 2]));
            if (u_raw > 0.0 && u_raw < 1.0) { d_u_c = d_wu * ((tex_w - 1) as f32); }
            if (v_raw > 0.0 && v_raw < 1.0) { d_v_c = d_wv * ((tex_h - 1) as f32); }
            d_uvs.atomic_add(i0 * 2 + 0, b0 * d_u_c); d_uvs.atomic_add(i0 * 2 + 1, b0 * d_v_c);
            d_uvs.atomic_add(i1 * 2 + 0, b1 * d_u_c); d_uvs.atomic_add(i1 * 2 + 1, b1 * d_v_c);
            d_uvs.atomic_add(i2 * 2 + 0, b2 * d_u_c); d_uvs.atomic_add(i2 * 2 + 1, b2 * d_v_c);
        }

        // Accumulate d_pbr for 3 vertices
        d_pbr.atomic_add(i0 * 6 + 0, b0 * d_base_ar); d_pbr.atomic_add(i0 * 6 + 1, b0 * d_base_ag);
        d_pbr.atomic_add(i0 * 6 + 2, b0 * d_base_ab); d_pbr.atomic_add(i0 * 6 + 3, b0 * d_rough);
        d_pbr.atomic_add(i0 * 6 + 4, b0 * d_metal);   d_pbr.atomic_add(i0 * 6 + 5, b0 * d_emiss);

        d_pbr.atomic_add(i1 * 6 + 0, b1 * d_base_ar); d_pbr.atomic_add(i1 * 6 + 1, b1 * d_base_ag);
        d_pbr.atomic_add(i1 * 6 + 2, b1 * d_base_ab); d_pbr.atomic_add(i1 * 6 + 3, b1 * d_rough);
        d_pbr.atomic_add(i1 * 6 + 4, b1 * d_metal);   d_pbr.atomic_add(i1 * 6 + 5, b1 * d_emiss);

        d_pbr.atomic_add(i2 * 6 + 0, b2 * d_base_ar); d_pbr.atomic_add(i2 * 6 + 1, b2 * d_base_ag);
        d_pbr.atomic_add(i2 * 6 + 2, b2 * d_base_ab); d_pbr.atomic_add(i2 * 6 + 3, b2 * d_rough);
        d_pbr.atomic_add(i2 * 6 + 4, b2 * d_metal);   d_pbr.atomic_add(i2 * 6 + 5, b2 * d_emiss);

        // Backprop V = normalize(cam_eye - wp)
        let v_dot: f32 = vx * d_vx + vy * d_vy + vz * d_vz;
        let d_vrx: f32 = (d_vx - vx * v_dot) * inv_v;
        let d_vry: f32 = (d_vy - vy * v_dot) * inv_v;
        let d_vrz: f32 = (d_vz - vz * v_dot) * inv_v;
        d_cam.atomic_add(0, d_vrx); d_cam.atomic_add(1, d_vry); d_cam.atomic_add(2, d_vrz);
        let d_wpx: f32 = -d_vrx; let d_wpy: f32 = -d_vry; let d_wpz: f32 = -d_vrz;

        // Backprop face normal N = normalize(u1 x u2)
        let n_dot: f32 = nx * d_nx + ny * d_ny + nz * d_nz;
        let d_fnx: f32 = (d_nx - nx * n_dot) * inv_n;
        let d_fny: f32 = (d_ny - ny * n_dot) * inv_n;
        let d_fnz: f32 = (d_nz - nz * n_dot) * inv_n;
        // d_u1 = cross(u2, d_fn), d_u2 = cross(d_fn, u1)
        let du1x: f32 = u2y * d_fnz - u2z * d_fny;
        let du1y: f32 = u2z * d_fnx - u2x * d_fnz;
        let du1z: f32 = u2x * d_fny - u2y * d_fnx;
        let du2x: f32 = d_fny * u1z - d_fnz * u1y;
        let du2y: f32 = d_fnz * u1x - d_fnx * u1z;
        let du2z: f32 = d_fnx * u1y - d_fny * u1x;

        d_verts.atomic_add(i0 * 3 + 0, b0 * d_wpx - du1x - du2x);
        d_verts.atomic_add(i0 * 3 + 1, b0 * d_wpy - du1y - du2y);
        d_verts.atomic_add(i0 * 3 + 2, b0 * d_wpz - du1z - du2z);
        d_verts.atomic_add(i1 * 3 + 0, b1 * d_wpx + du1x);
        d_verts.atomic_add(i1 * 3 + 1, b1 * d_wpy + du1y);
        d_verts.atomic_add(i1 * 3 + 2, b1 * d_wpz + du1z);
        d_verts.atomic_add(i2 * 3 + 0, b2 * d_wpx + du2x);
        d_verts.atomic_add(i2 * 3 + 1, b2 * d_wpy + du2y);
        d_verts.atomic_add(i2 * 3 + 2, b2 * d_wpz + du2z);

        // Depth gradients to proj[i].z
        d_proj.atomic_add(i0 * 4 + 2, d_depth * b0);
        d_proj.atomic_add(i1 * 4 + 2, d_depth * b1);
        d_proj.atomic_add(i2 * 4 + 2, d_depth * b2);

        // SoftRas edge distance derivative wrt projected screen coords (sx, sy)
        var d_sx0: f32 = 0.0; var d_sy0: f32 = 0.0;
        var d_sx1: f32 = 0.0; var d_sy1: f32 = 0.0;
        var d_sx2: f32 = 0.0; var d_sy2: f32 = 0.0;
        if (arg > -30.0 && arg < 30.0) {
            let d_min_d2: f32 = d_D * D * (1.0 - D) * (sgn / sigma);
            if (win_e == 0) {
                let dqx: f32 = -2.0 * dx0 * d_min_d2; let dqy: f32 = -2.0 * dy0 * d_min_d2;
                d_sx0 += dqx * (1.0 - t_e0); d_sy0 += dqy * (1.0 - t_e0);
                d_sx1 += dqx * t_e0;         d_sy1 += dqy * t_e0;
            } else if (win_e == 1) {
                let dqx: f32 = -2.0 * dx1 * d_min_d2; let dqy: f32 = -2.0 * dy1 * d_min_d2;
                d_sx1 += dqx * (1.0 - t_e1); d_sy1 += dqy * (1.0 - t_e1);
                d_sx2 += dqx * t_e1;         d_sy2 += dqy * t_e1;
            } else {
                let dqx: f32 = -2.0 * dx2 * d_min_d2; let dqy: f32 = -2.0 * dy2 * d_min_d2;
                d_sx2 += dqx * (1.0 - t_e2); d_sy2 += dqy * (1.0 - t_e2);
                d_sx0 += dqx * t_e2;         d_sy0 += dqy * t_e2;
            }
        }

        // Barycentric gradients wrt (sx, sy)
        var d_b0: f32 = d_depth * z0 + (d_wpx * p0x + d_wpy * p0y + d_wpz * p0z)
                      + d_base_ar * pbr[i0 * 6 + 0] + d_base_ag * pbr[i0 * 6 + 1] + d_base_ab * pbr[i0 * 6 + 2]
                      + d_rough * pbr[i0 * 6 + 3] + d_metal * pbr[i0 * 6 + 4] + d_emiss * pbr[i0 * 6 + 5];
        var d_b1: f32 = d_depth * z1 + (d_wpx * p1x + d_wpy * p1y + d_wpz * p1z)
                      + d_base_ar * pbr[i1 * 6 + 0] + d_base_ag * pbr[i1 * 6 + 1] + d_base_ab * pbr[i1 * 6 + 2]
                      + d_rough * pbr[i1 * 6 + 3] + d_metal * pbr[i1 * 6 + 4] + d_emiss * pbr[i1 * 6 + 5];
        var d_b2: f32 = d_depth * z2 + (d_wpx * p2x + d_wpy * p2y + d_wpz * p2z)
                      + d_base_ar * pbr[i2 * 6 + 0] + d_base_ag * pbr[i2 * 6 + 1] + d_base_ab * pbr[i2 * 6 + 2]
                      + d_rough * pbr[i2 * 6 + 3] + d_metal * pbr[i2 * 6 + 4] + d_emiss * pbr[i2 * 6 + 5];
        if (tex_w > 0 && tex_h > 0) {
            d_b0 += d_u_c * uvs[i0 * 2 + 0] + d_v_c * uvs[i0 * 2 + 1];
            d_b1 += d_u_c * uvs[i1 * 2 + 0] + d_v_c * uvs[i1 * 2 + 1];
            d_b2 += d_u_c * uvs[i2 * 2 + 0] + d_v_c * uvs[i2 * 2 + 1];
        }

        let b_dot: f32 = d_b0 * b0 + d_b1 * b1 + d_b2 * b2;
        var d_b0r: f32 = (d_b0 - b_dot) * inv_bsum;
        var d_b1r: f32 = (d_b1 - b_dot) * inv_bsum;
        var d_b2r: f32 = (d_b2 - b_dot) * inv_bsum;
        if (b0r <= 0.0 || b0r >= 1.0) { d_b0r = 0.0; }
        if (b1r <= 0.0 || b1r >= 1.0) { d_b1r = 0.0; }
        if (b2r <= 0.0 || b2r >= 1.0) { d_b2r = 0.0; }

        let d_e0: f32 = d_b0r * inv_a;
        let d_e1: f32 = d_b1r * inv_a;
        let d_e2: f32 = d_b2r * inv_a;
        let d_area: f32 = -(d_b0r * b0r + d_b1r * b1r + d_b2r * b2r) * inv_a;

        d_sx0 += d_e1 * (py - sy2) + d_e2 * (sy1 - py) + d_area * (sy1 - sy2);
        d_sy0 += d_e1 * (sx2 - px) + d_e2 * (px - sx1) + d_area * (sx2 - sx1);
        d_sx1 += d_e0 * (sy2 - py) + d_e2 * (py - sy0) + d_area * (sy2 - sy0);
        d_sy1 += d_e0 * (px - sx2) + d_e2 * (sx0 - px) + d_area * (sx0 - sx2);
        d_sx2 += d_e0 * (py - sy1) + d_e1 * (sy0 - py) + d_area * (sy0 - sy1);
        d_sy2 += d_e0 * (sx1 - px) + d_e1 * (px - sx0) + d_area * (sx1 - sx0);

        d_proj.atomic_add(i0 * 4 + 0, d_sx0); d_proj.atomic_add(i0 * 4 + 1, d_sy0);
        d_proj.atomic_add(i1 * 4 + 0, d_sx1); d_proj.atomic_add(i1 * 4 + 1, d_sy1);
        d_proj.atomic_add(i2 * 4 + 0, d_sx2); d_proj.atomic_add(i2 * 4 + 1, d_sy2);
    }
}
)";

}  // namespace bro::bronze_host::diff_tape_detail
