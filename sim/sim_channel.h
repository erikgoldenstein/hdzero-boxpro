#pragma once

#include "analog_pipe/ap_tier1_ctrl.h"
#include "sim_scene.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fault-injection controls for debugging individual & combined analog FPV impairments */
typedef struct {
    bool enable_fm_noise;
    bool enable_rice_clicks;
    bool enable_line_slips;
    bool enable_multipath_ghost;
    bool enable_yc_crosstalk;
    bool enable_agc_pumping;
    bool enable_field_bob;
    bool enable_noisy_status_bits;

    float ghost_strength; /* 0.0..0.35 */
    int ghost_delay_px;   /* CVBS pixels (e.g., 5 -> ~9 px at 720p) */
    float agc_pump_amp;   /* Gain/offset pump amplitude at low CNR (default 0.12) */
    float slip_prob_scale;/* Multiplier for H-sync slip probability */
} sim_impairments_t;

/* Virtual BoxPro RF -> RTC6715 -> TP2825 -> FPGA hardware plant */
typedef struct {
    ap_noise_model_t noise_model;
    sim_impairments_t imp;

    uint8_t tp2825_regs[256];
    uint8_t fpga_regs[256];
    uint8_t is_pal;

    /* Live RF state */
    float cnr_db;
    uint32_t rng_state;
    uint32_t frame_idx;
    float agc_phase;

    /* Diagnostics recorded by the virtual plant */
    uint32_t injected_clicks;
    uint32_t injected_slips;
    uint32_t tp_reset_glitches; /* Incremented if anyone writes 0x06=0x80 */

    /* Scratch CVBS-resolution field buffers (720 x 288 max) */
    uint8_t *cvbs_y;
    uint8_t *cvbs_uv;
} sim_plant_t;

/* Emulates stock hardware.c AV_in_detect() (AV_DET_SWITCH_CNT=1) to demonstrate blackout bug */
typedef struct {
    int det_last;
    int det_cnt;
    int av_pal;
    uint32_t blackout_count;
} sim_stock_av_det_t;

void sim_impairments_default(sim_impairments_t *imp);
int sim_plant_init(sim_plant_t *plant, uint8_t is_pal, uint32_t seed);
void sim_plant_destroy(sim_plant_t *plant);
ap_reg_bus_t sim_plant_bus(sim_plant_t *plant);

/* Advance plant RF state and update TP2825 status register 0x01 */
void sim_plant_set_cnr(sim_plant_t *plant, float cnr_db);

/* Pass clean 1280x720 scene through RF -> RTC6715 -> CVBS -> TP2825 -> FPGA -> NV21 */
void sim_plant_capture_frame(sim_plant_t *plant, const sim_buf_t *clean_scene,
                             sim_buf_t *out_nv21, uint8_t field_parity, bool apply_osd);

/* Step stock AV_in_detect() on TP2825 status register 0x01 */
void sim_stock_av_det_init(sim_stock_av_det_t *det, int initial_is_pal);
int sim_stock_av_det_step(sim_stock_av_det_t *det, uint8_t tp2825_status_0x01);

#ifdef __cplusplus
}
#endif
