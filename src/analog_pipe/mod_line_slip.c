#include "ap_modules.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    ap_line_slip_cfg_t cfg;
    uint32_t width;
    uint8_t *scratch_row;
    uint16_t *edge_cols;
} line_slip_state_t;

static int slip_init(ap_module_t *self, uint32_t width, uint32_t height) {
    (void)height;
    line_slip_state_t *st = (line_slip_state_t *)self->state;
    st->width = width;
    st->scratch_row = (uint8_t *)malloc(width);
    st->edge_cols = (uint16_t *)malloc(width * sizeof(uint16_t));
    if (!st->scratch_row || !st->edge_cols) {
        free(st->scratch_row);
        free(st->edge_cols);
        st->scratch_row = NULL;
        st->edge_cols = NULL;
        return -1;
    }
    return 0;
}

static void slip_reset(ap_module_t *self) {
    (void)self;
}

static void slip_destroy(ap_module_t *self) {
    if (!self)
        return;
    line_slip_state_t *st = (line_slip_state_t *)self->state;
    if (st) {
        free(st->scratch_row);
        free(st->edge_cols);
    }
    free(st);
    free(self);
}

/* Evaluate 1D SAD strictly on high-horizontal-gradient reference columns (ignores flat-patch noise!) */
static uint32_t edge_cols_sad(const uint8_t *cur, const uint8_t *above, const uint8_t *below,
                              const uint16_t *cols, uint32_t n_cols, int dx) {
    uint32_t sad = 0;
    for (uint32_t i = 0; i < n_cols; i++) {
        int x = (int)cols[i];
        int ref = ((int)above[x] + (int)below[x] + 1) >> 1;
        int d = abs((int)cur[x + dx] - ref);
        if (d > 64)
            d = 64;
        sad += (uint32_t)d;
    }
    return sad;
}

static int slip_process(ap_module_t *self, ap_nv21_frame_t *frame, ap_frame_meta_t *meta) {
    line_slip_state_t *st = (line_slip_state_t *)self->state;
    const int sy = frame->is_pal ? 2 : 3;
    const int max_dx = st->cfg.max_shift_px;
    const int margin = max_dx + 6;
    if ((int)frame->width <= 2 * margin + 16 || (int)frame->height <= 2 * sy + 2)
        return 0;

    if (!st->cfg.force_always && meta->hlock_ok && meta->cnr_db > 15.0f)
        return 0;

    uint32_t unslipped = 0;

    for (int y = sy; y + sy < (int)frame->height; y += sy) {
        const uint8_t *above = frame->y + (size_t)(y - sy) * frame->y_stride;
        const uint8_t *cur = frame->y + (size_t)y * frame->y_stride;
        const uint8_t *below = frame->y + (size_t)(y + sy) * frame->y_stride;
        const uint8_t *mask = meta->osd_mask ? (meta->osd_mask + (size_t)y * frame->width) : NULL;

        /* Collect columns with strong horizontal gradient in vertically consistent reference rows */
        uint32_t n_cols = 0;
        for (uint32_t x = (uint32_t)margin; x + (uint32_t)margin < frame->width; x += 2) {
            if (mask && mask[x])
                continue;
            if (abs((int)above[x] - (int)below[x]) > 28)
                continue;
            int gx = abs((int)above[x + 3] - (int)above[x - 3]) +
                     abs((int)below[x + 3] - (int)below[x - 3]);
            if (gx >= 32) {
                st->edge_cols[n_cols++] = (uint16_t)x;
            }
        }
        if (n_cols < 12)
            continue;

        uint32_t sad0 = edge_cols_sad(cur, above, below, st->edge_cols, n_cols, 0);
        if ((float)sad0 / (float)n_cols < st->cfg.min_row_sad * 2.0f)
            continue;

        int best_dx = 0;
        uint32_t best_sad = sad0;
        for (int dx = -max_dx; dx <= max_dx; dx++) {
            if (dx == 0)
                continue;
            uint32_t s = edge_cols_sad(cur, above, below, st->edge_cols, n_cols, dx);
            if (s < best_sad) {
                best_sad = s;
                best_dx = dx;
            }
        }

        if (best_dx != 0 && (float)best_sad < st->cfg.sad_drop_ratio * (float)sad0) {
            /* Unimodal peak check */
            int cl = (best_dx - 2 >= -max_dx) ? (best_dx - 2) : best_dx;
            int cr = (best_dx + 2 <= max_dx) ? (best_dx + 2) : best_dx;
            uint32_t sl = edge_cols_sad(cur, above, below, st->edge_cols, n_cols, cl);
            uint32_t sr = edge_cols_sad(cur, above, below, st->edge_cols, n_cols, cr);
            bool sharp = (cl == best_dx || sl > (best_sad * 108) / 100) &&
                         (cr == best_dx || sr > (best_sad * 108) / 100);
            if (!sharp)
                continue;

            for (int r = 0; r < sy && (y + r) < (int)frame->height; r++) {
                uint8_t *dst = frame->y + (size_t)(y + r) * frame->y_stride;
                const uint8_t *rmask = meta->osd_mask ? (meta->osd_mask + (size_t)(y + r) * frame->width) : NULL;
                memcpy(st->scratch_row, dst, frame->width);
                for (uint32_t x = 0; x < frame->width; x++) {
                    if (rmask && rmask[x])
                        continue;
                    int sx = (int)x + best_dx;
                    if (sx < 0) sx = 0;
                    if (sx >= (int)frame->width) sx = (int)frame->width - 1;
                    dst[x] = st->scratch_row[sx];
                }
            }
            unslipped++;
        }
    }

    meta->lines_unslipped = unslipped;
    return 0;
}

static const ap_module_ops_t g_slip_ops = {
    .name = "line_slip",
    .init = slip_init,
    .reset = slip_reset,
    .process = slip_process,
    .destroy = slip_destroy,
};

ap_module_t *ap_mod_line_slip_create(const ap_line_slip_cfg_t *cfg) {
    ap_module_t *mod = (ap_module_t *)calloc(1, sizeof(*mod));
    line_slip_state_t *st = (line_slip_state_t *)calloc(1, sizeof(*st));
    if (!mod || !st) {
        free(mod);
        free(st);
        return NULL;
    }
    if (cfg) {
        st->cfg = *cfg;
    } else {
        st->cfg.max_shift_px = 8;
        st->cfg.sad_drop_ratio = 0.62f;
        st->cfg.min_row_sad = 5.0f;
        st->cfg.force_always = false;
    }
    mod->ops = &g_slip_ops;
    mod->state = st;
    mod->enabled = true;
    return mod;
}
