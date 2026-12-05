#include "ap_tier1_ctrl.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static float clampf(float v, float lo, float hi) {
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static float smoothstep(float x) {
    x = clampf(x, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

static uint8_t slew_step(uint8_t cur, uint8_t target, uint8_t deadband, uint8_t max_step) {
    int diff = (int)target - (int)cur;
    if (abs(diff) < (int)deadband)
        return cur;
    if (diff > (int)max_step)
        diff = (int)max_step;
    if (diff < -(int)max_step)
        diff = -(int)max_step;
    int next = (int)cur + diff;
    if (next < 0)
        next = 0;
    if (next > 255)
        next = 255;
    return (uint8_t)next;
}

static int safe_write_tp2825(ap_t1_ctrl_t *ctrl, const ap_reg_bus_t *bus, uint8_t reg, uint8_t val) {
    if (reg == AP_TP2825_REG_RESET) {
        /* Hard invariant: never issue soft-reset 0x06=0x80 during live flight */
        ctrl->forbidden_reset_writes++;
        return -1;
    }
    if (!bus || !bus->write_tp2825)
        return 0;
    int rc = bus->write_tp2825(bus->ctx, reg, val);
    if (rc == 0)
        ctrl->i2c_writes++;
    return rc;
}

static int safe_write_fpga(ap_t1_ctrl_t *ctrl, const ap_reg_bus_t *bus, uint8_t reg, uint8_t val) {
    if (!bus || !bus->write_fpga)
        return 0;
    int rc = bus->write_fpga(bus->ctx, reg, val);
    if (rc == 0)
        ctrl->i2c_writes++;
    return rc;
}

void ap_t1_config_default(ap_t1_config_t *cfg) {
    if (!cfg)
        return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->enable_chroma_rolloff = true;
    cfg->enable_peaking_coring = true;
    cfg->enable_contrast_headroom = true;
    cfg->enable_discrete_fsm = true;
    cfg->enable_format_guard = true;
    cfg->use_fpga_sat_fallback = false;
    cfg->manual_format_lock = false;

    cfg->nominal_sat = 0x51;
    cfg->nominal_contrast = 0x48;
    cfg->nominal_peaking = 0x80;
    cfg->min_peaking = 0x20;
    cfg->max_coring = 0x18;

    cfg->tau_down_ms = 35.0f;
    cfg->tau_up_ms = 400.0f;
    cfg->tau_vol_ms = 150.0f;
    cfg->tau_lock_ms = 200.0f;

    cfg->cnr_low_db = 6.0f;
    cfg->cnr_high_db = 15.0f;
    cfg->vol_penalty = 1.5f;

    cfg->reg_deadband = 2;
    cfg->reg_slew_max = 6;
    cfg->write_min_dt_ms = 50;

    cfg->enter_degraded_cnr = 10.0f;
    cfg->exit_degraded_cnr = 12.5f;
    cfg->enter_survival_cnr = 6.5f;
    cfg->exit_survival_cnr = 8.5f;
    cfg->enter_degraded_lock = 0.85f;
    cfg->exit_degraded_lock = 0.97f;
    cfg->enter_survival_lock = 0.50f;
    cfg->exit_survival_lock = 0.80f;
    cfg->dwell_up_ms = 1000;
    cfg->dwell_down_ms = 100;

    cfg->format_safe_cnr_db = 11.0f;
    cfg->format_hold_ms = 2000;
    cfg->format_weak_hold_ms = 6000;
}

void ap_t1_init(ap_t1_ctrl_t *ctrl, const ap_t1_config_t *cfg, uint8_t initial_is_pal) {
    if (!ctrl)
        return;
    memset(ctrl, 0, sizeof(*ctrl));
    if (cfg)
        ctrl->cfg = *cfg;
    else
        ap_t1_config_default(&ctrl->cfg);
    ap_noise_model_default(&ctrl->noise_model);
    ap_t1_reset(ctrl, initial_is_pal);
}

void ap_t1_reset(ap_t1_ctrl_t *ctrl, uint8_t initial_is_pal) {
    if (!ctrl)
        return;
    ctrl->initialized = false;
    ctrl->last_rssi_us = 0;
    ctrl->last_ctrl_us = 0;
    ctrl->last_write_us = 0;
    ctrl->cnr_raw_db = 20.0f;
    ctrl->cnr_env_db = 20.0f;
    ctrl->fade_vol_db = 0.0f;
    ctrl->lock_integrity = 1.0f;
    ctrl->last_tp_status = initial_is_pal ? 0x68 : 0x69;

    ctrl->state = AP_T1_LOCKED_HIGH;
    ctrl->state_enter_us = 0;
    ctrl->survival_locked_out = false;
    ctrl->pre_survival_lock = 1.0f;
    ctrl->survival_check_us = 0;

    ctrl->cur_sat = ctrl->cfg.nominal_sat;
    ctrl->cur_contrast = ctrl->cfg.nominal_contrast;
    ctrl->cur_peaking = ctrl->cfg.nominal_peaking;
    ctrl->cur_coring = 0x00;
    ctrl->cur_clamp_agc = 0x77;
    ctrl->cur_hpll_comb = 0x00;
    ctrl->shadow_valid = false;

    ctrl->current_is_pal = initial_is_pal ? 1 : 0;
    ctrl->fmt_evidence_ms = 0.0f;

    ctrl->i2c_writes = 0;
    ctrl->fsm_transitions = 0;
    ctrl->fsm_up_transitions = 0;
    ctrl->format_switches = 0;
    ctrl->forbidden_reset_writes = 0;
}

int ap_t1_tick_rssi(ap_t1_ctrl_t *ctrl, const ap_reg_bus_t *bus, uint64_t now_us) {
    if (!ctrl || !bus || !bus->read_gpadc0)
        return -1;

    uint16_t raw = 0;
    if (bus->read_gpadc0(bus->ctx, &raw) != 0)
        return -1;

    float cnr = ap_gpadc_to_cnr_db(&ctrl->noise_model, raw);
    ctrl->cnr_raw_db = cnr;

    if (!ctrl->initialized) {
        ctrl->cnr_env_db = cnr;
        ctrl->fade_vol_db = 0.0f;
        ctrl->last_rssi_us = now_us;
        ctrl->state_enter_us = now_us;
        ctrl->initialized = true;
        return 0;
    }

    float dt_ms = (now_us > ctrl->last_rssi_us) ? (float)(now_us - ctrl->last_rssi_us) * 1e-3f : 5.0f;
    if (dt_ms > 200.0f)
        dt_ms = 200.0f;
    ctrl->last_rssi_us = now_us;

    /* Asymmetric dual-timescale envelope: fast attack on drop, slow release on recovery */
    float tau = (cnr < ctrl->cnr_env_db) ? ctrl->cfg.tau_down_ms : ctrl->cfg.tau_up_ms;
    float alpha = 1.0f - expf(-dt_ms / (tau > 1.0f ? tau : 1.0f));
    ctrl->cnr_env_db += alpha * (cnr - ctrl->cnr_env_db);

    /* Multipath fade volatility estimator */
    float alpha_v = 1.0f - expf(-dt_ms / (ctrl->cfg.tau_vol_ms > 1.0f ? ctrl->cfg.tau_vol_ms : 1.0f));
    float dev = fabsf(cnr - ctrl->cnr_env_db);
    ctrl->fade_vol_db += alpha_v * (dev - ctrl->fade_vol_db);

    return 0;
}

static void apply_discrete_state(ap_t1_ctrl_t *ctrl, const ap_reg_bus_t *bus, ap_t1_state_t next_state, uint64_t now_us) {
    if (next_state == ctrl->state)
        return;

    bool is_up = (next_state < ctrl->state);
    ctrl->state = next_state;
    ctrl->state_enter_us = now_us;
    ctrl->fsm_transitions++;
    if (is_up)
        ctrl->fsm_up_transitions++;

    uint8_t target_clamp = 0x77; /* Nominal AGC/clamp speed */
    uint8_t target_hpll = 0x00;  /* Nominal comb + standard H-PLL */

    if (next_state == AP_T1_DEGRADED_FADE) {
        target_clamp = 0x73; /* Slower clamp/AGC to prevent sync-noise pumping */
        target_hpll = 0x01;  /* Disable 2D comb cross-line smear */
    } else if (next_state == AP_T1_SURVIVAL_COAST) {
        target_clamp = 0x71; /* Heavily damped clamp/AGC */
        target_hpll = 0x03;  /* Monochrome trap + coasting H-PLL */
        ctrl->pre_survival_lock = ctrl->lock_integrity;
        ctrl->survival_check_us = now_us + 200000ULL;
    }

    if (target_clamp != ctrl->cur_clamp_agc) {
        if (safe_write_tp2825(ctrl, bus, AP_TP2825_REG_CLAMP_AGC, target_clamp) == 0)
            ctrl->cur_clamp_agc = target_clamp;
    }
    if (target_hpll != ctrl->cur_hpll_comb) {
        if (safe_write_tp2825(ctrl, bus, AP_TP2825_REG_HPLL_COMB, target_hpll) == 0)
            ctrl->cur_hpll_comb = target_hpll;
    }
}

int ap_t1_tick_ctrl(ap_t1_ctrl_t *ctrl, const ap_reg_bus_t *bus, uint64_t now_us) {
    if (!ctrl || !bus)
        return -1;

    uint8_t status = ctrl->last_tp_status;
    if (bus->read_tp2825 && bus->read_tp2825(bus->ctx, AP_TP2825_REG_STATUS, &status) == 0) {
        ctrl->last_tp_status = status;
    }

    float dt_ms = (ctrl->last_ctrl_us > 0 && now_us > ctrl->last_ctrl_us)
                      ? (float)(now_us - ctrl->last_ctrl_us) * 1e-3f
                      : 20.0f;
    if (dt_ms > 200.0f)
        dt_ms = 200.0f;
    ctrl->last_ctrl_us = now_us;

    bool vloss = ((status & 0x80u) != 0);
    bool vh_lock = ((status & 0x68u) == 0x68u);
    float lock_sample = (!vloss && vh_lock) ? 1.0f : 0.0f;
    float alpha_l = 1.0f - expf(-dt_ms / (ctrl->cfg.tau_lock_ms > 1.0f ? ctrl->cfg.tau_lock_ms : 1.0f));
    ctrl->lock_integrity += alpha_l * (lock_sample - ctrl->lock_integrity);

    /* 1. Continuous feedforward gain scheduling (strictly upstream RSSI -> BIBO stable) */
    bool can_write_cont = (!ctrl->shadow_valid) ||
                          (now_us >= ctrl->last_write_us + (uint64_t)ctrl->cfg.write_min_dt_ms * 1000ULL);

    if (can_write_cont) {
        float eff_cnr = ctrl->cnr_env_db - ctrl->cfg.vol_penalty * ctrl->fade_vol_db;
        float q = clampf((eff_cnr - ctrl->cfg.cnr_low_db) /
                             (ctrl->cfg.cnr_high_db - ctrl->cfg.cnr_low_db),
                         0.0f, 1.0f);
        float sq = smoothstep(q);

        bool wrote_any = false;

        /* A disabled feature slews its register back to nominal instead of being
         * skipped, so turning a feature off mid-fade never leaves the receiver
         * stuck at a degraded value. With every feature off and the shadows at
         * nominal, no register is ever written. */
        {
            float sat_q = smoothstep((q - 0.15f) / 0.65f);
            uint8_t tgt_sat = ctrl->cfg.enable_chroma_rolloff
                                  ? (uint8_t)lroundf((float)ctrl->cfg.nominal_sat * sat_q)
                                  : ctrl->cfg.nominal_sat;
            uint8_t next_sat = slew_step(ctrl->cur_sat, tgt_sat, ctrl->cfg.reg_deadband, ctrl->cfg.reg_slew_max);
            if (next_sat != ctrl->cur_sat) {
                int rc = ctrl->cfg.use_fpga_sat_fallback
                             ? safe_write_fpga(ctrl, bus, AP_FPGA_REG_SAT, next_sat)
                             : safe_write_tp2825(ctrl, bus, AP_TP2825_REG_SAT, next_sat);
                if (rc == 0) {
                    ctrl->cur_sat = next_sat;
                    wrote_any = true;
                }
            }
        }

        {
            bool en = ctrl->cfg.enable_peaking_coring;
            uint8_t tgt_peak = en ? (uint8_t)lroundf((float)ctrl->cfg.min_peaking +
                                                     (float)(ctrl->cfg.nominal_peaking - ctrl->cfg.min_peaking) * sq)
                                  : ctrl->cfg.nominal_peaking;
            uint8_t next_peak = slew_step(ctrl->cur_peaking, tgt_peak, ctrl->cfg.reg_deadband, ctrl->cfg.reg_slew_max);
            if (next_peak != ctrl->cur_peaking) {
                if (safe_write_tp2825(ctrl, bus, AP_TP2825_REG_PEAKING, next_peak) == 0) {
                    ctrl->cur_peaking = next_peak;
                    wrote_any = true;
                }
            }

            uint8_t tgt_cor = en ? (uint8_t)lroundf((float)ctrl->cfg.max_coring * (1.0f - sq)) : 0x00;
            uint8_t next_cor = slew_step(ctrl->cur_coring, tgt_cor, 1, 2);
            if (next_cor != ctrl->cur_coring) {
                if (safe_write_tp2825(ctrl, bus, AP_TP2825_REG_CORING, next_cor) == 0) {
                    ctrl->cur_coring = next_cor;
                    wrote_any = true;
                }
            }
        }

        {
            /* Gentle 12% contrast pullback at lowest CNR to prevent click/sync ADC clipping */
            float c_scale = ctrl->cfg.enable_contrast_headroom ? (0.88f + 0.12f * sq) : 1.0f;
            uint8_t tgt_con = (uint8_t)lroundf((float)ctrl->cfg.nominal_contrast * c_scale);
            uint8_t next_con = slew_step(ctrl->cur_contrast, tgt_con, ctrl->cfg.reg_deadband, 3);
            if (next_con != ctrl->cur_contrast) {
                if (safe_write_tp2825(ctrl, bus, AP_TP2825_REG_CONTRAST, next_con) == 0) {
                    ctrl->cur_contrast = next_con;
                    wrote_any = true;
                }
            }
        }

        ctrl->shadow_valid = true;
        if (wrote_any)
            ctrl->last_write_us = now_us;
    }

    /* 2. Closed-loop hysteretic FSM with dwell-time stability guarantee */
    if (!ctrl->cfg.enable_discrete_fsm) {
        /* Disabled: return clamp/AGC and H-PLL/comb registers to nominal */
        if (ctrl->state != AP_T1_LOCKED_HIGH)
            apply_discrete_state(ctrl, bus, AP_T1_LOCKED_HIGH, now_us);
        ctrl->survival_locked_out = false;
    } else {
        uint64_t dwell_us = (now_us >= ctrl->state_enter_us) ? (now_us - ctrl->state_enter_us) : 0;

        /* Monotone safety fallback check for SURVIVAL_COAST */
        if (ctrl->state == AP_T1_SURVIVAL_COAST && ctrl->survival_check_us > 0 && now_us >= ctrl->survival_check_us) {
            ctrl->survival_check_us = 0;
            if (ctrl->lock_integrity + 0.15f < ctrl->pre_survival_lock) {
                ctrl->survival_locked_out = true;
                apply_discrete_state(ctrl, bus, AP_T1_DEGRADED_FADE, now_us);
            }
        }

        switch (ctrl->state) {
        case AP_T1_LOCKED_HIGH:
            if (dwell_us >= (uint64_t)ctrl->cfg.dwell_down_ms * 1000ULL) {
                if (ctrl->cnr_env_db < ctrl->cfg.enter_degraded_cnr ||
                    ctrl->lock_integrity < ctrl->cfg.enter_degraded_lock ||
                    ctrl->fade_vol_db > 2.5f) {
                    apply_discrete_state(ctrl, bus, AP_T1_DEGRADED_FADE, now_us);
                }
            }
            break;

        case AP_T1_DEGRADED_FADE:
            if (!ctrl->survival_locked_out &&
                dwell_us >= (uint64_t)ctrl->cfg.dwell_down_ms * 1000ULL &&
                (ctrl->cnr_env_db < ctrl->cfg.enter_survival_cnr ||
                 ctrl->lock_integrity < ctrl->cfg.enter_survival_lock)) {
                apply_discrete_state(ctrl, bus, AP_T1_SURVIVAL_COAST, now_us);
            } else if (dwell_us >= (uint64_t)ctrl->cfg.dwell_up_ms * 1000ULL &&
                       ctrl->cnr_env_db > ctrl->cfg.exit_degraded_cnr &&
                       ctrl->lock_integrity > ctrl->cfg.exit_degraded_lock &&
                       ctrl->fade_vol_db < 1.2f) {
                apply_discrete_state(ctrl, bus, AP_T1_LOCKED_HIGH, now_us);
            }
            break;

        case AP_T1_SURVIVAL_COAST:
            if (dwell_us >= (uint64_t)ctrl->cfg.dwell_up_ms * 1000ULL &&
                ctrl->cnr_env_db > ctrl->cfg.exit_survival_cnr &&
                ctrl->lock_integrity > ctrl->cfg.exit_survival_lock) {
                apply_discrete_state(ctrl, bus, AP_T1_DEGRADED_FADE, now_us);
            }
            break;
        }
    }

    /* 3. Safe PAL<->NTSC format guard (eliminates 600ms LCD blackouts on noisy bit flips) */
    if (ctrl->cfg.enable_format_guard && !ctrl->cfg.manual_format_lock) {
        /* Exact bitmask from hardware.c AV_in_detect(): (rdat & 0xC9) == (av_pal ? 0x48 : 0x49) */
        uint8_t opposite_expected = ctrl->current_is_pal ? 0x49u : 0x48u;
        uint8_t current_expected = ctrl->current_is_pal ? 0x48u : 0x49u;
        bool locked = !vloss && vh_lock && (ctrl->lock_integrity >= 0.90f);
        bool saw_opposite = locked && ((status & 0xC9u) == opposite_expected);
        bool saw_current = locked && ((status & 0xC9u) == current_expected);

        /* Leaky evidence accumulator (ms of net opposite-format lock). A
         * genuine change must never be blocked forever: on a weak signal (or
         * if the GPADC->CNR mapping reads low) a longer hold is required, but
         * isolated bit flips no longer reset the whole hold. Each clean sample
         * of the current format retracts 4x its weight, so noise that flips
         * the NTSC bit on a minority of samples can never accumulate. */
        uint32_t hold_ms = (ctrl->cnr_env_db >= ctrl->cfg.format_safe_cnr_db)
                               ? ctrl->cfg.format_hold_ms
                               : ctrl->cfg.format_weak_hold_ms;

        if (saw_opposite) {
            ctrl->fmt_evidence_ms += dt_ms;
        } else if (saw_current) {
            ctrl->fmt_evidence_ms -= 4.0f * dt_ms;
        } else {
            ctrl->fmt_evidence_ms -= 0.25f * dt_ms; /* unlocked / ambiguous: slow decay */
        }
        if (ctrl->fmt_evidence_ms < 0.0f)
            ctrl->fmt_evidence_ms = 0.0f;

        if (ctrl->fmt_evidence_ms >= (float)hold_ms) {
            ctrl->current_is_pal = ctrl->current_is_pal ? 0 : 1;
            ctrl->fmt_evidence_ms = 0.0f;
            ctrl->format_switches++;
            return 1;
        }
    }

    return 0;
}

void ap_t1_fill_meta(const ap_t1_ctrl_t *ctrl, ap_frame_meta_t *meta) {
    if (!ctrl || !meta)
        return;
    ap_noise_model_eval(&ctrl->noise_model, ctrl->cnr_env_db, meta);
    meta->fade_volatility_db = ctrl->fade_vol_db;
    meta->vloss = ((ctrl->last_tp_status & 0x80u) != 0);
    meta->hlock_ok = ((ctrl->last_tp_status & 0x60u) == 0x60u) && !meta->vloss;
}
