#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AP_MAX_MODULES    16
#define AP_ME_GRID_W      16
#define AP_ME_GRID_H      9

/* Uncompressed NV21 (Y + interleaved VU) frame view */
typedef struct {
    uint8_t *y;
    uint8_t *uv;
    uint32_t width;
    uint32_t height;
    uint32_t y_stride;
    uint32_t uv_stride;
    uint64_t pts_us;
    uint8_t field_parity; /* 0 = even field, 1 = odd field */
    uint8_t is_pal;       /* 0 = NTSC (60 Hz, 240->720), 1 = PAL (50 Hz, 288->720) */
} ap_nv21_frame_t;

/* Synchronized RF + TP2825 + FPGA telemetry snapshot */
typedef struct {
    uint64_t t_us;
    uint16_t gpadc0_raw;     /* 12-bit V536 GPADC0 code (0..4095) */
    uint8_t tp2825_status;   /* TP2825 reg 0x01 */
    uint8_t fpga_lat_status; /* FPGA reg 0x11 */
    uint8_t is_pal;
} ap_telemetry_t;

/* Calibrated noise-model parameters (fit from stepped RF sweep) */
typedef struct {
    float gpadc_floor;   /* ADC code at 0 dB CNR */
    float gpadc_per_db;  /* ADC codes per dB CNR */
    float sigma_y_floor; /* High-SNR luma noise floor (LSB) */
    float sigma_y_c1;    /* Exponential variance scale c1 */
    float sigma_y_alpha; /* Exponential decay rate alpha (1/dB) */
    float chroma_var_k;  /* Chroma/luma noise variance ratio kappa_C */
    float click_c2;      /* Rice click rate scale */
    float click_pi_max;  /* Upper cap on click prior pi_c */
} ap_noise_model_t;

/* Per-frame metadata shared & updated across Tier 2 pipeline modules */
typedef struct {
    float cnr_db;
    float fade_volatility_db;
    float sigma_y;
    float sigma_uv;
    float pi_click;
    bool hlock_ok;
    bool vloss;

    /* Optional OSD protection mask (width*height bytes, non-zero = OSD pixel) */
    const uint8_t *osd_mask;

    /* Coarse block motion field populated by motion-compensated temporal module */
    bool mv_valid;
    int8_t mv_x[AP_ME_GRID_H][AP_ME_GRID_W];
    int8_t mv_y[AP_ME_GRID_H][AP_ME_GRID_W];

    /* Diagnostic counters populated by modules */
    uint32_t clicks_detected;
    uint32_t lines_unslipped;
    float agc_gain_applied;
    float agc_offset_applied;
} ap_frame_meta_t;

typedef struct ap_module ap_module_t;

typedef struct {
    const char *name;
    int (*init)(ap_module_t *self, uint32_t width, uint32_t height);
    void (*reset)(ap_module_t *self);
    int (*process)(ap_module_t *self, ap_nv21_frame_t *frame, ap_frame_meta_t *meta);
    void (*destroy)(ap_module_t *self);
} ap_module_ops_t;

struct ap_module {
    const ap_module_ops_t *ops;
    void *state;
    bool enabled;
    bool initialized;
    uint64_t frames_processed;
    double last_ms;
    double max_ms;
    double total_ms;
};

typedef struct {
    ap_module_t *modules[AP_MAX_MODULES];
    size_t count;
    uint32_t width;
    uint32_t height;
    ap_noise_model_t noise_model;
} ap_pipeline_t;

/* Default physically calibrated noise model (BoxPro RTC6715 + TP2825 + FPGA) */
void ap_noise_model_default(ap_noise_model_t *m);

/* Derive per-frame sigma_y, sigma_uv, pi_click from CNR and noise model */
void ap_noise_model_eval(const ap_noise_model_t *m, float cnr_db, ap_frame_meta_t *meta);

/* Convert raw GPADC0 12-bit code to CNR proxy (dB) */
float ap_gpadc_to_cnr_db(const ap_noise_model_t *m, uint16_t raw);

/* Pipeline lifecycle & dynamic module management */
int ap_pipeline_init(ap_pipeline_t *pipe, uint32_t width, uint32_t height);
void ap_pipeline_destroy(ap_pipeline_t *pipe);
void ap_pipeline_reset(ap_pipeline_t *pipe);

int ap_pipeline_add(ap_pipeline_t *pipe, ap_module_t *mod);
int ap_pipeline_insert(ap_pipeline_t *pipe, size_t index, ap_module_t *mod);
ap_module_t *ap_pipeline_remove(ap_pipeline_t *pipe, const char *name);
ap_module_t *ap_pipeline_find(ap_pipeline_t *pipe, const char *name);
int ap_pipeline_set_enabled(ap_pipeline_t *pipe, const char *name, bool enabled);

int ap_pipeline_process(ap_pipeline_t *pipe, ap_nv21_frame_t *frame, ap_frame_meta_t *meta);

/* Module selection (Tier 1 live control + Tier 2 DVR post-processing) */
typedef struct {
    bool is_pal;
    /* Tier 1 (0 ms hardware control plane) */
    bool t1_format_guard;
    bool t1_chroma_rolloff;
    bool t1_peaking_coring;
    bool t1_contrast_headroom;
    bool t1_discrete_fsm;
    /* Tier 2 (V536 NV21 software modules, DVR recording only) */
    bool t2_agc_norm;
    bool t2_line_slip;
    bool t2_click_map;
    bool t2_mc_temporal;
    bool t2_chroma_map;
} ap_module_selection_t;

typedef struct {
    /* Live view always stays on the FPGA direct path: Tier 1 is I2C control
     * only and Tier 2 runs solely in the DVR record process, so the selection
     * never adds live glass-to-glass latency. */
    float added_live_ms;      /* Always 0 */
    uint32_t dvr_modules;     /* Number of enabled Tier 2 DVR modules */
    bool dvr_uses_cpu_path;   /* true = DVR leaves the VI->VENC hardware tunnel */
    bool subopt_mc_noclick;   /* True if MC Temporal is enabled without Click MAP */
} ap_selection_summary_t;

void ap_summarize_selection(const ap_module_selection_t *sel, ap_selection_summary_t *out);

/* Runtime CPU budget guard for the DVR Tier 2 path. Measured per-frame
 * pipeline time is tracked as an EMA; while it exceeds the frame budget the
 * most expensive still-enabled module is shed (mc_temporal, chroma_map,
 * click_map, line_slip, agc_norm) so recording degrades to fewer modules
 * instead of dropping frames. Shed modules stay off until re-init. */
typedef struct {
    float budget_ms;     /* Frame period * headroom (e.g. 0.75 * 1000 / fps) */
    float ema_ms;        /* EMA of measured pipeline time */
    uint32_t over_count; /* Consecutive over-budget frames */
    uint32_t shed_mask;  /* Bit i set = AP_LOAD_SHED_ORDER[i] shed */
} ap_load_guard_t;

void ap_load_guard_init(ap_load_guard_t *g, float budget_ms);
/* Feed one frame time; returns the name of a module it just shed, or NULL. */
const char *ap_load_guard_update(ap_load_guard_t *g, ap_pipeline_t *pipe, float frame_ms);
/* True unless the guard has shed this module. */
bool ap_load_guard_allows(const ap_load_guard_t *g, const char *name);

#ifdef __cplusplus
}
#endif
