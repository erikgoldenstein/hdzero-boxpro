#include "sim_metrics.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static double mse_to_psnr(double mse) {
    if (mse <= 1e-9)
        return 99.0;
    return 10.0 * log10((255.0 * 255.0) / mse);
}

static double compute_ssim_roi(const uint8_t *a, const uint8_t *b, uint32_t w,
                               uint32_t x0, uint32_t y0, uint32_t rw, uint32_t rh) {
    double sa = 0, sb = 0;
    uint32_t n = rw * rh;
    for (uint32_t y = y0; y < y0 + rh; y++) {
        for (uint32_t x = x0; x < x0 + rw; x++) {
            sa += a[(size_t)y * w + x];
            sb += b[(size_t)y * w + x];
        }
    }
    double ma = sa / n, mb = sb / n;
    double va = 0, vb = 0, cov = 0;
    for (uint32_t y = y0; y < y0 + rh; y++) {
        for (uint32_t x = x0; x < x0 + rw; x++) {
            double da = a[(size_t)y * w + x] - ma;
            double db = b[(size_t)y * w + x] - mb;
            va += da * da;
            vb += db * db;
            cov += da * db;
        }
    }
    va /= n;
    vb /= n;
    cov /= n;
    const double c1 = (0.01 * 255.0) * (0.01 * 255.0);
    const double c2 = (0.03 * 255.0) * (0.03 * 255.0);
    return ((2.0 * ma * mb + c1) * (2.0 * cov + c2)) /
           ((ma * ma + mb * mb + c1) * (va + vb + c2));
}

