#include "sim_scene.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

int sim_buf_alloc(sim_buf_t *buf, uint32_t width, uint32_t height) {
    memset(buf, 0, sizeof(*buf));
    buf->width = width;
    buf->height = height;
    size_t y_sz = (size_t)width * height;
    size_t uv_sz = (size_t)width * (height / 2);
    buf->y = (uint8_t *)calloc(1, y_sz);
    buf->uv = (uint8_t *)calloc(1, uv_sz);
    buf->osd_mask = (uint8_t *)calloc(1, y_sz);
    buf->osd_y = (uint8_t *)calloc(1, y_sz);
    buf->osd_uv = (uint8_t *)calloc(1, uv_sz);
    if (!buf->y || !buf->uv || !buf->osd_mask || !buf->osd_y || !buf->osd_uv) {
        sim_buf_free(buf);
        return -1;
    }
    memset(buf->uv, 128, uv_sz);
    memset(buf->osd_uv, 128, uv_sz);
    return 0;
}

void sim_buf_free(sim_buf_t *buf) {
    if (!buf)
        return;
    free(buf->y);
    free(buf->uv);
    free(buf->osd_mask);
    free(buf->osd_y);
    free(buf->osd_uv);
    memset(buf, 0, sizeof(*buf));
}

ap_nv21_frame_t sim_buf_view(sim_buf_t *buf, uint64_t pts_us, uint8_t field_parity, uint8_t is_pal) {
    ap_nv21_frame_t f;
    f.y = buf->y;
    f.uv = buf->uv;
    f.width = buf->width;
    f.height = buf->height;
    f.y_stride = buf->width;
    f.uv_stride = buf->width;
    f.pts_us = pts_us;
    f.field_parity = field_parity;
    f.is_pal = is_pal;
    return f;
}

static void draw_rect_y(uint8_t *y, uint32_t w, uint32_t h, uint32_t x0, uint32_t y0, uint32_t rw, uint32_t rh, uint8_t val) {
    for (uint32_t r = y0; r < y0 + rh && r < h; r++) {
        uint8_t *row = y + (size_t)r * w;
        for (uint32_t c = x0; c < x0 + rw && c < w; c++) {
            row[c] = val;
        }
    }
}

static void draw_rect_uv(uint8_t *uv, uint32_t w, uint32_t h, uint32_t x0, uint32_t y0, uint32_t rw, uint32_t rh, uint8_t v_val, uint8_t u_val) {
    uint32_t ch = h / 2;
    for (uint32_t r = y0 / 2; r < (y0 + rh) / 2 && r < ch; r++) {
        uint8_t *row = uv + (size_t)r * w;
        for (uint32_t c = (x0 & ~1u); c + 1 < x0 + rw && c + 1 < w; c += 2) {
            row[c] = v_val;
            row[c + 1] = u_val;
        }
    }
}

