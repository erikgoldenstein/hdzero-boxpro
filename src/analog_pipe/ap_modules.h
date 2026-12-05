#pragma once

#include "analog_pipe.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Module 1: AGC / black-level pumping stabilizer */
typedef struct {
    float ema_alpha;      /* Long-term reference black/white tracking rate (default 0.03) */
    float max_gain_corr;  /* Max gain correction ratio (default 1.25) */
    float max_offset_lsb; /* Max black-level offset shift in LSB (default 24.0) */
} ap_agc_norm_cfg_t;

ap_module_t *ap_mod_agc_norm_create(const ap_agc_norm_cfg_t *cfg);

/* Module 2: H-sync / PLL scanline-slip corrector */
typedef struct {
    int max_shift_px;     /* Max horizontal shift search +/- px (default 8) */
    float sad_drop_ratio; /* Require shifted SAD < ratio * unshifted SAD (default 0.62) */
    float min_row_sad;    /* Ignore flat rows below this mean SAD (default 5.0) */
    bool force_always;    /* If false, runs full scan only when !hlock_ok or high CNR noise; still monitors row spikes */
} ap_line_slip_cfg_t;

ap_module_t *ap_mod_line_slip_create(const ap_line_slip_cfg_t *cfg);

/* Module 3: Heavy-tailed mixture Rice-click MAP rejector + scanline-anisotropic spatial prior */
typedef struct {
    int stride_y;         /* Vertical CVBS scanline stride at 720p (default 3; 0=auto) */
    int stride_x;         /* Horizontal compactness stride (default 6, > 3-5 px click width) */
    float edge_tau;       /* Vertical-neighbor agreement scale (default 22.0) */
    float spatial_lambda; /* Mild edge-preserving spatial prior weight for inliers (default 0.12) */
    float click_sens;     /* Multiplier on pi_click for LUT tuning (default 1.0) */
} ap_click_map_cfg_t;

ap_module_t *ap_mod_click_map_create(const ap_click_map_cfg_t *cfg);

/* Module 4: Innovation-gated motion-compensated recursive Kalman/MAP temporal filter */
typedef struct {
    int search_range_px;  /* Full-res search range +/- px (default 24) */
    float tau_gate;       /* Mahalanobis innovation gate threshold (default 4.5) */
    float proc_noise_q0;  /* Baseline temporal process variance Q0 (default 1.5) */
    float min_post_var;   /* Floor on posterior variance P_min (default 1.2) */
    float field_bob_px;   /* Interlaced odd/even vertical parity offset in 720p px (default 1.25) */
    bool enable_field_parity;
} ap_mc_temporal_cfg_t;

ap_module_t *ap_mod_mc_temporal_create(const ap_mc_temporal_cfg_t *cfg);

/* Module 5: Luma-guided chroma MAP denoiser + soft low-CNR desaturator */
typedef struct {
    float luma_edge_tau;   /* Luma gradient threshold protecting color edges (default 16.0) */
    float temporal_alpha;  /* Max chroma temporal weight when static (default 0.65) */
    float desat_low_db;    /* CNR below which chroma shrinks toward neutral 128 (default 6.0) */
    float desat_high_db;   /* CNR above which full chroma is kept (default 11.5) */
} ap_chroma_map_cfg_t;

ap_module_t *ap_mod_chroma_map_create(const ap_chroma_map_cfg_t *cfg);

#ifdef __cplusplus
}
#endif
