#pragma once

#include "sim_scene.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double psnr_y_db;
    double psnr_uv_db;
    double flat_var_y;
    double flat_var_uv;
    uint32_t click_outliers;
    double click_energy;
    double hwire_contrast_pct;
    double vwire_contrast_pct;
    double osd_ssim;
} sim_frame_metrics_t;

/* Evaluate comprehensive objective metrics against clean reference */
void sim_eval_metrics(const sim_buf_t *test, const sim_buf_t *ref, float click_thresh_lsb,
                      bool eval_wires_and_osd, sim_frame_metrics_t *out);

/* Evaluate 1-frame trailing ghost amplitude (% of step height) on SIM_SCENE_FAST_ROLL */
double sim_eval_fast_roll_ghost_pct(const sim_buf_t *test, const sim_buf_t *cur_ref,
                                    const sim_buf_t *prev_ref);

/* Dump NV21 frame to RGB24 PPM file for visual inspection & debugging */
int sim_dump_ppm(const char *path, const sim_buf_t *buf);

#ifdef __cplusplus
}
#endif