void sim_eval_metrics(const sim_buf_t *test, const sim_buf_t *ref, float click_thresh_lsb,
                      bool eval_wires_and_osd, sim_frame_metrics_t *out) {
    const uint32_t w = test->width;
    const uint32_t h = test->height;

    /* 1. Full-frame Y & UV PSNR (excluding 8-px border) */
    double mse_y = 0.0;
    uint64_t cnt_y = 0;
    for (uint32_t y = 8; y + 8 < h; y++) {
        for (uint32_t x = 8; x + 8 < w; x++) {
            double d = (double)test->y[(size_t)y * w + x] - (double)ref->y[(size_t)y * w + x];
            mse_y += d * d;
            cnt_y++;
        }
    }
    out->psnr_y_db = mse_to_psnr(mse_y / (double)cnt_y);

    double mse_uv = 0.0;
    uint64_t cnt_uv = 0;
    for (uint32_t y = 4; y + 4 < h / 2; y++) {
        for (uint32_t x = 8; x + 8 < w; x++) {
            double d = (double)test->uv[(size_t)y * w + x] - (double)ref->uv[(size_t)y * w + x];
            mse_uv += d * d;
            cnt_uv++;
        }
    }
    out->psnr_uv_db = mse_to_psnr(mse_uv / (double)cnt_uv);

    /* 2. Flat mid-gray patch variance & Rice-click outlier count / energy
     * Inset by 6 px so interlaced field-bob at patch boundary is not miscounted as clicks */
    double sum_y = 0, sum_y2 = 0;
    uint32_t n_flat = 0;
    uint32_t outliers = 0;
    double out_energy = 0.0;
    for (uint32_t y = SIM_ROI_FLAT_Y0 + 6; y + 6 < SIM_ROI_FLAT_Y0 + SIM_ROI_FLAT_H; y++) {
        for (uint32_t x = SIM_ROI_FLAT_X0 + 6; x + 6 < SIM_ROI_FLAT_X0 + SIM_ROI_FLAT_W; x++) {
            double v = test->y[(size_t)y * w + x];
            double r = ref->y[(size_t)y * w + x];
            double d = fabs(v - r);
            sum_y += v;
            sum_y2 += v * v;
            n_flat++;
            if (d > (double)click_thresh_lsb) {
                outliers++;
                out_energy += d * d;
            }
        }
    }
    double my = sum_y / n_flat;
    out->flat_var_y = (sum_y2 / n_flat) - my * my;
    out->click_outliers = outliers;
    out->click_energy = out_energy;

    double sum_uv = 0, sum_uv2 = 0;
    uint32_t n_uv = 0;
    for (uint32_t y = SIM_ROI_FLAT_Y0 / 2; y < (SIM_ROI_FLAT_Y0 + SIM_ROI_FLAT_H) / 2; y++) {
        for (uint32_t x = SIM_ROI_FLAT_X0; x < SIM_ROI_FLAT_X0 + SIM_ROI_FLAT_W; x++) {
            double v = test->uv[(size_t)y * w + x];
            sum_uv += v;
            sum_uv2 += v * v;
            n_uv++;
        }
    }
    double muv = sum_uv / n_uv;
    out->flat_var_uv = (sum_uv2 / n_uv) - muv * muv;

    /* 3. Thin horizontal & vertical wire contrast retention + OSD SSIM */
    out->hwire_contrast_pct = 100.0;
    out->vwire_contrast_pct = 100.0;
    out->osd_ssim = 1.0;

    if (eval_wires_and_osd) {
        /* Horizontal 1-CVBS-line wire at y = SIM_ROI_HWIRE_Y..+2 (compare peak vs dark bg) */
        double h_wire_test = 0, h_bg_test = 0, h_wire_ref = 0, h_bg_ref = 0;
        uint32_t hn = SIM_ROI_HWIRE_X1 - SIM_ROI_HWIRE_X0;
        for (uint32_t x = SIM_ROI_HWIRE_X0; x < SIM_ROI_HWIRE_X1; x++) {
            double peak_t = test->y[(size_t)(SIM_ROI_HWIRE_Y + 1) * w + x];
            double bg_t = 0.5 * (test->y[(size_t)(SIM_ROI_HWIRE_Y - 12) * w + x] +
                                 test->y[(size_t)(SIM_ROI_HWIRE_Y + 15) * w + x]);
            double peak_r = ref->y[(size_t)(SIM_ROI_HWIRE_Y + 1) * w + x];
            double bg_r = 0.5 * (ref->y[(size_t)(SIM_ROI_HWIRE_Y - 12) * w + x] +
                                 ref->y[(size_t)(SIM_ROI_HWIRE_Y + 15) * w + x]);
            h_wire_test += peak_t;
            h_bg_test += bg_t;
            h_wire_ref += peak_r;
            h_bg_ref += bg_r;
        }
        double c_ref = (h_wire_ref - h_bg_ref) / hn;
        double c_tst = (h_wire_test - h_bg_test) / hn;
        out->hwire_contrast_pct = (c_ref > 1.0) ? (100.0 * c_tst / c_ref) : 100.0;

        /* Vertical 2-CVBS-px (4-px at 720p) wire centered at x = SIM_ROI_VWIRE_X + 1..2 */
        double v_wire_test = 0, v_bg_test = 0, v_wire_ref = 0, v_bg_ref = 0;
        uint32_t vn = SIM_ROI_VWIRE_Y1 - SIM_ROI_VWIRE_Y0;
        for (uint32_t y = SIM_ROI_VWIRE_Y0; y < SIM_ROI_VWIRE_Y1; y++) {
            double peak_t = 0.5 * (test->y[(size_t)y * w + SIM_ROI_VWIRE_X + 1] +
                                   test->y[(size_t)y * w + SIM_ROI_VWIRE_X + 2]);
            double bg_t = 0.5 * (test->y[(size_t)y * w + SIM_ROI_VWIRE_X - 16] +
                                 test->y[(size_t)y * w + SIM_ROI_VWIRE_X + 20]);
            double peak_r = 0.5 * (ref->y[(size_t)y * w + SIM_ROI_VWIRE_X + 1] +
                                   ref->y[(size_t)y * w + SIM_ROI_VWIRE_X + 2]);
            double bg_r = 0.5 * (ref->y[(size_t)y * w + SIM_ROI_VWIRE_X - 16] +
                                 ref->y[(size_t)y * w + SIM_ROI_VWIRE_X + 20]);
            v_wire_test += peak_t;
            v_bg_test += bg_t;
            v_wire_ref += peak_r;
            v_bg_ref += bg_r;
        }
        double vc_ref = (v_wire_ref - v_bg_ref) / vn;
        double vc_tst = (v_wire_test - v_bg_test) / vn;
        out->vwire_contrast_pct = (vc_ref > 1.0) ? (100.0 * vc_tst / vc_ref) : 100.0;

        /* OSD ROI SSIM (compare against clean scene with OSD composited) */
        out->osd_ssim = compute_ssim_roi(test->y, ref->y, w,
                                         SIM_ROI_OSD_X0, SIM_ROI_OSD_Y0,
                                         SIM_ROI_OSD_W, SIM_ROI_OSD_H);
    }
}

