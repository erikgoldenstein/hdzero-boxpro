#include "ap_modules.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

typedef struct {
    ap_click_map_cfg_t cfg;
    uint32_t width;
    uint32_t height;
    uint8_t *tmp_y;
    uint8_t w_in_lut[256]; /* Q8 inlier weight: 255 = pure inlier, 0 = pure click */
    uint8_t cv_lut[256];   /* Q8 vertical-neighbor agreement c_v (noise-floor compensated) */
} click_map_state_t;

static int click_init(ap_module_t *self, uint32_t width, uint32_t height) {
    click_map_state_t *st = (click_map_state_t *)self->state;
    st->width = width;
    st->height = height;
    st->tmp_y = (uint8_t *)malloc((size_t)width * height);
    return st->tmp_y ? 0 : -1;
}

static void click_reset(ap_module_t *self) {
    (void)self;
}

static void click_destroy(ap_module_t *self) {
    if (!self)
        return;
    click_map_state_t *st = (click_map_state_t *)self->state;
    if (st)
        free(st->tmp_y);
    free(st);
    free(self);
}

/* Rebuild exact 2-component Gaussian + uniform-click posterior inlier LUT & noise-compensated cv LUT */
static void build_luts(click_map_state_t *st, float sigma_y, float pi_click) {
    float sig = sigma_y > 1.5f ? sigma_y : 1.5f;
    /* Vertical average (up + dn)/2 has variance 0.5*sig^2 -> diff variance = 1.5*sig^2 */
    float sig_diff = sig * 1.22474487f;
    float pi = pi_click * st->cfg.click_sens;
    if (pi < 1e-4f)
        pi = 1e-4f;
    if (pi > 0.45f)
        pi = 0.45f;

    const float inv_2sig2 = 0.5f / (sig_diff * sig_diff);
    const float norm_in = (1.0f - pi) / (2.50662827f * sig_diff);
    const float p_out = pi / 255.0f;

    for (int r = 0; r < 256; r++) {
        float p_in = norm_in * expf(-(float)(r * r) * inv_2sig2);
        float w = p_in / (p_in + p_out);
        int q = (int)lroundf(w * 255.0f);
        st->w_in_lut[r] = (uint8_t)(q > 255 ? 255 : (q < 0 ? 0 : q));
    }

    /* Noise-floor-compensated vertical agreement: only genuine edges > 2.0*sigma reduce cv */
    float noise_floor = 2.0f * sig;
    float tau = st->cfg.edge_tau > 1.0f ? st->cfg.edge_tau : 22.0f;
    for (int d = 0; d < 256; d++) {
        float excess = (float)d - noise_floor;
        float cv = (excess <= 0.0f) ? 1.0f : expf(-excess / tau);
        int q = (int)lroundf(cv * 255.0f);
        st->cv_lut[d] = (uint8_t)(q > 255 ? 255 : (q < 0 ? 0 : q));
    }
}

