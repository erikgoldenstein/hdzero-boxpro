#include "ap_modules.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

typedef struct {
    ap_mc_temporal_cfg_t cfg;
    uint32_t width;
    uint32_t height;
    uint32_t dw;
    uint32_t dh;

    bool has_prev;
    uint8_t prev_parity;
    uint8_t *prev_y;
    uint8_t *post_var;   /* Q2 posterior variance (0..63.75) */
    uint8_t *cur_dec;
    uint8_t *prev_dec;
    uint8_t *row_err;
    uint8_t *row_pred;
    uint8_t gate_lut[256]; /* Q8 temporal gate w_temp(e_coh) rebuilt once per frame */
} mc_temp_state_t;

static int mc_init(ap_module_t *self, uint32_t width, uint32_t height) {
    mc_temp_state_t *st = (mc_temp_state_t *)self->state;
    st->width = width;
    st->height = height;
    st->dw = width / 4;
    st->dh = height / 4;
    if (st->dw < AP_ME_GRID_W || st->dh < AP_ME_GRID_H)
        return -1;

    st->prev_y = (uint8_t *)malloc((size_t)width * height);
    st->post_var = (uint8_t *)malloc((size_t)width * height);
    st->cur_dec = (uint8_t *)malloc((size_t)st->dw * st->dh);
    st->prev_dec = (uint8_t *)malloc((size_t)st->dw * st->dh);
    st->row_err = (uint8_t *)malloc(width);
    st->row_pred = (uint8_t *)malloc(width);

    if (!st->prev_y || !st->post_var || !st->cur_dec || !st->prev_dec || !st->row_err || !st->row_pred) {
        free(st->prev_y);
        free(st->post_var);
        free(st->cur_dec);
        free(st->prev_dec);
        free(st->row_err);
        free(st->row_pred);
        st->prev_y = st->post_var = st->cur_dec = st->prev_dec = st->row_err = st->row_pred = NULL;
        return -1;
    }
    st->has_prev = false;
    return 0;
}

static void mc_reset(ap_module_t *self) {
    mc_temp_state_t *st = (mc_temp_state_t *)self->state;
    st->has_prev = false;
}

static void mc_destroy(ap_module_t *self) {
    if (!self)
        return;
    mc_temp_state_t *st = (mc_temp_state_t *)self->state;
    if (st) {
        free(st->prev_y);
        free(st->post_var);
        free(st->cur_dec);
        free(st->prev_dec);
        free(st->row_err);
        free(st->row_pred);
    }
    free(st);
    free(self);
}

static void decimate_4x4(const uint8_t *src, uint32_t stride, uint32_t dw, uint32_t dh, uint8_t *dst) {
    for (uint32_t dy = 0; dy < dh; dy++) {
        const uint8_t *r0 = src + (size_t)(dy * 4 + 0) * stride;
        const uint8_t *r1 = src + (size_t)(dy * 4 + 1) * stride;
        const uint8_t *r2 = src + (size_t)(dy * 4 + 2) * stride;
        const uint8_t *r3 = src + (size_t)(dy * 4 + 3) * stride;
        uint8_t *out = dst + (size_t)dy * dw;
        for (uint32_t dx = 0; dx < dw; dx++) {
            uint32_t x = dx * 4;
            uint32_t sum = r0[x] + r0[x + 1] + r0[x + 2] + r0[x + 3] +
                           r1[x] + r1[x + 1] + r1[x + 2] + r1[x + 3] +
                           r2[x] + r2[x + 1] + r2[x + 2] + r2[x + 3] +
                           r3[x] + r3[x + 1] + r3[x + 2] + r3[x + 3];
            out[dx] = (uint8_t)((sum + 8) >> 4);
        }
    }
}