static void draw_osd_overlay(sim_buf_t *dst) {
    uint32_t w = dst->width, h = dst->height;
    memset(dst->osd_mask, 0, (size_t)w * h);
    memset(dst->osd_y, 0, (size_t)w * h);
    memset(dst->osd_uv, 128, (size_t)w * (h / 2));

    /* Crisp 1-px & 2-px OSD box + artificial horizon ticks + synthetic digits in SIM_ROI_OSD */
    uint32_t x0 = SIM_ROI_OSD_X0, y0 = SIM_ROI_OSD_Y0;
    uint32_t rw = SIM_ROI_OSD_W, rh = SIM_ROI_OSD_H;

    for (uint32_t x = x0; x < x0 + rw && x < w; x++) {
        /* 2-px top/bottom border */
        for (uint32_t t = 0; t < 2; t++) {
            dst->osd_mask[(size_t)(y0 + t) * w + x] = 1;
            dst->osd_y[(size_t)(y0 + t) * w + x] = 245;
            dst->osd_mask[(size_t)(y0 + rh - 1 - t) * w + x] = 1;
            dst->osd_y[(size_t)(y0 + rh - 1 - t) * w + x] = 245;
        }
    }
    for (uint32_t y = y0; y < y0 + rh && y < h; y++) {
        for (uint32_t t = 0; t < 2; t++) {
            dst->osd_mask[(size_t)y * w + (x0 + t)] = 1;
            dst->osd_y[(size_t)y * w + (x0 + t)] = 245;
            dst->osd_mask[(size_t)y * w + (x0 + rw - 1 - t)] = 1;
            dst->osd_y[(size_t)y * w + (x0 + rw - 1 - t)] = 245;
        }
    }

    /* 1-px crisp glyph strokes ("14.8V" block strokes) inside OSD ROI */
    for (int g = 0; g < 5; g++) {
        uint32_t gx = x0 + 24 + (uint32_t)g * 42;
        uint32_t gy = y0 + 28;
        for (uint32_t dy = 0; dy < 54; dy++) {
            dst->osd_mask[(size_t)(gy + dy) * w + gx] = 1;
            dst->osd_y[(size_t)(gy + dy) * w + gx] = 250;
            if (g % 2 == 0) {
                dst->osd_mask[(size_t)(gy + dy) * w + gx + 20] = 1;
                dst->osd_y[(size_t)(gy + dy) * w + gx + 20] = 250;
            }
        }
        for (uint32_t dx = 0; dx <= 20; dx++) {
            dst->osd_mask[(size_t)gy * w + gx + dx] = 1;
            dst->osd_y[(size_t)gy * w + gx + dx] = 250;
            dst->osd_mask[(size_t)(gy + 27) * w + gx + dx] = 1;
            dst->osd_y[(size_t)(gy + 27) * w + gx + dx] = 250;
            dst->osd_mask[(size_t)(gy + 53) * w + gx + dx] = 1;
            dst->osd_y[(size_t)(gy + 53) * w + gx + dx] = 250;
        }
    }
}

