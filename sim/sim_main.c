#include "analog_pipe/analog_pipe.h"
#include "analog_pipe/ap_modules.h"
#include "analog_pipe/ap_tier1_ctrl.h"
#include "sim_channel.h"
#include "sim_metrics.h"
#include "sim_scene.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define SIM_W 1280
#define SIM_H 720

static int g_failures = 0;

static void check_cond(const char *label, bool pass) {
    printf("  [%s] %s\n", pass ? "PASS" : "FAIL", label);
    if (!pass)
        g_failures++;
}

/* Suite 1: Verify runtime module add / insert / remove / bypass / bit-exact passthrough */
static void test_suite_1_modular_api(void) {
    printf("\n=== Suite 1: Dynamic Pipeline Add/Remove/Bypass Verification ===\n");
    ap_pipeline_t pipe;
    ap_pipeline_init(&pipe, SIM_W, SIM_H);

    ap_module_t *m_agc = ap_mod_agc_norm_create(NULL);
    ap_module_t *m_slip = ap_mod_line_slip_create(NULL);
    ap_module_t *m_click = ap_mod_click_map_create(NULL);
    ap_module_t *m_mc = ap_mod_mc_temporal_create(NULL);
    ap_module_t *m_chroma = ap_mod_chroma_map_create(NULL);

    check_cond("Add 4 modules sequentially",
               ap_pipeline_add(&pipe, m_agc) == 0 &&
               ap_pipeline_add(&pipe, m_click) == 0 &&
               ap_pipeline_add(&pipe, m_mc) == 0 &&
               ap_pipeline_add(&pipe, m_chroma) == 0 &&
               pipe.count == 4);

    check_cond("Insert line_slip at index 1",
               ap_pipeline_insert(&pipe, 1, m_slip) == 0 &&
               pipe.count == 5 &&
               strcmp(pipe.modules[1]->ops->name, "line_slip") == 0);

    /* Bypass all modules -> frame must be bit-exact unchanged */
    sim_buf_t a, b;
    sim_buf_alloc(&a, SIM_W, SIM_H);
    sim_buf_alloc(&b, SIM_W, SIM_H);
    sim_scene_render(&a, SIM_SCENE_WIRE_CHART, 0, true);
    memcpy(b.y, a.y, (size_t)SIM_W * SIM_H);
    memcpy(b.uv, a.uv, (size_t)SIM_W * (SIM_H / 2));

    const char *names[5] = {"agc_norm", "line_slip", "click_map", "mc_temporal", "chroma_map"};
    for (int i = 0; i < 5; i++)
        ap_pipeline_set_enabled(&pipe, names[i], false);

    ap_nv21_frame_t view = sim_buf_view(&b, 0, 0, 0);
    ap_frame_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    ap_noise_model_eval(&pipe.noise_model, 9.0f, &meta);
    ap_pipeline_process(&pipe, &view, &meta);

    check_cond("All-bypassed pipeline is bit-exact passthrough",
               memcmp(a.y, b.y, (size_t)SIM_W * SIM_H) == 0 &&
               memcmp(a.uv, b.uv, (size_t)SIM_W * (SIM_H / 2)) == 0);

    ap_module_t *removed = ap_pipeline_remove(&pipe, "click_map");
    check_cond("Remove click_map at runtime",
               removed == m_click && pipe.count == 4 && ap_pipeline_find(&pipe, "click_map") == NULL);
    removed->ops->destroy(removed);

    /* Verify selection summary: live view never pays latency (FPGA direct);
     * Tier 2 only moves DVR onto the CPU path. */
    ap_module_selection_t sel_race = {
        .is_pal = false,
        .t1_format_guard = true, .t1_chroma_rolloff = true, .t1_peaking_coring = true,
        .t1_contrast_headroom = true, .t1_discrete_fsm = true,
    };
    ap_module_selection_t sel_pretty = sel_race;
    sel_pretty.t2_agc_norm = sel_pretty.t2_line_slip = sel_pretty.t2_click_map =
        sel_pretty.t2_mc_temporal = sel_pretty.t2_chroma_map = true;
    ap_module_selection_t sel_subopt = sel_race;
    sel_subopt.t2_mc_temporal = true;

    ap_selection_summary_t est_race, est_pretty, est_subopt;
    ap_summarize_selection(&sel_race, &est_race);
    ap_summarize_selection(&sel_pretty, &est_pretty);
    ap_summarize_selection(&sel_subopt, &est_subopt);
    check_cond("Selection summary: live +0 ms always, Race DVR hw, Pretty DVR 5 modules on CPU, subopt flagged",
               est_race.added_live_ms == 0.0f && !est_race.dvr_uses_cpu_path &&
               est_pretty.added_live_ms == 0.0f && est_pretty.dvr_uses_cpu_path && est_pretty.dvr_modules == 5 &&
               est_subopt.subopt_mc_noclick);

    sim_buf_free(&a);
    sim_buf_free(&b);
    ap_pipeline_destroy(&pipe);
}

