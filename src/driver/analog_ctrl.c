#include "analog_ctrl.h"

#include <pthread.h>
#include <string.h>
#include <time.h>

#include <log/log.h>

#include "analog_pipe/ap_ipc.h"
#include "analog_pipe/ap_tier1_ctrl.h"
#include "core/settings.h"
#include "driver/gpadc.h"
#include "driver/hardware.h"
#include "driver/i2c.h"

static pthread_mutex_t g_ac_mutex = PTHREAD_MUTEX_INITIALIZER;
static ap_t1_ctrl_t g_t1_ctrl;
static bool g_ac_inited = false;
static uint64_t g_last_ipc_us = 0;
static uint64_t g_last_log_us = 0;

static uint64_t monotonic_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000);
}

static int hw_read_gpadc0(void *ctx, uint16_t *out_raw) {
    (void)ctx;
    if (!out_raw)
        return -1;
    /* External AV_in (av_chid == 1) does not power RTC6715; report nominal high CNR */
    if (g_hw_stat.av_chid != 0) {
        *out_raw = 2600;
        return 0;
    }
    int v = gpdac0_get();
    if (v < 0)
        return -1;
    *out_raw = (uint16_t)(v & 0x0FFFu);
    return 0;
}

static int hw_read_tp2825(void *ctx, uint8_t reg, uint8_t *out_val) {
    (void)ctx;
    if (!out_val)
        return -1;
    *out_val = I2C_Read(ADDR_TP2825, reg);
    return 0;
}

static int hw_write_tp2825(void *ctx, uint8_t reg, uint8_t val) {
    (void)ctx;
    return I2C_Write(ADDR_TP2825, reg, val) < 0 ? -1 : 0;
}

static int hw_read_fpga(void *ctx, uint8_t reg, uint8_t *out_val) {
    (void)ctx;
    if (!out_val)
        return -1;
    *out_val = I2C_Read(ADDR_FPGA, reg);
    return 0;
}

static int hw_write_fpga(void *ctx, uint8_t reg, uint8_t val) {
    (void)ctx;
    return I2C_Write(ADDR_FPGA, reg, val) < 0 ? -1 : 0;
}

static ap_reg_bus_t get_hw_bus(void) {
    ap_reg_bus_t bus = {
        .ctx = NULL,
        .read_gpadc0 = hw_read_gpadc0,
        .read_tp2825 = hw_read_tp2825,
        .write_tp2825 = hw_write_tp2825,
        .read_fpga = hw_read_fpga,
        .write_fpga = hw_write_fpga,
    };
    return bus;
}

static void apply_settings_locked(void) {
    g_t1_ctrl.cfg.enable_format_guard = g_setting.analog.t1_format_guard;
    g_t1_ctrl.cfg.enable_chroma_rolloff = g_setting.analog.t1_chroma_rolloff;
    g_t1_ctrl.cfg.enable_peaking_coring = g_setting.analog.t1_peaking_coring;
    g_t1_ctrl.cfg.enable_contrast_headroom = g_setting.analog.t1_contrast_headroom;
    g_t1_ctrl.cfg.enable_discrete_fsm = g_setting.analog.t1_discrete_fsm;
    /* Use verified glitch-free FPGA 0x87 saturation register for chroma roll-off */
    g_t1_ctrl.cfg.use_fpga_sat_fallback = true;
    g_t1_ctrl.cfg.nominal_sat = (uint8_t)(g_setting.image.saturation << 2);
    g_t1_ctrl.noise_model.gpadc_floor = (float)g_setting.analog.gpadc_floor;
    g_t1_ctrl.noise_model.gpadc_per_db = (float)g_setting.analog.gpadc_per_db_x10 * 0.1f;
}

static void publish_ipc_locked(bool analog_active) {
    ap_ipc_state_t st;
    memset(&st, 0, sizeof(st));
    st.magic = AP_IPC_MAGIC;
    st.version = AP_IPC_VERSION;
    st.stamp_us = ap_ipc_now_us();
    st.analog_active = analog_active ? 1 : 0;
    st.is_pal = g_hw_stat.av_pal ? 1 : 0;
    st.cnr_db = g_t1_ctrl.cnr_env_db;
    st.fade_vol_db = g_t1_ctrl.fade_vol_db;
    st.vloss = ((g_t1_ctrl.last_tp_status & 0x80u) != 0) ? 1 : 0;
    st.hlock_ok = (((g_t1_ctrl.last_tp_status & 0x60u) == 0x60u) && !st.vloss) ? 1 : 0;

    /* DVR runs exactly the Tier 2 modules the user enabled (presets set these
     * flags). Any enabled module moves recording off the VI->VENC hardware
     * tunnel onto the CPU path, so nothing is forced on behind the user. */
    st.t2_agc_norm = g_setting.analog.t2_agc_norm ? 1 : 0;
    st.t2_line_slip = g_setting.analog.t2_line_slip ? 1 : 0;
    st.t2_click_map = g_setting.analog.t2_click_map ? 1 : 0;
    st.t2_mc_temporal = g_setting.analog.t2_mc_temporal ? 1 : 0;
    st.t2_chroma_map = g_setting.analog.t2_chroma_map ? 1 : 0;

    ap_ipc_write(&st);
}