void sim_scene_render(sim_buf_t *dst, sim_scene_type_t type, uint32_t frame_idx, bool with_osd) {
    uint32_t w = dst->width, h = dst->height;
    memset(dst->y, 40, (size_t)w * h);
    memset(dst->uv, 128, (size_t)w * (h / 2));

    if (type == SIM_SCENE_WIRE_CHART) {
        /* 1. Flat mid-gray patch (50% IRE = 128) for noise-variance measurement */
        draw_rect_y(dst->y, w, h, SIM_ROI_FLAT_X0, SIM_ROI_FLAT_Y0, SIM_ROI_FLAT_W, SIM_ROI_FLAT_H, 128);
        /* 20% and 80% IRE patches for AGC/black-level reference */
        draw_rect_y(dst->y, w, h, 360, 80, 140, 180, 56);
        draw_rect_y(dst->y, w, h, 520, 80, 140, 180, 204);

        /* 2. Dark background + 1-CVBS-line-thick (3-row) horizontal powerline */
        draw_rect_y(dst->y, w, h, SIM_ROI_HWIRE_X0 - 20, SIM_ROI_HWIRE_Y - 60,
                    (SIM_ROI_HWIRE_X1 - SIM_ROI_HWIRE_X0) + 40, 120, 32);
        draw_rect_y(dst->y, w, h, SIM_ROI_HWIRE_X0, SIM_ROI_HWIRE_Y,
                    SIM_ROI_HWIRE_X1 - SIM_ROI_HWIRE_X0, 3, 224);

        /* 3. Dark background + thin 2-CVBS-px (4-px at 720p) vertical wire */
        draw_rect_y(dst->y, w, h, SIM_ROI_VWIRE_X - 50, SIM_ROI_VWIRE_Y0 - 20,
                    100, (SIM_ROI_VWIRE_Y1 - SIM_ROI_VWIRE_Y0) + 40, 32);
        draw_rect_y(dst->y, w, h, SIM_ROI_VWIRE_X, SIM_ROI_VWIRE_Y0,
                    4, SIM_ROI_VWIRE_Y1 - SIM_ROI_VWIRE_Y0, 224);

        /* 4. SMPTE-like color bars on lower half */
        static const uint8_t bar_y[6] = {180, 145, 110, 165, 95, 75};
        static const uint8_t bar_v[6] = {140, 210, 60, 110, 195, 80};
        static const uint8_t bar_u[6] = {60, 95, 195, 175, 145, 205};
        for (int b = 0; b < 6; b++) {
            uint32_t bx = 80 + (uint32_t)b * 180;
            draw_rect_y(dst->y, w, h, bx, 520, 170, 150, bar_y[b]);
            draw_rect_uv(dst->uv, w, h, bx, 520, 170, 150, bar_v[b], bar_u[b]);
        }

        /* 5. Diagonal contrast ramp in middle-right */
        for (uint32_t y = 260; y < 480; y++) {
            uint8_t *row = dst->y + (size_t)y * w;
            for (uint32_t x = 900; x < 1180; x++) {
                row[x] = (((int)x - 900) > ((int)y - 260)) ? 196 : 48;
            }
        }
    } else if (type == SIM_SCENE_SMOOTH_PAN) {
        /* Smoothly panning landscape (4 px/frame) with textured ground, sky, posts, and horizon */
        int pan = (int)(frame_idx * 4);
        for (uint32_t y = 0; y < h; y++) {
            uint8_t *row = dst->y + (size_t)y * w;
            for (uint32_t x = 0; x < w; x++) {
                int wx = (int)x + pan;
                if (y < h / 2) {
                    /* Sky gradient + soft clouds */
                    int v = 160 + (int)(20.0f * sinf((float)wx * 0.015f) * cosf((float)y * 0.02f));
                    row[x] = (uint8_t)(v < 20 ? 20 : (v > 235 ? 235 : v));
                } else {
                    /* Ground with periodic vertical posts/trees */
                    int base = 78 + (int)(25.0f * sinf((float)wx * 0.03f) * sinf((float)y * 0.04f));
                    int post = ((wx % 160) + 160) % 160;
                    if (post < 18 && y < h / 2 + 180)
                        base = 34;
                    else if (post >= 76 && post < 80)
                        base = 210; /* Thin bright pole */
                    row[x] = (uint8_t)(base < 20 ? 20 : (base > 235 ? 235 : base));
                }
            }
        }
        /* Subtle sky blue / ground green chroma */
        draw_rect_uv(dst->uv, w, h, 0, 0, w, h / 2, 112, 152);
        draw_rect_uv(dst->uv, w, h, 0, h / 2, w, h / 2, 116, 112);
    } else if (type == SIM_SCENE_FAST_ROLL) {
        /* High-contrast vertical bars translating at 20 px/frame (~850 deg/s FPV roll) */
        int shift = (int)(frame_idx * 20);
        for (uint32_t y = 0; y < h; y++) {
            uint8_t *row = dst->y + (size_t)y * w;
            for (uint32_t x = 0; x < w; x++) {
                int wx = ((int)x - shift) % 240;
                if (wx < 0)
                    wx += 240;
                row[x] = (wx < 90) ? 220 : 36;
            }
        }
        memset(dst->uv, 128, (size_t)w * (h / 2));
    }

    if (with_osd) {
        draw_osd_overlay(dst);
    } else {
        memset(dst->osd_mask, 0, (size_t)w * h);
    }
}

void sim_scene_apply_osd(ap_nv21_frame_t *frame, const sim_buf_t *ref) {
    if (!frame || !ref || !ref->osd_mask)
        return;
    for (uint32_t y = 0; y < frame->height; y++) {
        uint8_t *dst = frame->y + (size_t)y * frame->y_stride;
        const uint8_t *m = ref->osd_mask + (size_t)y * ref->width;
        const uint8_t *oy = ref->osd_y + (size_t)y * ref->width;
        for (uint32_t x = 0; x < frame->width; x++) {
            if (m[x])
                dst[x] = oy[x];
        }
    }
}