/* Suite 2: Tier 1 stability, anti-chatter, dwell-time & PAL/NTSC blackout immunity */
static void test_suite_2_tier1_control(void) {
    printf("\n=== Suite 2: Tier 1 Control Stability, Anti-Chatter & Blackout Immunity ===\n");
    sim_plant_t plant;
    sim_plant_init(&plant, 0 /* NTSC */, 0xA5A50001u);
    ap_reg_bus_t bus = sim_plant_bus(&plant);

    ap_t1_ctrl_t ctrl;
    ap_t1_init(&ctrl, NULL, 0 /* NTSC */);

    sim_stock_av_det_t stock_det;
    sim_stock_av_det_init(&stock_det, 0 /* NTSC */);

    /* Simulate 20 seconds at 200 Hz RSSI / 50 Hz I2C-2 / 10 Hz stock AV_in_detect:
     * 0..10 s: +/-3 dB multipath flutter centered at 9.5 dB FM threshold (2 Hz)
     * 10..20 s: 5 deep-fade snow drops (16 dB -> 3 dB -> 16 dB) */
    const uint32_t total_ms = 20000;
    uint32_t min_sat_seen = 255, max_sat_seen = 0;

    for (uint32_t ms = 0; ms < total_ms; ms += 5) {
        float cnr;
        if (ms < 10000) {
            cnr = 9.5f + 3.0f * sinf(6.2831853f * 2.0f * ((float)ms * 1e-3f));
        } else {
            uint32_t phase = (ms - 10000) % 2000;
            cnr = (phase >= 400 && phase < 1000) ? 3.0f : 16.0f;
        }
        sim_plant_set_cnr(&plant, cnr);

        uint64_t now_us = (uint64_t)ms * 1000ULL;
        ap_t1_tick_rssi(&ctrl, &bus, now_us);

        if (ms % 20 == 0) {
            ap_t1_tick_ctrl(&ctrl, &bus, now_us);
            if (ctrl.cur_sat < min_sat_seen) min_sat_seen = ctrl.cur_sat;
            if (ctrl.cur_sat > max_sat_seen) max_sat_seen = ctrl.cur_sat;
        }
        if (ms % 100 == 0) {
            sim_stock_av_det_step(&stock_det, plant.tp2825_regs[AP_TP2825_REG_STATUS]);
        }
    }

    double writes_per_sec = (double)ctrl.i2c_writes / ((double)total_ms * 1e-3);
    printf("  Stock AV_in_detect() spurious 600ms blackouts : %u\n", stock_det.blackout_count);
    printf("  Tier 1 format_guard spurious switches         : %u\n", ctrl.format_switches);
    printf("  Tier 1 I2C-2 write rate                       : %.1f writes/s (%u total)\n",
           writes_per_sec, ctrl.i2c_writes);
    printf("  Tier 1 FSM transitions (upward)               : %u (%u upward in 20s)\n",
           ctrl.fsm_transitions, ctrl.fsm_up_transitions);
    printf("  Tier 1 TP2825 sat sweep                       : %u .. %u (nominal %u)\n",
           min_sat_seen, max_sat_seen, ctrl.cfg.nominal_sat);

    check_cond("Stock AV_in_detect() reproduces blackout bug (>= 1 blackout)",
               stock_det.blackout_count >= 1);
    check_cond("Tier 1 format_guard achieves 0 spurious PAL/NTSC blackouts",
               ctrl.format_switches == 0);
    check_cond("Tier 1 issues 0 forbidden TP2825 0x06=0x80 soft resets",
               ctrl.forbidden_reset_writes == 0 && plant.tp_reset_glitches == 0);
    check_cond("Tier 1 I2C-2 write rate <= 25 writes/s",
               writes_per_sec <= 25.0);
    check_cond("Tier 1 upward FSM transitions respect 1s dwell bound (<= 10 in 20s)",
               ctrl.fsm_up_transitions <= 10);
    check_cond("Tier 1 smoothly rolls off chroma on fade and recovers on strong signal",
               min_sat_seen <= 10 && max_sat_seen >= 70);

    sim_plant_destroy(&plant);
}

/* Suite 2b: a genuine PAL<->NTSC change on a weak (< format_safe_cnr_db) signal
 * must still be accepted by the format guard (longer hold), never blocked forever. */