void analog_ctrl_init(void) {
    pthread_mutex_lock(&g_ac_mutex);
    if (!g_ac_inited) {
        ap_t1_init(&g_t1_ctrl, NULL, (uint8_t)g_setting.source.analog_format);
        apply_settings_locked();
        g_ac_inited = true;
    }
    pthread_mutex_unlock(&g_ac_mutex);
}

void analog_ctrl_reset(uint8_t is_pal) {
    pthread_mutex_lock(&g_ac_mutex);
    if (!g_ac_inited) {
        ap_t1_init(&g_t1_ctrl, NULL, is_pal);
        g_ac_inited = true;
    } else {
        ap_t1_reset(&g_t1_ctrl, is_pal);
    }
    apply_settings_locked();
    publish_ipc_locked(true);
    pthread_mutex_unlock(&g_ac_mutex);
}

void analog_ctrl_sync_settings(void) {
    pthread_mutex_lock(&g_ac_mutex);
    if (!g_ac_inited) {
        ap_t1_init(&g_t1_ctrl, NULL, (uint8_t)g_setting.source.analog_format);
        g_ac_inited = true;
    }
    apply_settings_locked();
    publish_ipc_locked(g_hw_stat.source_mode == SOURCE_MODE_AV);
    pthread_mutex_unlock(&g_ac_mutex);
}

void analog_ctrl_publish_ipc(bool analog_active) {
    pthread_mutex_lock(&g_ac_mutex);
    if (g_ac_inited) {
        publish_ipc_locked(analog_active);
    }
    pthread_mutex_unlock(&g_ac_mutex);
}

void analog_ctrl_tick_rssi(void) {
    if (g_hw_stat.source_mode != SOURCE_MODE_AV)
        return;
    pthread_mutex_lock(&g_ac_mutex);
    if (!g_ac_inited) {
        ap_t1_init(&g_t1_ctrl, NULL, (uint8_t)g_hw_stat.av_pal);
        apply_settings_locked();
        g_ac_inited = true;
    }
    uint64_t now = monotonic_us();
    ap_reg_bus_t bus = get_hw_bus();
    ap_t1_tick_rssi(&g_t1_ctrl, &bus, now);

    /* 1 Hz raw telemetry so the GPADC0 -> CNR mapping can be fitted on hardware */
    if (now >= g_last_log_us + 1000000ULL) {
        g_last_log_us = now;
        int raw = (g_hw_stat.av_chid == 0) ? gpdac0_get() : -1;
        LOGI("analog_ctrl: gpadc0 raw=%d cnr=%.1f env=%.1f vol=%.2f lock=%.2f tp01=0x%02x state=%d",
             raw, g_t1_ctrl.cnr_raw_db, g_t1_ctrl.cnr_env_db, g_t1_ctrl.fade_vol_db,
             g_t1_ctrl.lock_integrity, g_t1_ctrl.last_tp_status, (int)g_t1_ctrl.state);
    }
    pthread_mutex_unlock(&g_ac_mutex);
}

int analog_ctrl_tick_ctrl(uint8_t *target_is_pal) {
    if (g_hw_stat.source_mode != SOURCE_MODE_AV)
        return 0;
    /* Tier 1 writes TP2825/FPGA registers. Hold hardware_mutex (same lock
     * order as Source_AV -> analog_ctrl_reset) so the writes never interleave
     * with a source switch, TP2825_init() or AV_Mode_Switch(); skip the tick
     * rather than stall the peripheral thread if a switch is in progress. */
    if (hardware_trylock() != 0)
        return 0;
    if (g_hw_stat.source_mode != SOURCE_MODE_AV) {
        hardware_unlock();
        return 0;
    }
    pthread_mutex_lock(&g_ac_mutex);
    if (!g_ac_inited) {
        ap_t1_init(&g_t1_ctrl, NULL, (uint8_t)g_hw_stat.av_pal);
        apply_settings_locked();
        g_ac_inited = true;
    }
    /* Keep the guard anchored to the format the hardware actually runs. The
     * stock AV_in_detect() path or a manual source switch can change av_pal
     * without going through the guard; a stale current_is_pal would make the
     * guard treat the live format as "opposite" and flip to the wrong one. */
    uint8_t hw_pal = g_hw_stat.av_pal ? 1 : 0;
    if (g_t1_ctrl.current_is_pal != hw_pal) {
        g_t1_ctrl.current_is_pal = hw_pal;
        g_t1_ctrl.fmt_evidence_ms = 0.0f;
    }

    uint64_t now = monotonic_us();
    ap_reg_bus_t bus = get_hw_bus();
    int fmt_sw = ap_t1_tick_ctrl(&g_t1_ctrl, &bus, now);
    if (fmt_sw == 1 && target_is_pal)
        *target_is_pal = g_t1_ctrl.current_is_pal;

    /* Publish live telemetry to /tmp/analog_meta.bin at ~10 Hz for record process */
    if (now >= g_last_ipc_us + 100000ULL) {
        g_last_ipc_us = now;
        publish_ipc_locked(true);
    }
    pthread_mutex_unlock(&g_ac_mutex);
    hardware_unlock();
    return fmt_sw;
}

void analog_ctrl_on_saturation_written(uint8_t reg_val) {
    pthread_mutex_lock(&g_ac_mutex);
    if (g_ac_inited) {
        g_t1_ctrl.cfg.nominal_sat = reg_val;
        g_t1_ctrl.cur_sat = reg_val;
    }
    pthread_mutex_unlock(&g_ac_mutex);
}