double sim_eval_fast_roll_ghost_pct(const sim_buf_t *test, const sim_buf_t *cur_ref,
                                    const sim_buf_t *prev_ref) {
    /* Measure mean signed residual ONLY in disoccluded trailing zone:
     * where prev_ref was bright (220) and cur_ref is now dark (36), 4..16 px behind the moving edge */
    const uint32_t w = test->width;
    const uint32_t h = test->height;
    double sum_ghost = 0.0;
    uint64_t cnt = 0;

    for (uint32_t y = 40; y + 40 < h; y++) {
        for (uint32_t x = 40; x + 40 < w; x++) {
            uint8_t cur_v = cur_ref->y[(size_t)y * w + x];
            uint8_t prv_v = prev_ref->y[(size_t)y * w + x];
            if (prv_v > 180 && cur_v < 60) {
                /* Avoid 3-px CVBS edge transition zone */
                if (cur_ref->y[(size_t)y * w + x - 4] < 60 && cur_ref->y[(size_t)y * w + x + 4] < 60) {
                    sum_ghost += (double)test->y[(size_t)y * w + x] - (double)cur_v;
                    cnt++;
                }
            }
        }
    }
    if (cnt == 0)
        return 0.0;
    double mean_err = fabs(sum_ghost / (double)cnt);
    return 100.0 * mean_err / (220.0 - 36.0);
}

int sim_dump_ppm(const char *path, const sim_buf_t *buf) {
    FILE *fp = fopen(path, "wb");
    if (!fp)
        return -1;
    fprintf(fp, "P6\n%u %u\n255\n", buf->width, buf->height);
    uint8_t *rgb = (uint8_t *)malloc((size_t)buf->width * 3);
    if (!rgb) {
        fclose(fp);
        return -1;
    }
    for (uint32_t y = 0; y < buf->height; y++) {
        const uint8_t *yr = buf->y + (size_t)y * buf->width;
        const uint8_t *uvr = buf->uv + (size_t)(y / 2) * buf->width;
        for (uint32_t x = 0; x < buf->width; x++) {
            int Y = (int)yr[x];
            int V = (int)uvr[(x & ~1u)] - 128;
            int U = (int)uvr[(x & ~1u) + 1] - 128;
            int R = Y + ((359 * V) >> 8);
            int G = Y - ((88 * U + 183 * V) >> 8);
            int B = Y + ((454 * U) >> 8);
            rgb[x * 3 + 0] = (uint8_t)(R < 0 ? 0 : (R > 255 ? 255 : R));
            rgb[x * 3 + 1] = (uint8_t)(G < 0 ? 0 : (G > 255 ? 255 : G));
            rgb[x * 3 + 2] = (uint8_t)(B < 0 ? 0 : (B > 255 ? 255 : B));
        }
        fwrite(rgb, 1, (size_t)buf->width * 3, fp);
    }
    free(rgb);
    fclose(fp);
    return 0;
}