static uint32_t block_sad_dec(const uint8_t *cur, const uint8_t *prev, uint32_t dw, uint32_t dh,
                              int bx, int by, int bw, int bh, int mvx, int mvy) {
    uint32_t sad = 0;
    for (int y = 0; y < bh; y++) {
        int cy = by + y;
        int py = cy - mvy;
        if (py < 0) py = 0;
        if (py >= (int)dh) py = (int)dh - 1;
        const uint8_t *cr = cur + (size_t)cy * dw + bx;
        const uint8_t *pr = prev + (size_t)py * dw;
        for (int x = 0; x < bw; x++) {
            int px = bx + x - mvx;
            if (px < 0) px = 0;
            if (px >= (int)dw) px = (int)dw - 1;
            sad += (uint32_t)abs((int)cr[x] - (int)pr[px]);
        }
    }
    return sad;
}

static void estimate_coarse_mv(const mc_temp_state_t *st, ap_frame_meta_t *meta) {
    const int bw = (int)st->dw / AP_ME_GRID_W;
    const int bh = (int)st->dh / AP_ME_GRID_H;
    int max_dec = st->cfg.search_range_px / 4;
    if (max_dec < 2) max_dec = 2;
    if (max_dec > 8) max_dec = 8;

    int8_t raw_x[AP_ME_GRID_H][AP_ME_GRID_W];
    int8_t raw_y[AP_ME_GRID_H][AP_ME_GRID_W];

    for (int gy = 0; gy < AP_ME_GRID_H; gy++) {
        int by = gy * bh;
        for (int gx = 0; gx < AP_ME_GRID_W; gx++) {
            int bx = gx * bw;
            int best_x = 0, best_y = 0;
            uint32_t best_sad = block_sad_dec(st->cur_dec, st->prev_dec, st->dw, st->dh, bx, by, bw, bh, 0, 0);

            for (int step = (max_dec >= 4 ? 4 : 2); step >= 1; step >>= 1) {
                int cx = best_x, cy = best_y;
                static const int dx_tab[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
                static const int dy_tab[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
                for (int d = 0; d < 8; d++) {
                    int nx = cx + dx_tab[d] * step;
                    int ny = cy + dy_tab[d] * step;
                    if (nx < -max_dec || nx > max_dec || ny < -max_dec || ny > max_dec)
                        continue;
                    uint32_t s = block_sad_dec(st->cur_dec, st->prev_dec, st->dw, st->dh, bx, by, bw, bh, nx, ny);
                    if (nx == 0 && ny == 0)
                        s = (s * 98) / 100;
                    if (s + (uint32_t)(bw * bh / 8) < best_sad) {
                        best_sad = s;
                        best_x = nx;
                        best_y = ny;
                    }
                }
            }
            raw_x[gy][gx] = (int8_t)(best_x * 4);
            raw_y[gy][gx] = (int8_t)(best_y * 4);
        }
    }

    for (int gy = 0; gy < AP_ME_GRID_H; gy++) {
        for (int gx = 0; gx < AP_ME_GRID_W; gx++) {
            int8_t vx[9], vy[9];
            int n = 0;
            for (int dy = -1; dy <= 1; dy++) {
                int ny = gy + dy;
                if (ny < 0) ny = 0;
                if (ny >= AP_ME_GRID_H) ny = AP_ME_GRID_H - 1;
                for (int dx = -1; dx <= 1; dx++) {
                    int nx = gx + dx;
                    if (nx < 0) nx = 0;
                    if (nx >= AP_ME_GRID_W) nx = AP_ME_GRID_W - 1;
                    vx[n] = raw_x[ny][nx];
                    vy[n] = raw_y[ny][nx];
                    n++;
                }
            }
            for (int i = 0; i < 9; i++) {
                for (int j = i + 1; j < 9; j++) {
                    if (vx[j] < vx[i]) { int8_t t = vx[i]; vx[i] = vx[j]; vx[j] = t; }
                    if (vy[j] < vy[i]) { int8_t t = vy[i]; vy[i] = vy[j]; vy[j] = t; }
                }
            }
            meta->mv_x[gy][gx] = vx[4];
            meta->mv_y[gy][gx] = vy[4];
        }
    }
    meta->mv_valid = true;
}

/* Precompute fixed-point Q8 Mahalanobis innovation gate LUT once per frame */
static void build_gate_lut(mc_temp_state_t *st, float obs_var) {
    float denom_v = obs_var * 1.35f + st->cfg.proc_noise_q0;
    float inv_tau = 1.0f / (st->cfg.tau_gate > 0.5f ? st->cfg.tau_gate : 4.5f);
    for (int e = 0; e < 256; e++) {
        float d2 = ((float)(e * e)) / denom_v;
        float ratio = d2 * inv_tau;
        float w = (ratio > 2.5f) ? 0.0f : (1.0f / (1.0f + ratio * ratio));
        int q = (int)lroundf(w * 255.0f);
        st->gate_lut[e] = (uint8_t)(q > 255 ? 255 : (q < 0 ? 0 : q));
    }
}

static int mc_process(ap_module_t *self, ap_nv21_frame_t *frame, ap_frame_meta_t *meta) {
    mc_temp_state_t *st = (mc_temp_state_t *)self->state;
    const uint32_t w = frame->width;
    const uint32_t h = frame->height;

    decimate_4x4(frame->y, frame->y_stride, st->dw, st->dh, st->cur_dec);

    float obs_var = meta->sigma_y * meta->sigma_y;
    if (obs_var < 2.25f)
        obs_var = 2.25f;

    if (!st->has_prev) {
        uint8_t init_p_q2 = (uint8_t)(obs_var * 4.0f > 255.0f ? 255 : lroundf(obs_var * 4.0f));
        for (uint32_t y = 0; y < h; y++) {
            memcpy(st->prev_y + (size_t)y * w, frame->y + (size_t)y * frame->y_stride, w);
        }
        memset(st->post_var, init_p_q2, (size_t)w * h);
        memcpy(st->prev_dec, st->cur_dec, (size_t)st->dw * st->dh);
        st->prev_parity = frame->field_parity;
        st->has_prev = true;
        return 0;
    }

    estimate_coarse_mv(st, meta);
    build_gate_lut(st, obs_var);

    /* Precompute interlaced odd/even vertical parity shift as fixed-point integer + Q8 frac */
    float bob_dy = 0.0f;
    if (st->cfg.enable_field_parity && frame->field_parity != st->prev_parity) {
        bob_dy = frame->field_parity ? st->cfg.field_bob_px : -st->cfg.field_bob_px;
    }
    int bob_i = (int)floorf(-bob_dy);
    uint32_t fy_q8 = (uint32_t)lroundf(((-bob_dy) - (float)bob_i) * 256.0f);
    uint32_t inv_fy_q8 = 256u - fy_q8;

    const uint32_t obs_var_q2 = (uint32_t)lroundf(obs_var * 4.0f);
    const uint32_t q0_q2 = (uint32_t)lroundf(st->cfg.proc_noise_q0 * 4.0f);
    const uint32_t pmin_q2 = (uint32_t)lroundf(st->cfg.min_post_var * 4.0f);
    const uint32_t blk_w = w / AP_ME_GRID_W;
    const uint32_t blk_h = h / AP_ME_GRID_H;

    for (uint32_t y = 0; y < h; y++) {
        uint32_t gy = y / blk_h;
        if (gy >= AP_ME_GRID_H) gy = AP_ME_GRID_H - 1;
        uint8_t *row_y = frame->y + (size_t)y * frame->y_stride;
        const uint8_t *mask = meta->osd_mask ? (meta->osd_mask + (size_t)y * w) : NULL;

        /* Pass A: integer bilinear warp per MV block (zero float in inner loop!) */
        for (uint32_t gx = 0; gx < AP_ME_GRID_W; gx++) {
            uint32_t x0 = gx * blk_w;
            uint32_t x1 = (gx + 1 == AP_ME_GRID_W) ? w : (x0 + blk_w);
            int mvx = meta->mv_x[gy][gx];
            int sy0 = (int)y - meta->mv_y[gy][gx] + bob_i;
            int sy1 = sy0 + 1;
            if (sy0 < 0) sy0 = 0;
            if (sy0 >= (int)h) sy0 = (int)h - 1;
            if (sy1 < 0) sy1 = 0;
            if (sy1 >= (int)h) sy1 = (int)h - 1;

            const uint8_t *pr0 = st->prev_y + (size_t)sy0 * w;
            const uint8_t *pr1 = st->prev_y + (size_t)sy1 * w;

            for (uint32_t x = x0; x < x1; x++) {
                int sx = (int)x - mvx;
                if (sx < 0) sx = 0;
                if (sx >= (int)w) sx = (int)w - 1;
                uint32_t pred = (pr0[sx] * inv_fy_q8 + pr1[sx] * fy_q8 + 128u) >> 8;
                st->row_pred[x] = (uint8_t)pred;
                int e = abs((int)row_y[x] - (int)pred);
                st->row_err[x] = (uint8_t)e;
            }
        }

        /* Pass B: integer 3x1 coherent innovation-gated Kalman update */
        uint8_t *pv_row = st->post_var + (size_t)y * w;
        for (uint32_t x = 0; x < w; x++) {
            if (mask && mask[x]) {
                pv_row[x] = 4;
                continue;
            }
            uint32_t xl = (x > 0) ? (x - 1) : 0;
            uint32_t xr = (x + 1 < w) ? (x + 1) : (w - 1);
            uint32_t e_coh = ((uint32_t)st->row_err[xl] + st->row_err[x] + st->row_err[xr] + 1u) / 3u;
            uint32_t w_temp = st->gate_lut[e_coh]; /* Q8 */

            if (w_temp == 0u) {
                /* Fast unmodeled motion -> reset posterior variance, zero ghosting */
                pv_row[x] = (uint8_t)(obs_var_q2 > 255u ? 255u : obs_var_q2);
                continue;
            }

            uint32_t p_pred = (uint32_t)pv_row[x] + q0_q2;
            /* Kalman gain: K_obs = p_pred / (p_pred + w_temp_scale * obs_var),
             * equivalent to precision-weighted posterior with w_temp in [0..255] */
            uint32_t w_obs = p_pred << 8;
            uint32_t w_prd = obs_var_q2 * w_temp;
            uint32_t denom = w_obs + w_prd;
            uint32_t x_hat = (w_obs * row_y[x] + w_prd * st->row_pred[x] + (denom >> 1)) / denom;
            row_y[x] = (uint8_t)x_hat;

            uint32_t p_new = (uint32_t)(((uint64_t)obs_var_q2 * (uint64_t)p_pred * 256ULL) / denom);
            if (p_new < pmin_q2) p_new = pmin_q2;
            if (p_new > 255u) p_new = 255u;
            pv_row[x] = (uint8_t)p_new;
        }
    }

    for (uint32_t y = 0; y < h; y++) {
        memcpy(st->prev_y + (size_t)y * w, frame->y + (size_t)y * frame->y_stride, w);
    }
    decimate_4x4(frame->y, frame->y_stride, st->dw, st->dh, st->prev_dec);
    st->prev_parity = frame->field_parity;
    return 0;
}

static const ap_module_ops_t g_mc_ops = {
    .name = "mc_temporal",
    .init = mc_init,
    .reset = mc_reset,
    .process = mc_process,
    .destroy = mc_destroy,
};

ap_module_t *ap_mod_mc_temporal_create(const ap_mc_temporal_cfg_t *cfg) {
    ap_module_t *mod = (ap_module_t *)calloc(1, sizeof(*mod));
    mc_temp_state_t *st = (mc_temp_state_t *)calloc(1, sizeof(*st));
    if (!mod || !st) {
        free(mod);
        free(st);
        return NULL;
    }
    if (cfg) {
        st->cfg = *cfg;
    } else {
        st->cfg.search_range_px = 24;
        st->cfg.tau_gate = 4.5f;
        st->cfg.proc_noise_q0 = 1.5f;
        st->cfg.min_post_var = 1.2f;
        st->cfg.field_bob_px = 1.25f;
        st->cfg.enable_field_parity = true;
    }
    mod->ops = &g_mc_ops;
    mod->state = st;
    mod->enabled = true;
    return mod;
}
