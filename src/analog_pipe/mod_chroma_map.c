#include "ap_modules.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    ap_chroma_map_cfg_t cfg;
    uint32_t width;
    uint32_t height;
    bool has_prev;
    uint8_t *prev_uv;
    uint8_t *tmp_uv;
    uint8_t edge_lut[256];
} chroma_map_state_t;

static int chroma_init(ap_module_t *self, uint32_t width, uint32_t height) {
    chroma_map_state_t *st = (chroma_map_state_t *)self->state;
    st->width = width;
    st->height = height;
    size_t uv_bytes = (size_t)width * (height / 2);
    st->prev_uv = (uint8_t *)malloc(uv_bytes);
    st->tmp_uv = (uint8_t *)malloc(uv_bytes);
    if (!st->prev_uv || !st->tmp_uv) {
        free(st->prev_uv);
        free(st->tmp_uv);
        st->prev_uv = st->tmp_uv = NULL;
        return -1;
    }
    st->has_prev = false;
    float tau = st->cfg.luma_edge_tau > 1.0f ? st->cfg.luma_edge_tau : 16.0f;
    for (int d = 0; d < 256; d++) {
        float w = expf(-(float)d / tau);
        st->edge_lut[d] = (uint8_t)lroundf(w * 255.0f);
    }
    return 0;
}

static void chroma_reset(ap_module_t *self) {
    chroma_map_state_t *st = (chroma_map_state_t *)self->state;
    st->has_prev = false;
}

static void chroma_destroy(ap_module_t *self) {
    if (!self)
        return;
    chroma_map_state_t *st = (chroma_map_state_t *)self->state;
    if (st) {
        free(st->prev_uv);
        free(st->tmp_uv);
    }
    free(st);
    free(self);
}

static float smoothstep_c(float x) {
    if (x <= 0.0f) return 0.0f;
    if (x >= 1.0f) return 1.0f;
    return x * x * (3.0f - 2.0f * x);
}