static void test_suite_2b_weak_signal_format_change(void) {
    printf("\n=== Suite 2b: Format Guard Accepts Genuine Format Change at Weak CNR ===\n");
    sim_plant_t plant;
    sim_plant_init(&plant, 0 /* NTSC */, 0xA5A50002u);
    ap_reg_bus_t bus = sim_plant_bus(&plant);

    ap_t1_ctrl_t ctrl;
    ap_t1_init(&ctrl, NULL, 0 /* NTSC */);

    /* 0..2 s NTSC, then the VTX genuinely changes to PAL. CNR 9.5 dB sits below
     * the 11 dB fast-path gate but above the marginal 8.5 dB bit-flip region. */
    const uint32_t total_ms = 12000;
    int32_t switched_at_ms = -1;
    for (uint32_t ms = 0; ms < total_ms; ms += 5) {
        plant.is_pal = (ms >= 2000) ? 1 : 0;
        sim_plant_set_cnr(&plant, 9.5f);
        uint64_t now_us = (uint64_t)ms * 1000ULL;
        ap_t1_tick_rssi(&ctrl, &bus, now_us);
        if (ms % 20 == 0) {
            if (ap_t1_tick_ctrl(&ctrl, &bus, now_us) == 1 && switched_at_ms < 0)
                switched_at_ms = (int32_t)ms;
        }
    }
    printf("  Genuine NTSC->PAL at 2000 ms (9.5 dB CNR) accepted at: %d ms (switches=%u)\n",
           switched_at_ms, ctrl.format_switches);
    /* ~5% bit flips each retract 4x, so net evidence rate is ~0.75: allow 1.4x hold */
    check_cond("Format guard accepts genuine weak-signal format change within 1.4x weak hold",
               switched_at_ms >= 2000 &&
                   switched_at_ms <= 2000 + (int32_t)(ctrl.cfg.format_weak_hold_ms * 14 / 10) &&
                   ctrl.current_is_pal == 1 && ctrl.format_switches == 1);
    sim_plant_destroy(&plant);
}

/* Suite 2c: Stock preset (all Tier 1 off) must never touch registers, and
 * disabling features mid-fade must slew every register back to nominal. */
static void test_suite_2c_disable_restores_nominal(void) {
    printf("\n=== Suite 2c: Disabled Tier 1 Features Write Nothing / Restore Nominal ===\n");
    sim_plant_t plant;
    sim_plant_init(&plant, 0, 0xA5A50003u);
    ap_reg_bus_t bus = sim_plant_bus(&plant);

    ap_t1_config_t cfg;
    ap_t1_config_default(&cfg);
    cfg.enable_chroma_rolloff = cfg.enable_peaking_coring = false;
    cfg.enable_contrast_headroom = cfg.enable_discrete_fsm = false;
    cfg.enable_format_guard = false;
    ap_t1_ctrl_t ctrl;
    ap_t1_init(&ctrl, &cfg, 0);

    /* 0..5 s: all off through a deep fade -> no writes expected */
    for (uint32_t ms = 0; ms < 5000; ms += 5) {
        sim_plant_set_cnr(&plant, (ms % 2000) < 1000 ? 3.0f : 16.0f);
        ap_t1_tick_rssi(&ctrl, &bus, (uint64_t)ms * 1000ULL);
        if (ms % 20 == 0)
            ap_t1_tick_ctrl(&ctrl, &bus, (uint64_t)ms * 1000ULL);
    }
    uint32_t writes_all_off = ctrl.i2c_writes;

    /* 5..8 s: enable everything in a sustained fade, then disable at 8 s */
    ctrl.cfg.enable_chroma_rolloff = ctrl.cfg.enable_peaking_coring = true;
    ctrl.cfg.enable_contrast_headroom = ctrl.cfg.enable_discrete_fsm = true;
    bool degraded_seen = false;
    for (uint32_t ms = 5000; ms < 12000; ms += 5) {
        if (ms == 8000) {
            ctrl.cfg.enable_chroma_rolloff = ctrl.cfg.enable_peaking_coring = false;
            ctrl.cfg.enable_contrast_headroom = ctrl.cfg.enable_discrete_fsm = false;
        }
        sim_plant_set_cnr(&plant, 4.0f);
        ap_t1_tick_rssi(&ctrl, &bus, (uint64_t)ms * 1000ULL);
        if (ms % 20 == 0)
            ap_t1_tick_ctrl(&ctrl, &bus, (uint64_t)ms * 1000ULL);
        if (ms == 7995)
            degraded_seen = ctrl.cur_sat < ctrl.cfg.nominal_sat && ctrl.state != AP_T1_LOCKED_HIGH;
    }
    printf("  Writes with all features off: %u; after disable: sat=%u/%u con=0x%02x peak=0x%02x cor=0x%02x state=%d\n",
           writes_all_off, ctrl.cur_sat, ctrl.cfg.nominal_sat, ctrl.cur_contrast, ctrl.cur_peaking,
           ctrl.cur_coring, (int)ctrl.state);
    check_cond("All Tier 1 features off -> 0 register writes through deep fades", writes_all_off == 0);
    check_cond("Disabling features mid-fade restores nominal sat/contrast/peaking/coring/FSM",
               degraded_seen && ctrl.cur_sat == ctrl.cfg.nominal_sat &&
                   ctrl.cur_contrast == ctrl.cfg.nominal_contrast &&
                   ctrl.cur_peaking == ctrl.cfg.nominal_peaking && ctrl.cur_coring == 0 &&
                   ctrl.state == AP_T1_LOCKED_HIGH &&
                   plant.tp2825_regs[AP_TP2825_REG_HPLL_COMB] == 0x00 &&
                   plant.tp2825_regs[AP_TP2825_REG_CLAMP_AGC] == 0x77);
    sim_plant_destroy(&plant);
}