static int click_process(ap_module_t *self, ap_nv21_frame_t *frame, ap_frame_meta_t *meta) {
    click_map_state_t *st = (click_map_state_t *)self->state;
    const uint32_t w = frame->width;
    const uint32_t h = frame->height;
    const int sy = (st->cfg.stride_y > 0) ? st->cfg.stride_y : 3;
    const int sx = (st->cfg.stride_x > 1) ? st->cfg.stride_x : 8;

    if ((int)h <= 2 * sy || (int)w <= 2 * sx)
        return 0;

    build_luts(st, meta->sigma_y, meta->pi_click);

    for (uint32_t y = 0; y < h; y++) {
        memcpy(st->tmp_y + (size_t)y * w, frame->y + (size_t)y * frame->y_stride, w);
    }

    const uint32_t sp_q8 = (uint32_t)lroundf(st->cfg.spatial_lambda * 255.0f);
    uint32_t clicks = 0;

    for (uint32_t y = (uint32_t)sy; y + (uint32_t)sy < h; y++) {
        const uint8_t *src = st->tmp_y + (size_t)y * w;
        const uint8_t *up = st->tmp_y + (size_t)(y - (uint32_t)sy) * w;
        const uint8_t *dn = st->tmp_y + (size_t)(y + (uint32_t)sy) * w;
        uint8_t *dst = frame->y + (size_t)y * frame->y_stride;
        const uint8_t *mask = meta->osd_mask ? (meta->osd_mask + (size_t)y * w) : NULL;

        uint32_t x = (uint32_t)sx;
#ifdef __ARM_NEON
        if (!mask) {
            for (; x + 16 + (uint32_t)sx <= w; x += 16) {
                uint8x16_t vc = vld1q_u8(src + x);
                uint8x16_t vu = vld1q_u8(up + x);
                uint8x16_t vd = vld1q_u8(dn + x);
                uint8x16_t vl = vld1q_u8(src + x - sx);
                uint8x16_t vr = vld1q_u8(src + x + sx);

                uint8x16_t vsp = vrhaddq_u8(vu, vd);
                uint8x16_t vdv = vabdq_u8(vc, vsp);
                uint8x16_t vdh = vminq_u8(vabdq_u8(vc, vl), vabdq_u8(vc, vr));
                uint8x16_t vrclick = vminq_u8(vdv, vdh);
                uint8x16_t vud = vabdq_u8(vu, vd);

                uint8_t r_arr[16], ud_arr[16], c_arr[16], sp_arr[16], out_arr[16];
                vst1q_u8(r_arr, vrclick);
                vst1q_u8(ud_arr, vud);
                vst1q_u8(c_arr, vc);
                vst1q_u8(sp_arr, vsp);

                for (int k = 0; k < 16; k++) {
                    uint32_t cv = st->cv_lut[ud_arr[k]];
                    uint32_t w_in = (cv > 160u) ? st->w_in_lut[r_arr[k]] : 255u;
                    if (w_in < 128u)
                        clicks++;
                    int dv_k = abs((int)c_arr[k] - (int)sp_arr[k]);
                    uint32_t w_sp = (w_in < 128u) ? 255u
                                                  : ((dv_k < (int)(meta->sigma_y * 2.2f + 4.0f)) ? ((sp_q8 * cv) >> 8) : 0u);
                    uint32_t denom = w_in + w_sp;
                    out_arr[k] = (denom > 0)
                                     ? (uint8_t)((w_in * c_arr[k] + w_sp * sp_arr[k] + (denom >> 1)) / denom)
                                     : c_arr[k];
                }
                vst1q_u8(dst + x, vld1q_u8(out_arr));
            }
        }
#endif
        for (; x + (uint32_t)sx < w; x++) {
            if (mask && mask[x])
                continue;

            int yc = src[x];
            int yu = up[x];
            int yd = dn[x];
            int ysp = (yu + yd + 1) >> 1;

            int dv = abs(yc - ysp);
            int dl = abs(yc - src[x - sx]);
            int dr = abs(yc - src[x + sx]);
            int dh = dl < dr ? dl : dr;

            /* Click compactness gate: deviates both vertically AND from horizontal flanks at +/-sx */
            int r_raw = dv < dh ? dv : dh;
            uint32_t cv = st->cv_lut[abs(yu - yd)];

            /* Only classify as click when vertical neighbors agree (not across a horizontal step edge) */
            uint32_t w_in = (cv > 160u) ? st->w_in_lut[r_raw] : 255u;
            if (w_in < 128u)
                clicks++;

            /* Bilateral-gated spatial prior: full replacement on clicks; mild smoothing ONLY on small inlier residuals (preserves 1-line horizontal wires!) */
            uint32_t w_sp;
            if (w_in < 128u) {
                w_sp = 255u;
            } else if (dv < (int)(meta->sigma_y * 2.2f + 4.0f)) {
                w_sp = (sp_q8 * cv) >> 8;
            } else {
                w_sp = 0u;
            }
            uint32_t denom = w_in + w_sp;
            if (denom > 0) {
                dst[x] = (uint8_t)((w_in * (uint32_t)yc + w_sp * (uint32_t)ysp + (denom >> 1)) / denom);
            }
        }
    }

    meta->clicks_detected = clicks;
    return 0;
}

static const ap_module_ops_t g_click_ops = {
    .name = "click_map",
    .init = click_init,
    .reset = click_reset,
    .process = click_process,
    .destroy = click_destroy,
};

ap_module_t *ap_mod_click_map_create(const ap_click_map_cfg_t *cfg) {
    ap_module_t *mod = (ap_module_t *)calloc(1, sizeof(*mod));
    click_map_state_t *st = (click_map_state_t *)calloc(1, sizeof(*st));
    if (!mod || !st) {
        free(mod);
        free(st);
        return NULL;
    }
    if (cfg) {
        st->cfg = *cfg;
    } else {
        st->cfg.stride_y = 3;
        st->cfg.stride_x = 8;
        st->cfg.edge_tau = 22.0f;
        st->cfg.spatial_lambda = 0.14f;
        st->cfg.click_sens = 1.5f;
    }
    mod->ops = &g_click_ops;
    mod->state = st;
    mod->enabled = true;
    return mod;
}
