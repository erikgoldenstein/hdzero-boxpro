#include "sim_channel.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Deterministic xorshift32 PRNG for reproducible simulation & debugging */
static uint32_t rng_next(uint32_t *s) {
    uint32_t x = *s;
    if (x == 0)
        x = 0x6D2B79F5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static float rng_uniform(uint32_t *s) {
    return (float)(rng_next(s) & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

static float rng_gauss(uint32_t *s) {
    /* Box-Muller transform */
    float u1 = rng_uniform(s);
    float u2 = rng_uniform(s);
    if (u1 < 1e-6f)
        u1 = 1e-6f;
    return sqrtf(-2.0f * logf(u1)) * cosf(6.2831853f * u2);
}

static uint8_t clamp_u8(float v) {
    if (v < 0.0f) return 0;
    if (v > 255.0f) return 255;
    return (uint8_t)lroundf(v);
}

void sim_impairments_default(sim_impairments_t *imp) {
    memset(imp, 0, sizeof(*imp));
    imp->enable_fm_noise = true;
    imp->enable_rice_clicks = true;
    imp->enable_line_slips = true;
    imp->enable_multipath_ghost = false;
    imp->enable_yc_crosstalk = true;
    imp->enable_agc_pumping = true;
    imp->enable_field_bob = true;
    imp->enable_noisy_status_bits = true;
    imp->ghost_strength = 0.18f;
    imp->ghost_delay_px = 5;
    imp->agc_pump_amp = 0.10f;
    imp->slip_prob_scale = 1.0f;
}

int sim_plant_init(sim_plant_t *plant, uint8_t is_pal, uint32_t seed) {
    memset(plant, 0, sizeof(*plant));
    ap_noise_model_default(&plant->noise_model);
    sim_impairments_default(&plant->imp);
    plant->is_pal = is_pal ? 1 : 0;
    plant->cnr_db = 20.0f;
    plant->rng_state = seed ? seed : 0x12345678u;

    /* Initialize TP2825 virtual registers to match src/driver/tp2825.c */
    plant->tp2825_regs[AP_TP2825_REG_STATUS] = is_pal ? 0x68 : 0x69;
    plant->tp2825_regs[AP_TP2825_REG_CLAMP_AGC] = 0x77;
    plant->tp2825_regs[AP_TP2825_REG_BRIGHT] = 0x10;
    plant->tp2825_regs[AP_TP2825_REG_CONTRAST] = 0x48;
    plant->tp2825_regs[AP_TP2825_REG_SAT] = 0x51;
    plant->tp2825_regs[AP_TP2825_REG_PEAKING] = 0x80;
    plant->tp2825_regs[AP_TP2825_REG_CORING] = 0x00;
    plant->tp2825_regs[AP_TP2825_REG_EQ] = 0x28;
    plant->tp2825_regs[AP_TP2825_REG_HPLL_COMB] = 0x00;

    plant->fpga_regs[AP_FPGA_REG_LATENCY] = 0x01;
    plant->fpga_regs[AP_FPGA_REG_BRIGHT] = 0x80;
    plant->fpga_regs[AP_FPGA_REG_CONTRAST] = 0x80;
    plant->fpga_regs[AP_FPGA_REG_SAT] = 0x80;

    plant->cvbs_y = (uint8_t *)calloc(1, 720 * 288);
    plant->cvbs_uv = (uint8_t *)calloc(1, 720 * 144);
    if (!plant->cvbs_y || !plant->cvbs_uv) {
        sim_plant_destroy(plant);
        return -1;
    }
    return 0;
}

void sim_plant_destroy(sim_plant_t *plant) {
    if (!plant)
        return;
    free(plant->cvbs_y);
    free(plant->cvbs_uv);
    plant->cvbs_y = NULL;
    plant->cvbs_uv = NULL;
}

static int bus_read_gpadc0(void *ctx, uint16_t *out_raw) {
    sim_plant_t *p = (sim_plant_t *)ctx;
    float code = p->noise_model.gpadc_floor + p->cnr_db * p->noise_model.gpadc_per_db +
                 rng_gauss(&p->rng_state) * 18.0f; /* ~0.19 dB ADC jitter */
    if (code < 0.0f) code = 0.0f;
    if (code > 4095.0f) code = 4095.0f;
    *out_raw = (uint16_t)lroundf(code);
    return 0;
}

static int bus_read_tp2825(void *ctx, uint8_t reg, uint8_t *out_val) {
    sim_plant_t *p = (sim_plant_t *)ctx;
    *out_val = p->tp2825_regs[reg];
    return 0;
}

static int bus_write_tp2825(void *ctx, uint8_t reg, uint8_t val) {
    sim_plant_t *p = (sim_plant_t *)ctx;
    if (reg == AP_TP2825_REG_RESET && (val & 0x80u)) {
        p->tp_reset_glitches++;
    }
    p->tp2825_regs[reg] = val;
    return 0;
}

static int bus_read_fpga(void *ctx, uint8_t reg, uint8_t *out_val) {
    sim_plant_t *p = (sim_plant_t *)ctx;
    *out_val = p->fpga_regs[reg];
    return 0;
}

static int bus_write_fpga(void *ctx, uint8_t reg, uint8_t val) {
    sim_plant_t *p = (sim_plant_t *)ctx;
    p->fpga_regs[reg] = val;
    return 0;
}

ap_reg_bus_t sim_plant_bus(sim_plant_t *plant) {
    ap_reg_bus_t bus;
    bus.ctx = plant;
    bus.read_gpadc0 = bus_read_gpadc0;
    bus.read_tp2825 = bus_read_tp2825;
    bus.write_tp2825 = bus_write_tp2825;
    bus.read_fpga = bus_read_fpga;
    bus.write_fpga = bus_write_fpga;
    return bus;
}

void sim_plant_set_cnr(sim_plant_t *plant, float cnr_db) {
    plant->cnr_db = cnr_db;

    /* Model realistic TP2825 register 0x01 status bits as a function of CNR & H-PLL mode */
    uint8_t status = plant->is_pal ? 0x68u : 0x69u;
    bool hpll_coast = ((plant->tp2825_regs[AP_TP2825_REG_HPLL_COMB] & 0x02u) != 0);
    float lock_bonus = hpll_coast ? 1.5f : 0.0f;
    float eff_cnr = cnr_db + lock_bonus;

    if (plant->imp.enable_noisy_status_bits) {
        if (eff_cnr < 3.5f) {
            /* Full snow: frequent VDLOSS */
            status = 0x80u;
        } else if (eff_cnr < 8.5f) {
            /* Marginal FM threshold: intermittent HLOCK/VLOCK drops & spurious PAL/NTSC bit flips! */
            float p_drop = (8.5f - eff_cnr) * 0.10f;
            if (rng_uniform(&plant->rng_state) < p_drop)
                status &= (uint8_t)~0x20u; /* SLOCK drop */
            if (rng_uniform(&plant->rng_state) < p_drop * 0.7f)
                status &= (uint8_t)~0x08u; /* VLOCK drop */
            /* Spurious PAL/NTSC bit flip while HLOCK+VLOCK still momentarily read high -> triggers stock bug! */
            if (rng_uniform(&plant->rng_state) < 0.35f)
                status ^= 0x01u;
        } else if (eff_cnr < 11.0f) {
            if (rng_uniform(&plant->rng_state) < 0.05f)
                status ^= 0x01u;
        }
    }
    plant->tp2825_regs[AP_TP2825_REG_STATUS] = status;
}

void sim_plant_capture_frame(sim_plant_t *plant, const sim_buf_t *clean_scene,
                             sim_buf_t *out_nv21, uint8_t field_parity, bool apply_osd) {
    const uint32_t cvbs_w = 720;
    const uint32_t cvbs_h = plant->is_pal ? 288 : 240;
    const uint32_t out_w = out_nv21->width;
    const uint32_t out_h = out_nv21->height;

    ap_frame_meta_t nm;
    memset(&nm, 0, sizeof(nm));
    ap_noise_model_eval(&plant->noise_model, plant->cnr_db, &nm);

    /* Read active TP2825 virtual register settings */
    float sat_gain = (float)plant->tp2825_regs[AP_TP2825_REG_SAT] / 81.0f; /* 0x51 = 1.0 */
    float peak_amt = (float)plant->tp2825_regs[AP_TP2825_REG_PEAKING] / 128.0f; /* 0x80 = 1.0 */
    float coring_lsb = (float)plant->tp2825_regs[AP_TP2825_REG_CORING] * 0.25f;
    bool slow_agc = (plant->tp2825_regs[AP_TP2825_REG_CLAMP_AGC] < 0x75);
    bool hpll_coast = ((plant->tp2825_regs[AP_TP2825_REG_HPLL_COMB] & 0x02u) != 0);

    /* 1. Downsample ground truth to native interlaced CVBS field (720 x 240/288) */
    float bob_shift = (plant->imp.enable_field_bob && field_parity) ? 1.25f : 0.0f;
    for (uint32_t cy = 0; cy < cvbs_h; cy++) {
        float sy_f = ((float)cy + 0.5f) * ((float)clean_scene->height / (float)cvbs_h) + bob_shift - 0.5f;
        int sy = (int)lroundf(sy_f);
        if (sy < 0) sy = 0;
        if (sy >= (int)clean_scene->height) sy = (int)clean_scene->height - 1;
        const uint8_t *srow = clean_scene->y + (size_t)sy * clean_scene->width;
        uint8_t *drow = plant->cvbs_y + (size_t)cy * cvbs_w;
        for (uint32_t cx = 0; cx < cvbs_w; cx++) {
            uint32_t sx = (cx * clean_scene->width) / cvbs_w;
            drow[cx] = srow[sx];
        }
    }
    for (uint32_t cy = 0; cy < cvbs_h / 2; cy++) {
        uint32_t sy = (cy * (clean_scene->height / 2)) / (cvbs_h / 2);
        const uint8_t *srow = clean_scene->uv + (size_t)sy * clean_scene->width;
        uint8_t *drow = plant->cvbs_uv + (size_t)cy * cvbs_w;
        for (uint32_t cx = 0; cx < cvbs_w / 2; cx++) {
            uint32_t sx = ((cx * (clean_scene->width / 2)) / (cvbs_w / 2)) * 2;
            drow[cx * 2] = srow[sx];
            drow[cx * 2 + 1] = srow[sx + 1];
        }
    }

    /* 2. Multipath ghosting (delayed horizontal echo on CVBS luma) */
    if (plant->imp.enable_multipath_ghost && plant->imp.ghost_strength > 0.0f) {
        int d = plant->imp.ghost_delay_px;
        float g = plant->imp.ghost_strength;
        for (uint32_t cy = 0; cy < cvbs_h; cy++) {
            uint8_t *row = plant->cvbs_y + (size_t)cy * cvbs_w;
            for (int cx = (int)cvbs_w - 1; cx >= d; cx--) {
                float v = (1.0f - g) * (float)row[cx] + g * (float)row[cx - d];
                row[cx] = clamp_u8(v);
            }
        }
    }

    /* 3. AGC / black-level clamping pumping (damped when Tier 1 slows TP2825 0x05) */
    float agc_gain = 1.0f;
    float agc_off = 0.0f;
    if (plant->imp.enable_agc_pumping && plant->cnr_db < 14.0f) {
        plant->agc_phase += 0.42f;
        float severity = (14.0f - plant->cnr_db) / 10.0f;
        if (severity > 1.0f) severity = 1.0f;
        float damp = slow_agc ? 0.30f : 1.0f;
        agc_gain = 1.0f + plant->imp.agc_pump_amp * severity * damp * sinf(plant->agc_phase);
        agc_off = 12.0f * severity * damp * cosf(plant->agc_phase * 0.7f);
    }

    /* 4. Parabolic-PSD FM baseband noise + peaking noise amplification */
    float noise_amp_y = nm.sigma_y * (0.85f + 0.25f * peak_amt);
    if (plant->imp.enable_fm_noise) {
        for (uint32_t cy = 0; cy < cvbs_h; cy++) {
            uint8_t *row = plant->cvbs_y + (size_t)cy * cvbs_w;
            for (uint32_t cx = 0; cx < cvbs_w; cx++) {
                float n = rng_gauss(&plant->rng_state) * noise_amp_y;
                if (fabsf(n) < coring_lsb)
                    n *= 0.35f;
                float v = (float)row[cx] * agc_gain + agc_off + n;
                row[cx] = clamp_u8(v);
            }
        }
    }

    /* 5. FM Threshold Rice Clicks (2-3 CVBS px horizontal streaks, signed black/white) */
    plant->injected_clicks = 0;
    if (plant->imp.enable_rice_clicks && nm.pi_click > 1e-4f) {
        /* Per-CVBS-pixel click start probability (~pi_click / 3 since each click spans ~2-3 px) */
        float p_start = nm.pi_click * 0.28f;
        for (uint32_t cy = 0; cy < cvbs_h; cy++) {
            uint8_t *row = plant->cvbs_y + (size_t)cy * cvbs_w;
            for (uint32_t cx = 2; cx + 4 < cvbs_w; cx++) {
                if (rng_uniform(&plant->rng_state) < p_start) {
                    int click_len = 2 + (int)(rng_next(&plant->rng_state) & 1u); /* 2-3 CVBS px -> 3-5 px at 720p */
                    bool white = ((rng_next(&plant->rng_state) & 1u) != 0);
                    float amp = 110.0f + 120.0f * rng_uniform(&plant->rng_state);
                    for (int k = 0; k < click_len; k++) {
                        float v = (float)row[cx + (uint32_t)k] + (white ? amp : -amp);
                        row[cx + (uint32_t)k] = clamp_u8(v);
                    }
                    /* High peaking rings the trailing edge of the click */
                    if (peak_amt > 0.7f) {
                        float ring = (white ? -22.0f : 22.0f) * (peak_amt - 0.5f);
                        row[cx + (uint32_t)click_len] = clamp_u8((float)row[cx + (uint32_t)click_len] + ring);
                    }
                    plant->injected_clicks++;
                    cx += (uint32_t)click_len + 1;
                }
            }
        }
    }

    /* 6. H-Sync / PLL Scanline Slips (shifted intact CVBS scanlines) */
    plant->injected_slips = 0;
    if (plant->imp.enable_line_slips && plant->cnr_db < 11.5f) {
        float slip_p = (11.5f - plant->cnr_db) * 0.008f * plant->imp.slip_prob_scale;
        if (hpll_coast)
            slip_p *= 0.45f;
        uint8_t tmp_line[720];
        for (uint32_t cy = 2; cy + 2 < cvbs_h; cy++) {
            if (rng_uniform(&plant->rng_state) < slip_p) {
                int shift = 2 + (int)(rng_next(&plant->rng_state) % 3u); /* 2..4 CVBS px -> 4..7 px at 720p */
                if (rng_next(&plant->rng_state) & 1u)
                    shift = -shift;
                uint8_t *row = plant->cvbs_y + (size_t)cy * cvbs_w;
                memcpy(tmp_line, row, cvbs_w);
                for (uint32_t cx = 0; cx < cvbs_w; cx++) {
                    int sx = (int)cx - shift;
                    if (sx < 0) sx = 0;
                    if (sx >= (int)cvbs_w) sx = (int)cvbs_w - 1;
                    row[cx] = tmp_line[sx];
                }
                plant->injected_slips++;
                cy += 1; /* Avoid slipping two adjacent CVBS lines simultaneously */
            }
        }
    }

    /* 7. Chroma noise (f^2 parabolic PSD) + Y/C crosstalk + TP2825 saturation register */
    for (uint32_t cy = 0; cy < cvbs_h / 2; cy++) {
        uint8_t *uv_row = plant->cvbs_uv + (size_t)cy * cvbs_w;
        const uint8_t *y_row = plant->cvbs_y + (size_t)(cy * 2) * cvbs_w;
        for (uint32_t cx = 0; cx < cvbs_w / 2; cx++) {
            float nv = plant->imp.enable_fm_noise ? (rng_gauss(&plant->rng_state) * nm.sigma_uv) : 0.0f;
            float nu = plant->imp.enable_fm_noise ? (rng_gauss(&plant->rng_state) * nm.sigma_uv) : 0.0f;
            /* Y/C cross-color dot crawl proportional to horizontal luma gradient */
            if (plant->imp.enable_yc_crosstalk && cx > 0 && cx + 1 < cvbs_w / 2) {
                float gx = (float)y_row[cx * 2 + 1] - (float)y_row[cx * 2 - 1];
                float sign = ((cx + cy + plant->frame_idx) & 1u) ? 1.0f : -1.0f;
                nv += 0.12f * gx * sign;
                nu -= 0.12f * gx * sign;
            }
            float v = 128.0f + ((float)uv_row[cx * 2] - 128.0f + nv) * sat_gain;
            float u = 128.0f + ((float)uv_row[cx * 2 + 1] - 128.0f + nu) * sat_gain;
            uv_row[cx * 2] = clamp_u8(v);
            uv_row[cx * 2 + 1] = clamp_u8(u);
        }
    }

    /* 8. FPGA Upscaler: 720x240/288 -> 1280x720 (nearest-row CVBS line doubling + linear H) */
    for (uint32_t y = 0; y < out_h; y++) {
        uint32_t cy = (y * cvbs_h) / out_h;
        if (cy >= cvbs_h) cy = cvbs_h - 1;
        const uint8_t *srow = plant->cvbs_y + (size_t)cy * cvbs_w;
        uint8_t *drow = out_nv21->y + (size_t)y * out_w;
        for (uint32_t x = 0; x < out_w; x++) {
            float fx = (float)x * ((float)(cvbs_w - 1) / (float)(out_w - 1));
            uint32_t x0 = (uint32_t)fx;
            uint32_t x1 = (x0 + 1 < cvbs_w) ? (x0 + 1) : x0;
            float t = fx - (float)x0;
            drow[x] = (uint8_t)lroundf((float)srow[x0] + t * ((float)srow[x1] - (float)srow[x0]));
        }
    }
    for (uint32_t y = 0; y < out_h / 2; y++) {
        uint32_t cy = (y * (cvbs_h / 2)) / (out_h / 2);
        if (cy >= cvbs_h / 2) cy = cvbs_h / 2 - 1;
        const uint8_t *srow = plant->cvbs_uv + (size_t)cy * cvbs_w;
        uint8_t *drow = out_nv21->uv + (size_t)y * out_w;
        for (uint32_t cx = 0; cx < out_w / 2; cx++) {
            uint32_t sx = ((cx * (cvbs_w / 2)) / (out_w / 2)) * 2;
            drow[cx * 2] = srow[sx];
            drow[cx * 2 + 1] = srow[sx + 1];
        }
    }

    /* 9. FPGA Digital OSD Alpha-Blend (clean OSD overlaid AFTER analog noise!) */
    if (apply_osd) {
        ap_nv21_frame_t view = sim_buf_view(out_nv21, 0, field_parity, plant->is_pal);
        sim_scene_apply_osd(&view, clean_scene);
    }

    plant->frame_idx++;
}

void sim_stock_av_det_init(sim_stock_av_det_t *det, int initial_is_pal) {
    det->det_last = -1;
    det->det_cnt = 0;
    det->av_pal = initial_is_pal ? 1 : 0;
    det->blackout_count = 0;
}

int sim_stock_av_det_step(sim_stock_av_det_t *det, uint8_t rdat) {
    /* Exact reproduction of src/driver/hardware.c:837-852 (AV_DET_SWITCH_CNT = 1) */
    int d = ((rdat & 0xC9u) == (det->av_pal ? 0x48u : 0x49u)) ? 1 : 0;
    if (det->det_last != d) {
        det->det_last = d;
        det->det_cnt = 0;
    } else if (det->det_cnt < 1) {
        det->det_cnt++;
    }
    if (d && det->det_cnt == 1) {
        det->av_pal = det->av_pal ? 0 : 1;
        det->det_cnt = 0;
        det->blackout_count++;
        return 1;
    }
    return 0;
}