/* Suite 3: Click Rejection vs. Thin-Wire & OSD Preservation @ 8.5 dB CNR (Full Ablation) */
static void test_suite_3_click_wire_ablation(const char *dump_dir) {
    printf("\n=== Suite 3: Click Rejection vs. Thin-Wire & OSD Preservation (8.5 dB CNR) ===\n");
    sim_buf_t clean, clean_ref, noisy, work;
    sim_buf_alloc(&clean, SIM_W, SIM_H);
    sim_buf_alloc(&clean_ref, SIM_W, SIM_H);
    sim_buf_alloc(&noisy, SIM_W, SIM_H);
    sim_buf_alloc(&work, SIM_W, SIM_H);

    sim_scene_render(&clean, SIM_SCENE_WIRE_CHART, 0, true);

    /* Clean noiseless CVBS-bandlimited reference (matches -55 dBm bench reference I_ref) */
    sim_plant_t ref_plant;
    sim_plant_init(&ref_plant, 0, 1u);
    memset(&ref_plant.imp, 0, sizeof(ref_plant.imp));
    ref_plant.imp.enable_field_bob = true;
    sim_plant_set_cnr(&ref_plant, 30.0f);
    sim_plant_capture_frame(&ref_plant, &clean, &clean_ref, 1 /* parity of f=7 */, true);

    if (dump_dir) {
        char p[256];
        snprintf(p, sizeof(p), "%s/01_clean.ppm", dump_dir);
        sim_dump_ppm(p, &clean_ref);
    }

    /* Run 8 frames at 8.5 dB CNR so temporal module reaches steady state */
    const float test_cnr = 8.5f;
    sim_plant_t plant;
    sim_plant_init(&plant, 0, 0xC0FFEE01u);
    plant.imp.enable_agc_pumping = false; /* Isolated in Suite 4 */
    plant.imp.enable_line_slips = false;  /* Isolated in Suite 4 */
    sim_plant_set_cnr(&plant, test_cnr);

    ap_pipeline_t pipe_click, pipe_full;
    ap_pipeline_init(&pipe_click, SIM_W, SIM_H);
    ap_pipeline_add(&pipe_click, ap_mod_click_map_create(NULL));

    ap_pipeline_init(&pipe_full, SIM_W, SIM_H);
    ap_pipeline_add(&pipe_full, ap_mod_agc_norm_create(NULL));
    ap_pipeline_add(&pipe_full, ap_mod_line_slip_create(NULL));
    ap_pipeline_add(&pipe_full, ap_mod_click_map_create(NULL));
    ap_pipeline_add(&pipe_full, ap_mod_mc_temporal_create(NULL));
    ap_pipeline_add(&pipe_full, ap_mod_chroma_map_create(NULL));

    ap_frame_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    ap_noise_model_eval(&pipe_full.noise_model, test_cnr, &meta);
    meta.hlock_ok = true;
    meta.osd_mask = clean.osd_mask;
    float click_thr = 4.0f * meta.sigma_y;

    sim_frame_metrics_t m_raw, m_click, m_full;

    for (uint32_t f = 0; f < 8; f++) {
        uint8_t parity = (uint8_t)(f & 1u);
        sim_plant_capture_frame(&plant, &clean, &noisy, parity, true);

        if (f == 7) {
            sim_eval_metrics(&noisy, &clean_ref, click_thr, true, &m_raw);
            if (dump_dir) {
                char p[256];
                snprintf(p, sizeof(p), "%s/02_noisy_8p5db.ppm", dump_dir);
                sim_dump_ppm(p, &noisy);
            }
        }

        /* Click-only ablation on last frame */
        if (f == 7) {
            memcpy(work.y, noisy.y, (size_t)SIM_W * SIM_H);
            memcpy(work.uv, noisy.uv, (size_t)SIM_W * (SIM_H / 2));
            ap_nv21_frame_t v = sim_buf_view(&work, (uint64_t)f * 16667ULL, parity, 0);
            ap_pipeline_process(&pipe_click, &v, &meta);
            sim_eval_metrics(&work, &clean_ref, click_thr, true, &m_click);
            if (dump_dir) {
                char p[256];
                snprintf(p, sizeof(p), "%s/03_click_map_only.ppm", dump_dir);
                sim_dump_ppm(p, &work);
            }
        }

        /* Full modular Tier 2 pipeline */
        memcpy(work.y, noisy.y, (size_t)SIM_W * SIM_H);
        memcpy(work.uv, noisy.uv, (size_t)SIM_W * (SIM_H / 2));
        ap_nv21_frame_t vf = sim_buf_view(&work, (uint64_t)f * 16667ULL, parity, 0);
        ap_pipeline_process(&pipe_full, &vf, &meta);
        if (f == 7) {
            sim_eval_metrics(&work, &clean_ref, click_thr, true, &m_full);
            if (dump_dir) {
                char p[256];
                snprintf(p, sizeof(p), "%s/04_full_pipeline.ppm", dump_dir);
                sim_dump_ppm(p, &work);
            }
        }
    }

    double click_red_pct = (m_raw.click_energy > 1.0)
                               ? 100.0 * (1.0 - m_full.click_energy / m_raw.click_energy)
                               : 100.0;
    double y_var_db = 10.0 * log10((m_raw.flat_var_y + 1e-6) / (m_full.flat_var_y + 1e-6));
    double uv_var_db = 10.0 * log10((m_raw.flat_var_uv + 1e-6) / (m_full.flat_var_uv + 1e-6));

    printf("  Raw   : PSNR_Y=%.2f dB  PSNR_UV=%.2f dB  FlatVarY=%.1f  FlatVarUV=%.1f  Clicks=%u  HWire=%.1f%%  VWire=%.1f%%  OSD_SSIM=%.4f\n",
           m_raw.psnr_y_db, m_raw.psnr_uv_db, m_raw.flat_var_y, m_raw.flat_var_uv,
           m_raw.click_outliers, m_raw.hwire_contrast_pct, m_raw.vwire_contrast_pct, m_raw.osd_ssim);
    printf("  Click : PSNR_Y=%.2f dB  PSNR_UV=%.2f dB  FlatVarY=%.1f  FlatVarUV=%.1f  Clicks=%u  HWire=%.1f%%  VWire=%.1f%%  OSD_SSIM=%.4f\n",
           m_click.psnr_y_db, m_click.psnr_uv_db, m_click.flat_var_y, m_click.flat_var_uv,
           m_click.click_outliers, m_click.hwire_contrast_pct, m_click.vwire_contrast_pct, m_click.osd_ssim);
    printf("  Full  : PSNR_Y=%.2f dB  PSNR_UV=%.2f dB  FlatVarY=%.1f  FlatVarUV=%.1f  Clicks=%u  HWire=%.1f%%  VWire=%.1f%%  OSD_SSIM=%.4f\n",
           m_full.psnr_y_db, m_full.psnr_uv_db, m_full.flat_var_y, m_full.flat_var_uv,
           m_full.click_outliers, m_full.hwire_contrast_pct, m_full.vwire_contrast_pct, m_full.osd_ssim);
    printf("  Summary: ClickEnergyRed=%.1f%%, FlatVarY_Gain=+%.2f dB, FlatVarUV_Gain=+%.2f dB\n",
           click_red_pct, y_var_db, uv_var_db);

    printf("  Per-module host timing (last frame):\n");
    for (size_t i = 0; i < pipe_full.count; i++) {
        ap_module_t *m = pipe_full.modules[i];
        printf("    %-12s : %.2f ms (avg %.2f ms)\n",
               m->ops->name, m->last_ms, m->total_ms / (double)m->frames_processed);
    }

    check_cond("Click energy reduced by >= 85%", click_red_pct >= 85.0);
    check_cond("1-line horizontal powerline contrast retained >= 90%", m_full.hwire_contrast_pct >= 90.0);
    check_cond("2-px vertical wire contrast retained >= 90%", m_full.vwire_contrast_pct >= 90.0);
    check_cond("OSD bounding-box SSIM >= 0.98", m_full.osd_ssim >= 0.98);
    check_cond("Flat-patch chroma variance reduced by >= 6.0 dB", uv_var_db >= 6.0);
    check_cond("Full-frame Y PSNR improves by >= 3.0 dB", (m_full.psnr_y_db - m_raw.psnr_y_db) >= 3.0);

    ap_pipeline_destroy(&pipe_click);
    ap_pipeline_destroy(&pipe_full);
    sim_plant_destroy(&ref_plant);
    sim_plant_destroy(&plant);
    sim_buf_free(&clean);
    sim_buf_free(&clean_ref);
    sim_buf_free(&noisy);
    sim_buf_free(&work);
}

