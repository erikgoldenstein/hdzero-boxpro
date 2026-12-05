#include "ap_modules.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    ap_agc_norm_cfg_t cfg;
    uint32_t frame_cnt;
    float ref_p10;
    float ref_p90;
    uint8_t lut[256];
} agc_norm_state_t;

static int agc_init(ap_module_t *self, uint32_t width, uint32_t height) {
    (void)width;
    (void)height;
    agc_norm_state_t *st = (agc_norm_state_t *)self->state;
    st->frame_cnt = 0;
    st->ref_p10 = 32.0f;
    st->ref_p90 = 216.0f;
    return 0;
}

static void agc_reset(ap_module_t *self) {
    agc_norm_state_t *st = (agc_norm_state_t *)self->state;
    st->frame_cnt = 0;
}

static void agc_destroy(ap_module_t *self) {
    if (!self)
        return;
    free(self->state);
    free(self);
}

static int agc_process(ap_module_t *self, ap_nv21_frame_t *frame, ap_frame_meta_t *meta) {
    agc_norm_state_t *st = (agc_norm_state_t *)self->state;
    uint32_t hist[256];
    memset(hist, 0, sizeof(hist));

    uint32_t total = 0;
    for (uint32_t y = 8; y + 8 < frame->height; y += 4) {
        const uint8_t *row = frame->y + (size_t)y * frame->y_stride;
        const uint8_t *mask = meta->osd_mask ? (meta->osd_mask + (size_t)y * frame->width) : NULL;
        for (uint32_t x = 16; x + 16 < frame->width; x += 4) {
            if (mask && mask[x])
                continue;
            hist[row[x]]++;
            total++;
        }
    }
    if (total < 64)
        return 0;

    uint32_t t10 = total / 10;
    uint32_t t90 = (total * 9) / 10;
    uint32_t acc = 0;
    float p10 = 16.0f, p90 = 235.0f;
    bool got10 = false;
    for (int i = 0; i < 256; i++) {
        acc += hist[i];
        if (!got10 && acc >= t10) {
            p10 = (float)i;
            got10 = true;
        }
        if (acc >= t90) {
            p90 = (float)i;
            break;
        }
    }

    if (st->frame_cnt == 0) {
        st->ref_p10 = p10;
        st->ref_p90 = p90;
        st->frame_cnt = 1;
        meta->agc_gain_applied = 1.0f;
        meta->agc_offset_applied = 0.0f;
        return 0;
    }

    /* Fast warm-up running average for first 12 frames, then slow EMA to reject fast AGC pumps */
    float a = st->cfg.ema_alpha;
    if (st->frame_cnt < 12) {
        float warm = 1.0f / (float)(st->frame_cnt + 1);
        if (warm > a)
            a = warm;
    }
    st->ref_p10 += a * (p10 - st->ref_p10);
    st->ref_p90 += a * (p90 - st->ref_p90);
    st->frame_cnt++;

    float cur_span = p90 - p10;
    float ref_span = st->ref_p90 - st->ref_p10;
    float gain = 1.0f;
    if (cur_span > 24.0f && ref_span > 24.0f) {
        gain = ref_span / cur_span;
        float min_g = 1.0f / st->cfg.max_gain_corr;
        if (gain < min_g)
            gain = min_g;
        if (gain > st->cfg.max_gain_corr)
            gain = st->cfg.max_gain_corr;
    }
    float offset = st->ref_p10 - gain * p10;
    if (offset < -st->cfg.max_offset_lsb)
        offset = -st->cfg.max_offset_lsb;
    if (offset > st->cfg.max_offset_lsb)
        offset = st->cfg.max_offset_lsb;

    if (fabsf(gain - 1.0f) < 0.015f && fabsf(offset) < 1.2f) {
        meta->agc_gain_applied = 1.0f;
        meta->agc_offset_applied = 0.0f;
        return 0;
    }

    for (int i = 0; i < 256; i++) {
        int v = (int)lroundf(gain * (float)i + offset);
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        st->lut[i] = (uint8_t)v;
    }

    for (uint32_t y = 0; y < frame->height; y++) {
        uint8_t *row = frame->y + (size_t)y * frame->y_stride;
        const uint8_t *mask = meta->osd_mask ? (meta->osd_mask + (size_t)y * frame->width) : NULL;
        if (!mask) {
            for (uint32_t x = 0; x < frame->width; x++) {
                row[x] = st->lut[row[x]];
            }
        } else {
            for (uint32_t x = 0; x < frame->width; x++) {
                if (!mask[x])
                    row[x] = st->lut[row[x]];
            }
        }
    }

    meta->agc_gain_applied = gain;
    meta->agc_offset_applied = offset;
    return 0;
}

static const ap_module_ops_t g_agc_ops = {
    .name = "agc_norm",
    .init = agc_init,
    .reset = agc_reset,
    .process = agc_process,
    .destroy = agc_destroy,
};

ap_module_t *ap_mod_agc_norm_create(const ap_agc_norm_cfg_t *cfg) {
    ap_module_t *mod = (ap_module_t *)calloc(1, sizeof(*mod));
    agc_norm_state_t *st = (agc_norm_state_t *)calloc(1, sizeof(*st));
    if (!mod || !st) {
        free(mod);
        free(st);
        return NULL;
    }
    if (cfg) {
        st->cfg = *cfg;
    } else {
        st->cfg.ema_alpha = 0.03f;
        st->cfg.max_gain_corr = 1.25f;
        st->cfg.max_offset_lsb = 24.0f;
    }
    mod->ops = &g_agc_ops;
    mod->state = st;
    mod->enabled = true;
    return mod;
}