static int chroma_process(ap_module_t *self, ap_nv21_frame_t *frame, ap_frame_meta_t *meta) {
    chroma_map_state_t *st = (chroma_map_state_t *)self->state;
    const uint32_t w = frame->width;
    const uint32_t ch = frame->height / 2;
    const uint32_t cw = w / 2;
    if (!frame->uv || cw < 4 || ch < 4)
        return 0;

    for (uint32_t cy = 0; cy < ch; cy++) {
        memcpy(st->tmp_uv + (size_t)cy * w, frame->uv + (size_t)cy * frame->uv_stride, w);
    }

    /* Smooth low-CNR desaturation factor (shrinks chroma confetti toward neutral 128) */
    float desat = smoothstep_c((meta->cnr_db - st->cfg.desat_low_db) /
                               (st->cfg.desat_high_db - st->cfg.desat_low_db));
    /* Spatial smoothing strength increases with sigma_uv */
    float sp_strength = meta->sigma_uv / (meta->sigma_uv + 8.0f);
    uint32_t sp_scale = (uint32_t)lroundf(sp_strength * 255.0f);
    float sig_c2 = meta->sigma_uv * meta->sigma_uv;
    if (sig_c2 < 4.0f)
        sig_c2 = 4.0f;

    const uint32_t blk_w = cw / AP_ME_GRID_W;
    const uint32_t blk_h = ch / AP_ME_GRID_H;

    for (uint32_t cy = 0; cy < ch; cy++) {
        const uint8_t *y_row = frame->y + (size_t)(cy * 2) * frame->y_stride;
        const uint8_t *uv_c = st->tmp_uv + (size_t)cy * w;
        const uint8_t *uv_u = st->tmp_uv + (size_t)(cy > 0 ? cy - 1 : 0) * w;
        const uint8_t *uv_d = st->tmp_uv + (size_t)(cy + 1 < ch ? cy + 1 : ch - 1) * w;
        const uint8_t *y_u = frame->y + (size_t)((cy > 0 ? cy - 1 : 0) * 2) * frame->y_stride;
        const uint8_t *y_d = frame->y + (size_t)((cy + 1 < ch ? cy + 1 : ch - 1) * 2) * frame->y_stride;
        uint8_t *dst = frame->uv + (size_t)cy * frame->uv_stride;

        uint32_t gy = (blk_h > 0) ? (cy / blk_h) : 0;
        if (gy >= AP_ME_GRID_H)
            gy = AP_ME_GRID_H - 1;

        for (uint32_t cx = 0; cx < cw; cx++) {
            uint32_t x2 = cx * 2;
            int yc = y_row[x2];
            uint32_t cxl = (cx > 0) ? (cx - 1) : 0;
            uint32_t cxr = (cx + 1 < cw) ? (cx + 1) : (cw - 1);

            /* Luma-guided cross-bilateral weights prevent color bleed across object edges */
            uint32_t wl = ((uint32_t)st->edge_lut[abs(yc - y_row[cxl * 2])] * sp_scale) >> 8;
            uint32_t wr = ((uint32_t)st->edge_lut[abs(yc - y_row[cxr * 2])] * sp_scale) >> 8;
            uint32_t wu = ((uint32_t)st->edge_lut[abs(yc - y_u[x2])] * sp_scale) >> 8;
            uint32_t wd = ((uint32_t)st->edge_lut[abs(yc - y_d[x2])] * sp_scale) >> 8;
            uint32_t wc = 255u;
            uint32_t wsum = wc + wl + wr + wu + wd;

            int v_sp = (int)((wc * uv_c[x2] + wl * uv_c[cxl * 2] + wr * uv_c[cxr * 2] +
                              wu * uv_u[x2] + wd * uv_d[x2] + (wsum >> 1)) / wsum);
            int u_sp = (int)((wc * uv_c[x2 + 1] + wl * uv_c[cxl * 2 + 1] + wr * uv_c[cxr * 2 + 1] +
                              wu * uv_u[x2 + 1] + wd * uv_d[x2 + 1] + (wsum >> 1)) / wsum);

            /* Innovation-gated MC temporal blend reusing luma MVs */
            if (st->has_prev) {
                uint32_t gx = (blk_w > 0) ? (cx / blk_w) : 0;
                if (gx >= AP_ME_GRID_W)
                    gx = AP_ME_GRID_W - 1;
                int mvx = meta->mv_valid ? (meta->mv_x[gy][gx] / 2) : 0;
                int mvy = meta->mv_valid ? (meta->mv_y[gy][gx] / 2) : 0;
                int px = (int)cx - mvx;
                int py = (int)cy - mvy;
                if (px < 0) px = 0;
                if (px >= (int)cw) px = (int)cw - 1;
                if (py < 0) py = 0;
                if (py >= (int)ch) py = (int)ch - 1;

                int pv = st->prev_uv[(size_t)py * w + (uint32_t)px * 2];
                int pu = st->prev_uv[(size_t)py * w + (uint32_t)px * 2 + 1];
                float dv = (float)(v_sp - pv);
                float du = (float)(u_sp - pu);
                float d2 = (dv * dv + du * du) / (2.0f * sig_c2);
                float wt = st->cfg.temporal_alpha / (1.0f + d2 * d2 * 0.25f);
                v_sp = (int)lroundf((1.0f - wt) * (float)v_sp + wt * (float)pv);
                u_sp = (int)lroundf((1.0f - wt) * (float)u_sp + wt * (float)pu);
            }

            /* Soft low-CNR desaturation toward neutral 128 */
            int v_out = 128 + (int)lroundf((float)(v_sp - 128) * desat);
            int u_out = 128 + (int)lroundf((float)(u_sp - 128) * desat);
            if (v_out < 0) v_out = 0;
            if (v_out > 255) v_out = 255;
            if (u_out < 0) u_out = 0;
            if (u_out > 255) u_out = 255;
            dst[x2] = (uint8_t)v_out;
            dst[x2 + 1] = (uint8_t)u_out;
        }
    }

    for (uint32_t cy = 0; cy < ch; cy++) {
        memcpy(st->prev_uv + (size_t)cy * w, frame->uv + (size_t)cy * frame->uv_stride, w);
    }
    st->has_prev = true;
    return 0;
}

static const ap_module_ops_t g_chroma_ops = {
    .name = "chroma_map",
    .init = chroma_init,
    .reset = chroma_reset,
    .process = chroma_process,
    .destroy = chroma_destroy,
};

ap_module_t *ap_mod_chroma_map_create(const ap_chroma_map_cfg_t *cfg) {
    ap_module_t *mod = (ap_module_t *)calloc(1, sizeof(*mod));
    chroma_map_state_t *st = (chroma_map_state_t *)calloc(1, sizeof(*st));
    if (!mod || !st) {
        free(mod);
        free(st);
        return NULL;
    }
    if (cfg) {
        st->cfg = *cfg;
    } else {
        st->cfg.luma_edge_tau = 16.0f;
        st->cfg.temporal_alpha = 0.65f;
        st->cfg.desat_low_db = 6.0f;
        st->cfg.desat_high_db = 11.5f;
    }
    mod->ops = &g_chroma_ops;
    mod->state = st;
    mod->enabled = true;
    return mod;
}