/* Suite 4: H-Sync Line-Slip & AGC Pumping Recovery */
static void test_suite_4_slip_and_agc(void) {
    printf("\n=== Suite 4: H-Sync Line-Slip & AGC Pumping Recovery ===\n");
    sim_buf_t clean, clean_ref, noisy, work;
    sim_buf_alloc(&clean, SIM_W, SIM_H);
    sim_buf_alloc(&clean_ref, SIM_W, SIM_H);
    sim_buf_alloc(&noisy, SIM_W, SIM_H);
    sim_buf_alloc(&work, SIM_W, SIM_H);
    sim_scene_render(&clean, SIM_SCENE_WIRE_CHART, 0, false);

    sim_plant_t ref_plant;
    sim_plant_init(&ref_plant, 0, 1u);
    memset(&ref_plant.imp, 0, sizeof(ref_plant.imp));
    sim_plant_set_cnr(&ref_plant, 30.0f);
    sim_plant_capture_frame(&ref_plant, &clean, &clean_ref, 0, false);

    sim_plant_t plant;
    sim_plant_init(&plant, 0, 0x51190001u);
    plant.imp.enable_fm_noise = true;
    plant.imp.enable_rice_clicks = false;
    plant.imp.enable_line_slips = true;
    plant.imp.enable_agc_pumping = true;
    plant.imp.enable_field_bob = false;
    plant.imp.slip_prob_scale = 3.0f;
    plant.imp.agc_pump_amp = 0.14f;
    sim_plant_set_cnr(&plant, 9.5f);

    ap_pipeline_t pipe;
    ap_pipeline_init(&pipe, SIM_W, SIM_H);
    ap_agc_norm_cfg_t agc_cfg = {.ema_alpha = 0.04f, .max_gain_corr = 1.30f, .max_offset_lsb = 24.0f};
    ap_line_slip_cfg_t slip_cfg = {.max_shift_px = 8, .sad_drop_ratio = 0.65f, .min_row_sad = 4.0f, .force_always = true};
    ap_pipeline_add(&pipe, ap_mod_agc_norm_create(&agc_cfg));
    ap_pipeline_add(&pipe, ap_mod_line_slip_create(&slip_cfg));

    ap_frame_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    ap_noise_model_eval(&pipe.noise_model, 9.5f, &meta);
    meta.hlock_ok = false;

    double raw_psnr_sum = 0, fix_psnr_sum = 0;
    uint32_t total_slips_inj = 0, total_slips_fix = 0;
    for (uint32_t f = 0; f < 24; f++) {
        sim_plant_capture_frame(&plant, &clean, &noisy, 0, false);
        memcpy(work.y, noisy.y, (size_t)SIM_W * SIM_H);
        memcpy(work.uv, noisy.uv, (size_t)SIM_W * (SIM_H / 2));

        sim_frame_metrics_t mr, mf;
        sim_eval_metrics(&noisy, &clean_ref, 30.0f, false, &mr);
        ap_nv21_frame_t v = sim_buf_view(&work, (uint64_t)f * 16667ULL, 0, 0);
        ap_pipeline_process(&pipe, &v, &meta);
        sim_eval_metrics(&work, &clean_ref, 30.0f, false, &mf);

        if (f >= 12) { /* Evaluate steady-state over full AGC cycle */
            raw_psnr_sum += mr.psnr_y_db;
            fix_psnr_sum += mf.psnr_y_db;
            total_slips_inj += plant.injected_slips;
            total_slips_fix += meta.lines_unslipped;
        }
    }
    double avg_raw = raw_psnr_sum / 12.0;
    double avg_fix = fix_psnr_sum / 12.0;
    printf("  Injected line slips: %u, Corrected: %u | Avg PSNR_Y: %.2f -> %.2f dB (+%.2f dB)\n",
           total_slips_inj, total_slips_fix, avg_raw, avg_fix, avg_fix - avg_raw);

    check_cond("Line-slip module actively detects and corrects slipped scanlines",
               total_slips_fix > 0);
    check_cond("AGC norm + line-slip improves PSNR_Y by >= 1.5 dB",
               (avg_fix - avg_raw) >= 1.5);

    ap_pipeline_destroy(&pipe);
    sim_plant_destroy(&ref_plant);
    sim_plant_destroy(&plant);
    sim_buf_free(&clean);
    sim_buf_free(&clean_ref);
    sim_buf_free(&noisy);
    sim_buf_free(&work);
}

