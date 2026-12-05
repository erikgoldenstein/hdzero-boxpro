#pragma once

#include "analog_pipe.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Abstract hardware / simulator I2C + GPADC0 register interface */
typedef struct {
    void *ctx;
    int (*read_gpadc0)(void *ctx, uint16_t *out_raw);
    int (*read_tp2825)(void *ctx, uint8_t reg, uint8_t *out_val);
    int (*write_tp2825)(void *ctx, uint8_t reg, uint8_t val);
    int (*read_fpga)(void *ctx, uint8_t reg, uint8_t *out_val);
    int (*write_fpga)(void *ctx, uint8_t reg, uint8_t val);
} ap_reg_bus_t;

/* TP2825 register addresses (verified in src/driver/tp2825.c & hardware.c + NDA candidates) */
#define AP_TP2825_REG_STATUS    0x01 /* VDLOSS[7], HLOCK[6], SLOCK[5], VLOCK[3], NTSC[0] */
#define AP_TP2825_REG_CLAMP_AGC 0x05 /* Clamp / AFE / AGC timing (default 0x77) */
#define AP_TP2825_REG_RESET     0x06 /* NEVER write 0x80 during live flight! */
#define AP_TP2825_REG_BRIGHT    0x10 /* Brightness (default 0x10) */
#define AP_TP2825_REG_CONTRAST  0x11 /* Contrast (default 0x48) */
#define AP_TP2825_REG_SAT       0x12 /* Chroma saturation */
#define AP_TP2825_REG_PEAKING   0x14 /* Luma sharpness / peaking */
#define AP_TP2825_REG_CORING    0x15 /* Luma coring / LPF */
#define AP_TP2825_REG_EQ        0x25 /* EQ / peaking / comb (default 0x28) */
#define AP_TP2825_REG_HPLL_COMB 0x28 /* Candidate discrete H-PLL / comb mode (bench-verify) */

#define AP_FPGA_REG_LATENCY     0x11
#define AP_FPGA_REG_BRIGHT      0x85
#define AP_FPGA_REG_CONTRAST    0x86
#define AP_FPGA_REG_SAT         0x87

typedef enum {
    AP_T1_LOCKED_HIGH = 0,
    AP_T1_DEGRADED_FADE = 1,
    AP_T1_SURVIVAL_COAST = 2,
} ap_t1_state_t;

typedef struct {
    /* Individual feature toggles (modular add/remove) */
    bool enable_chroma_rolloff;
    bool enable_peaking_coring;
    bool enable_contrast_headroom;
    bool enable_discrete_fsm;
    bool enable_format_guard;
    bool use_fpga_sat_fallback; /* Use FPGA 0x87 instead of TP2825 0x12 if needed */
    bool manual_format_lock;    /* If true, never auto-switch PAL<->NTSC */

    /* User nominal settings */
    uint8_t nominal_sat;      /* Default 0x51 (TP2825) or 0x80 (FPGA) */
    uint8_t nominal_contrast; /* Default 0x48 */
    uint8_t nominal_peaking;  /* Default 0x80 */
    uint8_t min_peaking;      /* Default 0x20 */
    uint8_t max_coring;       /* Default 0x18 (capped to preserve thin edges) */

    /* Envelope & volatility time constants (ms) */
    float tau_down_ms; /* Fast attack: 35 ms */
    float tau_up_ms;   /* Slow release: 400 ms */
    float tau_vol_ms;  /* Multipath volatility: 150 ms */
    float tau_lock_ms; /* Lock integrity EMA: 200 ms */

    /* Feedforward scheduling bounds */
    float cnr_low_db;  /* 6.0 dB */
    float cnr_high_db; /* 15.0 dB */
    float vol_penalty; /* 1.5 */

    /* Quantization deadband & slew limiting */
    uint8_t reg_deadband;     /* Min LSB change before I2C write (2) */
    uint8_t reg_slew_max;     /* Max LSB step per control tick (4) */
    uint32_t write_min_dt_ms; /* Max continuous write rate (50 ms = 20 Hz) */

    /* Hysteretic FSM thresholds & dwell times */
    float enter_degraded_cnr;  /* 10.0 dB */
    float exit_degraded_cnr;   /* 12.5 dB */
    float enter_survival_cnr;  /* 6.5 dB */
    float exit_survival_cnr;   /* 8.5 dB */
    float enter_degraded_lock; /* 0.85 */
    float exit_degraded_lock;  /* 0.97 */
    float enter_survival_lock; /* 0.50 */
    float exit_survival_lock;  /* 0.80 */
    uint32_t dwell_up_ms;      /* 1000 ms */
    uint32_t dwell_down_ms;    /* 100 ms */

    /* Format guard parameters */
    float format_safe_cnr_db;   /* 11.0 dB */
    uint32_t format_hold_ms;    /* 2000 ms net opposite-format lock evidence */
    uint32_t format_weak_hold_ms; /* 6000 ms evidence when CNR < format_safe_cnr_db */
} ap_t1_config_t;

typedef struct {
    ap_t1_config_t cfg;
    ap_noise_model_t noise_model;

    /* Estimator states */
    bool initialized;
    uint64_t last_rssi_us;
    uint64_t last_ctrl_us;
    uint64_t last_write_us;
    float cnr_raw_db;
    float cnr_env_db;
    float fade_vol_db;
    float lock_integrity;
    uint8_t last_tp_status;

    /* Discrete FSM state */
    ap_t1_state_t state;
    uint64_t state_enter_us;
    bool survival_locked_out;
    float pre_survival_lock;
    uint64_t survival_check_us;

    /* Shadow registers (avoid redundant I2C writes & enforce slew/deadband) */
    uint8_t cur_sat;
    uint8_t cur_contrast;
    uint8_t cur_peaking;
    uint8_t cur_coring;
    uint8_t cur_clamp_agc;
    uint8_t cur_hpll_comb;
    bool shadow_valid;

    /* Format guard state */
    uint8_t current_is_pal;
    float fmt_evidence_ms; /* Net sustained opposite-format lock evidence */

    /* Telemetry & verification counters */
    uint32_t i2c_writes;
    uint32_t fsm_transitions;
    uint32_t fsm_up_transitions;
    uint32_t format_switches;
    uint32_t forbidden_reset_writes; /* Must always remain 0 */
} ap_t1_ctrl_t;

void ap_t1_config_default(ap_t1_config_t *cfg);
void ap_t1_init(ap_t1_ctrl_t *ctrl, const ap_t1_config_t *cfg, uint8_t initial_is_pal);
void ap_t1_reset(ap_t1_ctrl_t *ctrl, uint8_t initial_is_pal);

/* Fast RSSI tick (intended at 200 Hz / 5 ms via MMIO GPADC0) */
int ap_t1_tick_rssi(ap_t1_ctrl_t *ctrl, const ap_reg_bus_t *bus, uint64_t now_us);

/* Control + lock telemetry tick (intended at 50 Hz / 20 ms over I2C-2).
 * Returns 1 if a validated PAL<->NTSC format switch is requested, 0 otherwise, <0 on error. */
int ap_t1_tick_ctrl(ap_t1_ctrl_t *ctrl, const ap_reg_bus_t *bus, uint64_t now_us);

/* Populate Tier 2 metadata from current Tier 1 estimator state */
void ap_t1_fill_meta(const ap_t1_ctrl_t *ctrl, ap_frame_meta_t *meta);

#ifdef __cplusplus
}
#endif
