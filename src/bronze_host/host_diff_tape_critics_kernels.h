#pragma once
// GPU-resident `.bk` kernels for `DiffTape.eyeCriticLoss` (zero full-frame CPU copy!).

namespace bro::bronze_host::diff_tape_detail {

constexpr const char* kEyeCriticBkSrc = R"(
@kernel @grid(1)
pub fn eye_stats_pass(
    g: grid<1>,
    img: read_store<f32, 1>,
    stats: rw_store<f32, 1>,
    width: i32,
    height: i32,
    cols: i32
) {
    let i: i32 = g.x();
    let n: i32 = width * height;
    if (i >= n) { return; }
    let x: i32 = i % width;
    let y: i32 = i / width;
    let nx: f32 = ((x as f32) + 0.5) / (width as f32);
    let ny: f32 = ((y as f32) + 0.5) / (height as f32);
    let r: f32 = img[i * cols + 0];
    let gr: f32 = img[i * cols + 1];
    let b: f32 = img[i * cols + 2];
    let L: f32 = 0.2126 * r + 0.7152 * gr + 0.0722 * b;
    var m: f32 = L;
    if (cols >= 4) { m = img[i * cols + 3]; }
    stats.atomic_add(0, L);
    stats.atomic_add(1, m);
    stats.atomic_add(2, m * nx);
    stats.atomic_add(3, m * ny);
    stats.atomic_add(4, r);
    stats.atomic_add(5, gr);
    stats.atomic_add(6, b);
}

@kernel @grid(1)
pub fn eye_var_tv_pass(
    g: grid<1>,
    img: read_store<f32, 1>,
    stats: rw_store<f32, 1>,
    width: i32,
    height: i32,
    cols: i32,
    mean_l: f32,
    w_tv: f32
) {
    let i: i32 = g.x();
    let n: i32 = width * height;
    if (i >= n) { return; }
    let r: f32 = img[i * cols + 0];
    let gr: f32 = img[i * cols + 1];
    let b: f32 = img[i * cols + 2];
    let L: f32 = 0.2126 * r + 0.7152 * gr + 0.0722 * b;
    let dl: f32 = L - mean_l;
    stats.atomic_add(7, dl * dl);

    if (w_tv > 0.0) {
        let x: i32 = i % width;
        let y: i32 = i / width;
        if (x < width - 1 && y < height - 1) {
            let ix: i32 = i + 1;
            let iy: i32 = i + width;
            let lx: f32 = 0.2126 * img[ix * cols + 0] + 0.7152 * img[ix * cols + 1] + 0.0722 * img[ix * cols + 2];
            let ly: f32 = 0.2126 * img[iy * cols + 0] + 0.7152 * img[iy * cols + 1] + 0.0722 * img[iy * cols + 2];
            let dx: f32 = lx - L;
            let dy: f32 = ly - L;
            stats.atomic_add(8, sqrt(dx * dx + dy * dy + 1.0e-6));
        }
    }
}

@kernel @grid(1)
pub fn eye_grad_pass(
    g: grid<1>,
    img: read_store<f32, 1>,
    d_img: rw_store<f32, 1>,
    width: i32,
    height: i32,
    cols: i32,
    mean_l: f32,
    com_x: f32,
    com_y: f32,
    g_luma_const: f32,
    g_contrast_coeff: f32,
    g_cx: f32,
    g_cy: f32,
    g_cov_const: f32,
    g_col_r: f32,
    g_col_g: f32,
    g_col_b: f32,
    tv_scale: f32
) {
    let i: i32 = g.x();
    let n: i32 = width * height;
    if (i >= n) { return; }
    let x: i32 = i % width;
    let y: i32 = i / width;
    let nx: f32 = ((x as f32) + 0.5) / (width as f32);
    let ny: f32 = ((y as f32) + 0.5) / (height as f32);

    let r: f32 = img[i * cols + 0];
    let gr: f32 = img[i * cols + 1];
    let b: f32 = img[i * cols + 2];
    let L: f32 = 0.2126 * r + 0.7152 * gr + 0.0722 * b;

    let d_luma_local: f32 = g_luma_const + g_contrast_coeff * (L - mean_l);
    let d_mass_local: f32 = g_cov_const + g_cx * (nx - com_x) + g_cy * (ny - com_y);

    var dl_tot: f32 = d_luma_local;
    if (cols < 4) { dl_tot += d_mass_local; }

    d_img.atomic_add(i * cols + 0, g_col_r + 0.2126 * dl_tot);
    d_img.atomic_add(i * cols + 1, g_col_g + 0.7152 * dl_tot);
    d_img.atomic_add(i * cols + 2, g_col_b + 0.0722 * dl_tot);
    if (cols >= 4) {
        d_img.atomic_add(i * cols + 3, d_mass_local);
    }

    if (tv_scale > 0.0 && x < width - 1 && y < height - 1) {
        let ix: i32 = i + 1;
        let iy: i32 = i + width;
        let lx: f32 = 0.2126 * img[ix * cols + 0] + 0.7152 * img[ix * cols + 1] + 0.0722 * img[ix * cols + 2];
        let ly: f32 = 0.2126 * img[iy * cols + 0] + 0.7152 * img[iy * cols + 1] + 0.0722 * img[iy * cols + 2];
        let dx: f32 = lx - L;
        let dy: f32 = ly - L;
        let mag: f32 = sqrt(dx * dx + dy * dy + 1.0e-6);
        let c: f32 = tv_scale / mag;
        let gx_l: f32 = c * dx;
        let gy_l: f32 = c * dy;
        let gi_l: f32 = -(gx_l + gy_l);

        d_img.atomic_add(ix * cols + 0, 0.2126 * gx_l);
        d_img.atomic_add(ix * cols + 1, 0.7152 * gx_l);
        d_img.atomic_add(ix * cols + 2, 0.0722 * gx_l);
        d_img.atomic_add(iy * cols + 0, 0.2126 * gy_l);
        d_img.atomic_add(iy * cols + 1, 0.7152 * gy_l);
        d_img.atomic_add(iy * cols + 2, 0.0722 * gy_l);
        d_img.atomic_add(i * cols + 0, 0.2126 * gi_l);
        d_img.atomic_add(i * cols + 1, 0.7152 * gi_l);
        d_img.atomic_add(i * cols + 2, 0.0722 * gi_l);
    }
}
)";

}  // namespace bro::bronze_host::diff_tape_detail