/* Suite 5: Smooth Camera Pan MC Temporal Gain (4 px/frame, 9 dB CNR) */
static void test_suite_5_smooth_pan(void) {
    printf("\n=== Suite 5: Smooth Camera Pan MC Temporal Gain (4 px/frame, 9.0 dB CNR) ===\n");
    sim_buf_t clean, noisy, work;
    sim_buf_alloc(&clean, SIM_W, SIM_H);
    sim_buf_alloc(&noisy, SIM_W, SIM_H);
    sim_buf_alloc(&work, SIM_W, SIM_H);

    sim_plant_t plant;
    sim_plant_init(&plant, 0, 0x9A400001u);
    plant.imp.enable_agc_pumping = false;
    plant.imp.enable_line_slips = false;
    sim_plant_set_cnr(&plant, 9.0f);

    ap_pipeline_t pipe;
    ap_pipeline_init(&pipe, SIM_W, SIM_H);
    ap_pipeline_add(&pipe, ap_mod_click_map_create(NULL));
    ap_pipeline_add(&pipe, ap_mod_mc_temporal_create(NULL));

    ap_frame_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    ap_noise_model_eval(&pipe.noise_model, 9.0f, &meta);
    meta.hlock_ok = true;

    sim_frame_metrics_t mr, mf;
    for (uint32_t f = 0; f < 10; f++) {
        sim_scene_render(&clean, SIM_SCENE_SMOOTH_PAN, f, false);
        sim_plant_capture_frame(&plant, &clean, &noisy, (uint8_t)(f & 1u), false);
        memcpy(work.y, noisy.y, (size_t)SIM_W * SIM_H);
        memcpy(work.uv, noisy.uv, (size_t)SIM_W * (SIM_H / 2));

        ap_nv21_frame_t v = sim_buf_view(&work, (uint64_t)f * 16667ULL, (uint8_t)(f & 1u), 0);
        ap_pipeline_process(&pipe, &v, &meta);
        if (f == 9) {
            sim_eval_metrics(&noisy, &clean, 30.0f, false, &mr);
            sim_eval_metrics(&work, &clean, 30.0f, false, &mf);
        }
    }

    double psnr_gain = mf.psnr_y_db - mr.psnr_y_db;
    printf("  Smooth Pan (4 px/frame): Raw PSNR_Y=%.2f dB -> Filtered=%.2f dB (gain=+%.2f dB, MV_center=(%d,%d))\n",
           mr.psnr_y_db, mf.psnr_y_db, psnr_gain, meta.mv_x[4][8], meta.mv_y[4][8]);

    check_cond("MC temporal tracks horizontal pan and gains >= +3.5 dB PSNR_Y",
               psnr_gain >= 3.5);

    ap_pipeline_destroy(&pipe);
    sim_plant_destroy(&plant);
    sim_buf_free(&clean);
    sim_buf_free(&noisy);
    sim_buf_free(&work);
}

/* Suite 7: DVR CPU budget guard sheds the heaviest modules when over budget */
static void test_suite_7_load_guard(void) {
    printf("\n=== Suite 7: DVR Tier 2 CPU Budget Guard ===\n");
    ap_pipeline_t pipe;
    ap_pipeline_init(&pipe, SIM_W, SIM_H);
    ap_pipeline_add(&pipe, ap_mod_agc_norm_create(NULL));
    ap_pipeline_add(&pipe, ap_mod_line_slip_create(NULL));
    ap_pipeline_add(&pipe, ap_mod_click_map_create(NULL));
    ap_pipeline_add(&pipe, ap_mod_mc_temporal_create(NULL));
    ap_pipeline_add(&pipe, ap_mod_chroma_map_create(NULL));

    /* Synthetic per-module costs (ms) roughly 10x the host timings, as a
     * stand-in for a Cortex-A7; budget = 0.75 * 16.7 ms (60 fps). */
    const char *names[] = {"agc_norm", "line_slip", "click_map", "mc_temporal", "chroma_map"};
    const float cost[] = {0.7f, 5.0f, 74.0f, 140.0f, 150.0f};
    ap_load_guard_t guard;
    ap_load_guard_init(&guard, 0.75f * 1000.0f / 60.0f);

    int frames_over = 0;
    const char *first_shed = NULL;
    for (int f = 0; f < 120; f++) {
        float t = 0.0f;
        for (int i = 0; i < 5; i++) {
            ap_module_t *m = ap_pipeline_find(&pipe, names[i]);
            if (m && m->enabled)
                t += cost[i];
        }
        if (t > guard.budget_ms)
            frames_over++;
        const char *shed = ap_load_guard_update(&guard, &pipe, t);
        if (shed && !first_shed)
            first_shed = shed;
    }
    float final_t = 0.0f;
    for (int i = 0; i < 5; i++) {
        ap_module_t *m = ap_pipeline_find(&pipe, names[i]);
        if (m && m->enabled)
            final_t += cost[i];
    }
    printf("  First shed: %s, over-budget frames: %d/120, final cost %.1f ms (budget %.1f ms), shed_mask=0x%02x\n",
           first_shed ? first_shed : "none", frames_over, final_t, guard.budget_ms, guard.shed_mask);
    check_cond("Load guard sheds mc_temporal first", first_shed && strcmp(first_shed, "mc_temporal") == 0);
    check_cond("Load guard converges under budget within a few frames",
               final_t <= guard.budget_ms && frames_over <= 6);
    check_cond("Load guard keeps cheap modules that fit (agc_norm, line_slip)",
               ap_load_guard_allows(&guard, "agc_norm") && ap_load_guard_allows(&guard, "line_slip"));
    ap_pipeline_destroy(&pipe);
}

/* Suite 6: Fast-Roll Ghosting Stress Test (20 px/frame ~850 deg/s, 9 dB CNR) */
static void test_suite_6_fast_roll_ghost(const char *dump_dir) {
    printf("\n=== Suite 6: Fast-Roll Ghosting Stress Test (20 px/frame, 9.0 dB CNR) ===\n");
    sim_buf_t clean_cur, clean_prev, noisy, work;
    sim_buf_alloc(&clean_cur, SIM_W, SIM_H);
    sim_buf_alloc(&clean_prev, SIM_W, SIM_H);
    sim_buf_alloc(&noisy, SIM_W, SIM_H);
    sim_buf_alloc(&work, SIM_W, SIM_H);

    sim_plant_t plant;
    sim_plant_init(&plant, 0, 0xFA570001u);
    plant.imp.enable_agc_pumping = false;
    plant.imp.enable_line_slips = false;
    sim_plant_set_cnr(&plant, 9.0f);

    /* Intentionally restrict search_range_px to 8 so 20 px/frame is UNMODELED motion
     * — directly stress-testing the Mahalanobis innovation gate! */
    ap_pipeline_t pipe;
    ap_pipeline_init(&pipe, SIM_W, SIM_H);
    ap_pipeline_add(&pipe, ap_mod_click_map_create(NULL));
    ap_mc_temporal_cfg_t mc_cfg = {
        .search_range_px = 8,
        .tau_gate = 4.5f,
        .proc_noise_q0 = 1.5f,
        .min_post_var = 1.2f,
        .field_bob_px = 1.25f,
        .enable_field_parity = true,
    };
    ap_pipeline_add(&pipe, ap_mod_mc_temporal_create(&mc_cfg));

    ap_frame_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    ap_noise_model_eval(&pipe.noise_model, 9.0f, &meta);
    meta.hlock_ok = true;

    double ghost_pct = 100.0;
    for (uint32_t f = 0; f < 6; f++) {
        if (f > 0) {
            memcpy(clean_prev.y, clean_cur.y, (size_t)SIM_W * SIM_H);
        }
        sim_scene_render(&clean_cur, SIM_SCENE_FAST_ROLL, f, false);
        sim_plant_capture_frame(&plant, &clean_cur, &noisy, (uint8_t)(f & 1u), false);
        memcpy(work.y, noisy.y, (size_t)SIM_W * SIM_H);
        memcpy(work.uv, noisy.uv, (size_t)SIM_W * (SIM_H / 2));

        ap_nv21_frame_t v = sim_buf_view(&work, (uint64_t)f * 16667ULL, (uint8_t)(f & 1u), 0);
        ap_pipeline_process(&pipe, &v, &meta);

        if (f == 5) {
            ghost_pct = sim_eval_fast_roll_ghost_pct(&work, &clean_cur, &clean_prev);
            if (dump_dir) {
                char p[256];
                snprintf(p, sizeof(p), "%s/05_fast_roll_out.ppm", dump_dir);
                sim_dump_ppm(p, &work);
            }
        }
    }

    printf("  Unmodeled fast-roll trailing ghost amplitude: %.2f%% of step (threshold <= 3.0%%)\n",
           ghost_pct);
    check_cond("Fast-roll trailing ghost amplitude <= 3.0% of step height",
               ghost_pct <= 3.0);

    ap_pipeline_destroy(&pipe);
    sim_plant_destroy(&plant);
    sim_buf_free(&clean_cur);
    sim_buf_free(&clean_prev);
    sim_buf_free(&noisy);
    sim_buf_free(&work);
}

int main(int argc, char **argv) {
    const char *dump_dir = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dump-ppm") == 0 && i + 1 < argc) {
            dump_dir = argv[++i];
            mkdir(dump_dir, 0755);
        }
    }

    printf("HDZero BoxPro Analog FPV Modular Pipeline Simulator & Verification Suite\n");
    test_suite_1_modular_api();
    test_suite_2_tier1_control();
    test_suite_2b_weak_signal_format_change();
    test_suite_2c_disable_restores_nominal();
    test_suite_3_click_wire_ablation(dump_dir);
    test_suite_4_slip_and_agc();
    test_suite_5_smooth_pan();
    test_suite_6_fast_roll_ghost(dump_dir);
    test_suite_7_load_guard();

    printf("\n=====================================================================\n");
    if (g_failures == 0) {
        printf("ALL VERIFICATION SUITES PASSED (0 failures).\n");
    } else {
        printf("VERIFICATION FAILED: %d check(s) failed.\n", g_failures);
    }
    return g_failures == 0 ? 0 : 1;
}
