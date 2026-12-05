#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <log/log.h>
#include <minIni.h>

#include "core/self_test.h"
#include "lang/language.h"
#include "ui/page_common.h"
#include "util/filesystem.h"
#include "util/system.h"

#define SETTINGS_INI_VERSION_UNKNOWN 0

setting_t g_setting;

const setting_t g_setting_defaults = {
    .scan = {
        .channel = 1,
    },
    .fans = {
        .top_speed = 4,
        .auto_mode = true,
    },
    .autoscan = {
        .status = SETTING_AUTOSCAN_STATUS_OFF,
        .last_source = SETTING_AUTOSCAN_SOURCE_AV_MODULE,
        .source = SETTING_AUTOSCAN_SOURCE_AV_MODULE,
    },
    .power = {
        .voltage = 3500,
        .display_voltage = true,
        .warning_type = SETTING_POWER_WARNING_TYPE_BOTH,
        .cell_count_mode = SETTING_POWER_CELL_COUNT_MODE_AUTO,
        .cell_count = 2,
        .osd_display_mode = SETTING_POWER_OSD_DISPLAY_MODE_TOTAL,
        .power_ana = false,
        .calibration_offset = 0,
    },
    .record = {
        .mode_manual = false,
        .format_ts = true,
        .osd = true,
        .audio = true,
        .audio_source = SETTING_RECORD_AUDIO_SOURCE_MIC,
        .naming = SETTING_NAMING_CONTIGUOUS,
    },
    .analog = {
        // Stock: no Tier 1 register writes and no Tier 2 DVR processing until
        // the features are bench-verified on hardware.
        .preset = SETTING_ANALOG_PRESET_STOCK,
        .t1_format_guard = false,
        .t1_chroma_rolloff = false,
        .t1_peaking_coring = false,
        .t1_contrast_headroom = false,
        .t1_discrete_fsm = false,
        .t2_agc_norm = false,
        .t2_line_slip = false,
        .t2_click_map = false,
        .t2_mc_temporal = false,
        .t2_chroma_map = false,
        .gpadc_floor = 620,
        .gpadc_per_db_x10 = 950,
    },
    .image = {
        .oled = 12,
        .brightness = 39,
        .saturation = 47,
        .contrast = 30,
        .auto_off = 1,
    },
    .ht = {
        .enable = false,
        .max_angle = 120,
        .acc_x = 0,
        .acc_y = 0,
        .acc_z = 0,
        .gyr_x = 0,
        .gyr_y = 0,
        .gyr_z = 0,
        .alarm_state = SETTING_HT_ALARM_STATE_OFF,
        .alarm_angle = 1300,
        .alarm_delay = 5,
        .alarm_pattern = SETTING_HT_ALARM_PATTERN_2SHORT,
        .alarm_on_arm = false,
        .alarm_on_video = false,
    },
    .elrs = {
        .enable = false,
    },
    .ease = {
        .no_dial = 0,
    },
    .osd = {
        .orbit = 2,
        .embedded_mode = EMBEDDED_4x3,
        .startup_visibility = SETTING_OSD_SHOW_AT_STARTUP_SHOW,
        .is_visible = true,
        .element = {
            // OSD_GOGGLE_TOPFAN_SPEED
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 160, .y = 0}, .mode_16_9 = {.x = 0, .y = 0}},
            },
            // OSD_GOGGLE_LATENCY_LOCK
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 200, .y = 0}, .mode_16_9 = {.x = 40, .y = 0}},
            },
            // OSD_GOGGLE_VTX_TEMP
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 240, .y = 0}, .mode_16_9 = {.x = 80, .y = 0}},
            },
            // OSD_GOGGLE_VRX_TEMP
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 280, .y = 0}, .mode_16_9 = {.x = 120, .y = 0}},
            },
            // OSD_GOGGLE_BATTERY_LOW
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 320, .y = 0}, .mode_16_9 = {.x = 160, .y = 0}},
            },
            // OSD_GOGGLE_BATTERY_VOLTAGE
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 360, .y = 0}, .mode_16_9 = {.x = 200, .y = 0}},
            },
            // OSD_GOGGLE_CLOCK_DATE
            {
                .show = false,
                .position = {.mode_4_3 = {.x = 360, .y = 24}, .mode_16_9 = {.x = 200, .y = 24}},
            },
            // OSD_GOGGLE_CLOCK_TIME
            {
                .show = false,
                .position = {.mode_4_3 = {.x = 580, .y = 24}, .mode_16_9 = {.x = 420, .y = 24}},
            },
            // OSD_GOGGLE_CHANNEL
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 580, .y = 0}, .mode_16_9 = {.x = 580, .y = 0}},
            },
            // OSD_GOGGLE_SD_REC
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 840, .y = 0}, .mode_16_9 = {.x = 1000, .y = 0}},
            },
            // OSD_GOGGLE_VLQ
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 880, .y = 0}, .mode_16_9 = {.x = 1040, .y = 0}},
            },
            // OSD_GOGGLE_ANT0
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 960, .y = 0}, .mode_16_9 = {.x = 1120, .y = 0}},
            },
            // OSD_GOGGLE_ANT1
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 920, .y = 0}, .mode_16_9 = {.x = 1080, .y = 0}},
            },
            // OSD_GOGGLE_ANT2
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 1040, .y = 0}, .mode_16_9 = {.x = 1200, .y = 0}},
            },
            // OSD_GOGGLE_ANT3
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 1000, .y = 0}, .mode_16_9 = {.x = 1160, .y = 0}},
            },
            // OSD_GOGGLE_TEMP_TOP
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 170, .y = 50}, .mode_16_9 = {.x = 170, .y = 50}},
            },
#if (0)
            // OSD_GOGGLE_TEMP_LEFT
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 270, .y = 50}, .mode_16_9 = {.x = 270, .y = 50}},
            },
            // OSD_GOGGLE_TEMP_RIGHT
            {
                .show = true,
                .position = {.mode_4_3 = {.x = 370, .y = 50}, .mode_16_9 = {.x = 370, .y = 50}},
            },
#endif
        },
    },
    .clock = {
        .year = 2023,
        .month = 3,
        .day = 28,
        .hour = 12,
        .min = 30,
        .sec = 30,
        .format = 0,
    },
    // Refer to `page_input.c`'s arrays `rollerFunctionPointers` and `btnFunctionPointers`
    .inputs = {
        .roller = 0,
        .left_click = 0,
        .left_press = 1,
        .right_click = 2,
        .right_press = 6,
        .right_double_click = 3,
    },
    .wifi = {
        .enable = false,
        .mode = 0,
        .clientid = {""},
        .ssid = {"HDZero", "MySSID"},
        .passwd = {"divimath", "MyPassword"},
        .dhcp = true,
        .ip_addr = "192.168.2.122",
        .netmask = "255.255.255.0",
        .gateway = "192.168.2.1",
        .dns = "192.168.2.1",
        .rf_channel = 6,
        .root_pw = "divimath",
        .ssh = false,
    },
    .storage = {
        .logging = false,
        .selftest = false,
    },
    .source = {
        .analog_format = SETTING_SOURCES_ANALOG_FORMAT_NTSC,
        .analog_channel = 33, // R1
        .hdzero_band = SETTING_SOURCES_HDZERO_BAND_RACEBAND,
        .hdzero_bw = SETTING_SOURCES_HDZERO_BW_WIDE,
        .analog_ratio = SETTING_SOURCES_ANALOG_RATIO_4_3,
    },
    .language = {
        .lang = LANG_ENGLISH_DEFAULT,
    },
    .is_pro = false,
};

int settings_put_osd_element_shown(bool show, char *config_name) {
    char setting_key[128];

    snprintf(setting_key, sizeof(setting_key), "element_%s_show", config_name);
    return settings_put_bool("osd", setting_key, show);
}

int settings_put_osd_element_pos_x(const setting_osd_goggle_element_positions_t *pos, char *config_name) {
    char setting_key[128];
    int ret = 0;

    snprintf(setting_key, sizeof(setting_key), "element_%s_pos_4_3_x", config_name);
    ret = ini_putl("osd", setting_key, pos->mode_4_3.x, SETTING_INI);
    snprintf(setting_key, sizeof(setting_key), "element_%s_pos_16_9_x", config_name);
    ret &= ini_putl("osd", setting_key, pos->mode_16_9.x, SETTING_INI);
    return ret;
}

int settings_put_osd_element_pos_y(const setting_osd_goggle_element_positions_t *pos, char *config_name) {
    char setting_key[128];
    int ret = 0;

    snprintf(setting_key, sizeof(setting_key), "element_%s_pos_4_3_y", config_name);
    ret = ini_putl("osd", setting_key, pos->mode_4_3.y, SETTING_INI);
    snprintf(setting_key, sizeof(setting_key), "element_%s_pos_16_9_y", config_name);
    ret &= ini_putl("osd", setting_key, pos->mode_16_9.y, SETTING_INI);
    return ret;
}

int settings_put_osd_element(const setting_osd_goggle_element_t *element, char *config_name) {
    int ret = 0;

    ret = settings_put_osd_element_shown(element->show, config_name);
    ret &= settings_put_osd_element_pos_x(&element->position, config_name);
    ret &= settings_put_osd_element_pos_y(&element->position, config_name);
    return ret;
}

static bool parse_long_value(const char *value, long *out) {
    if (!value || value[0] == '\0') {
        return false;
    }
    // Same base rule as minIni ini_getl(): hex if the 2nd char is x/X, else
    // decimal. (Base 0 would read a leading-zero value such as "010" as octal.)
    int base = (value[1] == 'x' || value[1] == 'X') ? 16 : 10;
    char *end = NULL;
    long v = strtol(value, &end, base);
    if (end == value) {
        return false;
    }
    *out = v;
    return true;
}

static bool parse_bool_value(const char *value) {
    return value != NULL && strcmp(value, "true") == 0;
}

typedef struct {
    bool has_osd_is_visible;
    bool osd_is_visible;
    bool has_lang;
    long lang;
} settings_browse_ctx_t;

typedef struct {
    osd_goggle_element_e id;
    const char *name;
} osd_element_key_map_t;

static const osd_element_key_map_t osd_element_key_map[] = {
    {OSD_GOGGLE_TOPFAN_SPEED, "topfan_speed"},
    {OSD_GOGGLE_LATENCY_LOCK, "latency_lock"},
    {OSD_GOGGLE_VTX_TEMP, "vtx_temp"},
    {OSD_GOGGLE_VRX_TEMP, "vrx_temp"},
    {OSD_GOGGLE_BATTERY_LOW, "battery_low"},
    {OSD_GOGGLE_BATTERY_VOLTAGE, "battery_voltage"},
    {OSD_GOGGLE_CLOCK_DATE, "clock_date"},
    {OSD_GOGGLE_CLOCK_TIME, "clock_time"},
    {OSD_GOGGLE_CHANNEL, "channel"},
    {OSD_GOGGLE_SD_REC, "sd_rec"},
    {OSD_GOGGLE_VLQ, "vlq"},
    {OSD_GOGGLE_ANT0, "ant0"},
    {OSD_GOGGLE_ANT1, "ant1"},
    {OSD_GOGGLE_ANT2, "ant2"},
    {OSD_GOGGLE_ANT3, "ant3"},
    {OSD_GOGGLE_TEMP_TOP, "goggle_temp_top"},
};

static void settings_parse_osd_element_key(const char *key, const char *value) {
    // Expected format: element_<config_name>_(show|pos_4_3_x|pos_4_3_y|pos_16_9_x|pos_16_9_y)
    if (strncasecmp(key, "element_", 8) != 0) {
        return;
    }
    const char *rest = key + 8;
    for (size_t i = 0; i < sizeof(osd_element_key_map) / sizeof(osd_element_key_map[0]); i++) {
        size_t nlen = strlen(osd_element_key_map[i].name);
        if (strncasecmp(rest, osd_element_key_map[i].name, nlen) == 0 && rest[nlen] == '_') {
            const char *suffix = rest + nlen + 1;
            setting_osd_goggle_element_t *el = &g_setting.osd.element[osd_element_key_map[i].id];
            long v;
            if (strcasecmp(suffix, "show") == 0) {
                el->show = parse_bool_value(value);
            } else if (strcasecmp(suffix, "pos_4_3_x") == 0 && parse_long_value(value, &v)) {
                el->position.mode_4_3.x = (int)v;
            } else if (strcasecmp(suffix, "pos_4_3_y") == 0 && parse_long_value(value, &v)) {
                el->position.mode_4_3.y = (int)v;
            } else if (strcasecmp(suffix, "pos_16_9_x") == 0 && parse_long_value(value, &v)) {
                el->position.mode_16_9.x = (int)v;
            } else if (strcasecmp(suffix, "pos_16_9_y") == 0 && parse_long_value(value, &v)) {
                el->position.mode_16_9.y = (int)v;
            }
            return;
        }
    }
}

static int settings_browse_cb(const char *section, const char *key, const char *value, void *user_data) {
    settings_browse_ctx_t *ctx = (settings_browse_ctx_t *)user_data;
    long v = 0;

    if (strcasecmp(section, "scan") == 0) {
        if (strcasecmp(key, "channel") == 0 && parse_long_value(value, &v))
            g_setting.scan.channel = (int)v;
    } else if (strcasecmp(section, "fans") == 0) {
        if (strcasecmp(key, "auto") == 0)
            g_setting.fans.auto_mode = parse_bool_value(value);
        else if (strcasecmp(key, "top_speed") == 0 && parse_long_value(value, &v))
            g_setting.fans.top_speed = (uint8_t)v;
    } else if (strcasecmp(section, "source") == 0) {
        if (strcasecmp(key, "analog_format") == 0 && parse_long_value(value, &v))
            g_setting.source.analog_format = (setting_sources_analog_format_t)v;
        else if (strcasecmp(key, "analog_ratio") == 0 && parse_long_value(value, &v))
            g_setting.source.analog_ratio = (setting_sources_analog_ratio_t)v;
        else if (strcasecmp(key, "hdzero_band") == 0 && parse_long_value(value, &v))
            g_setting.source.hdzero_band = (setting_sources_hdzero_band_t)v;
        else if (strcasecmp(key, "hdzero_bw") == 0 && parse_long_value(value, &v))
            g_setting.source.hdzero_bw = (setting_sources_hdzero_bw_t)v;
        else if (strcasecmp(key, "analog_channel") == 0 && parse_long_value(value, &v))
            g_setting.source.analog_channel = (uint8_t)v;
    } else if (strcasecmp(section, "autoscan") == 0) {
        if (strcasecmp(key, "status") == 0 && parse_long_value(value, &v))
            g_setting.autoscan.status = (setting_autoscan_status_t)v;
        else if (strcasecmp(key, "source") == 0 && parse_long_value(value, &v))
            g_setting.autoscan.source = (setting_autoscan_source_t)v;
        else if (strcasecmp(key, "last_source") == 0 && parse_long_value(value, &v))
            g_setting.autoscan.last_source = (setting_autoscan_source_t)v;
    } else if (strcasecmp(section, "osd") == 0) {
        if (strcasecmp(key, "orbit") == 0 && parse_long_value(value, &v))
            g_setting.osd.orbit = (int)v;
        else if (strcasecmp(key, "embedded_mode") == 0 && parse_long_value(value, &v))
            g_setting.osd.embedded_mode = (setting_osd_embedded_mode_t)v;
        else if (strcasecmp(key, "startup_visibility") == 0 && parse_long_value(value, &v))
            g_setting.osd.startup_visibility = (setting_osd_show_at_startup_t)v;
        else if (strcasecmp(key, "is_visible") == 0) {
            ctx->has_osd_is_visible = true;
            ctx->osd_is_visible = parse_bool_value(value);
        } else {
            settings_parse_osd_element_key(key, value);
        }
    } else if (strcasecmp(section, "power") == 0) {
        if (strcasecmp(key, "voltage_mv") == 0 && parse_long_value(value, &v))
            g_setting.power.voltage = (int)v;
        else if (strcasecmp(key, "warning_type") == 0 && parse_long_value(value, &v))
            g_setting.power.warning_type = (setting_power_warning_type_t)v;
        else if (strcasecmp(key, "cell_count_mode") == 0 && parse_long_value(value, &v))
            g_setting.power.cell_count_mode = (setting_power_cell_count_mode_t)v;
        else if (strcasecmp(key, "cell_count") == 0 && parse_long_value(value, &v))
            g_setting.power.cell_count = (int)v;
        else if (strcasecmp(key, "osd_display_mode") == 0 && parse_long_value(value, &v))
            g_setting.power.osd_display_mode = (setting_power_osd_display_mode_t)v;
        else if (strcasecmp(key, "power_ana_rx") == 0 && parse_long_value(value, &v))
            g_setting.power.power_ana = (v != 0);
        else if (strcasecmp(key, "calibration_offset_mv") == 0 && parse_long_value(value, &v))
            g_setting.power.calibration_offset = (int)v;
    } else if (strcasecmp(section, "record") == 0) {
        if (strcasecmp(key, "mode_manual") == 0)
            g_setting.record.mode_manual = parse_bool_value(value);
        else if (strcasecmp(key, "format_ts") == 0)
            g_setting.record.format_ts = parse_bool_value(value);
        else if (strcasecmp(key, "osd") == 0)
            g_setting.record.osd = parse_bool_value(value);
        else if (strcasecmp(key, "audio") == 0)
            g_setting.record.audio = parse_bool_value(value);
        else if (strcasecmp(key, "audio_source") == 0 && parse_long_value(value, &v))
            g_setting.record.audio_source = (setting_record_audio_source_t)v;
        else if (strcasecmp(key, "naming") == 0 && parse_long_value(value, &v))
            g_setting.record.naming = (setting_record_naming_t)v;
    } else if (strcasecmp(section, "image") == 0) {
        if (strcasecmp(key, "oled") == 0 && parse_long_value(value, &v))
            g_setting.image.oled = (uint8_t)v;
        else if (strcasecmp(key, "brightness") == 0 && parse_long_value(value, &v))
            g_setting.image.brightness = (uint8_t)v;
        else if (strcasecmp(key, "saturation") == 0 && parse_long_value(value, &v))
            g_setting.image.saturation = (uint8_t)v;
        else if (strcasecmp(key, "contrast") == 0 && parse_long_value(value, &v))
            g_setting.image.contrast = (uint8_t)v;
        else if (strcasecmp(key, "auto_off") == 0 && parse_long_value(value, &v))
            g_setting.image.auto_off = (uint8_t)v;
    } else if (strcasecmp(section, "ht") == 0) {
        if (strcasecmp(key, "enable") == 0)
            g_setting.ht.enable = parse_bool_value(value);
        else if (strcasecmp(key, "max_angle") == 0 && parse_long_value(value, &v))
            g_setting.ht.max_angle = (int)v;
        else if (strcasecmp(key, "acc_x") == 0 && parse_long_value(value, &v))
            g_setting.ht.acc_x = (int32_t)v;
        else if (strcasecmp(key, "acc_y") == 0 && parse_long_value(value, &v))
            g_setting.ht.acc_y = (int32_t)v;
        else if (strcasecmp(key, "acc_z") == 0 && parse_long_value(value, &v))
            g_setting.ht.acc_z = (int32_t)v;
        else if (strcasecmp(key, "gyr_x") == 0 && parse_long_value(value, &v))
            g_setting.ht.gyr_x = (int32_t)v;
        else if (strcasecmp(key, "gyr_y") == 0 && parse_long_value(value, &v))
            g_setting.ht.gyr_y = (int32_t)v;
        else if (strcasecmp(key, "gyr_z") == 0 && parse_long_value(value, &v))
            g_setting.ht.gyr_z = (int32_t)v;
        else if (strcasecmp(key, "alarm_state") == 0 && parse_long_value(value, &v))
            g_setting.ht.alarm_state = (setting_ht_alarm_state_t)v;
        else if (strcasecmp(key, "alarm_angle") == 0 && parse_long_value(value, &v))
            g_setting.ht.alarm_angle = (int)v;
    } else if (strcasecmp(section, "elrs") == 0) {
        if (strcasecmp(key, "enable") == 0)
            g_setting.elrs.enable = parse_bool_value(value);
    } else if (strcasecmp(section, "clock") == 0) {
        if (strcasecmp(key, "year") == 0 && parse_long_value(value, &v))
            g_setting.clock.year = (int)v;
        else if (strcasecmp(key, "month") == 0 && parse_long_value(value, &v))
            g_setting.clock.month = (int)v;
        else if (strcasecmp(key, "day") == 0 && parse_long_value(value, &v))
            g_setting.clock.day = (int)v;
        else if (strcasecmp(key, "hour") == 0 && parse_long_value(value, &v))
            g_setting.clock.hour = (int)v;
        else if (strcasecmp(key, "min") == 0 && parse_long_value(value, &v))
            g_setting.clock.min = (int)v;
        else if (strcasecmp(key, "sec") == 0 && parse_long_value(value, &v))
            g_setting.clock.sec = (int)v;
        else if (strcasecmp(key, "format") == 0 && parse_long_value(value, &v))
            g_setting.clock.format = (int)v;
    } else if (strcasecmp(section, "inputs") == 0) {
        if (strcasecmp(key, "roller") == 0 && parse_long_value(value, &v))
            g_setting.inputs.roller = (uint16_t)v;
        else if (strcasecmp(key, "left_click") == 0 && parse_long_value(value, &v))
            g_setting.inputs.left_click = (uint16_t)v;
        else if (strcasecmp(key, "left_press") == 0 && parse_long_value(value, &v))
            g_setting.inputs.left_press = (uint16_t)v;
        else if (strcasecmp(key, "right_click") == 0 && parse_long_value(value, &v))
            g_setting.inputs.right_click = (uint16_t)v;
        else if (strcasecmp(key, "right_press") == 0 && parse_long_value(value, &v))
            g_setting.inputs.right_press = (uint16_t)v;
        else if (strcasecmp(key, "right_double_click") == 0 && parse_long_value(value, &v))
            g_setting.inputs.right_double_click = (uint16_t)v;
    } else if (strcasecmp(section, "wifi") == 0) {
        if (strcasecmp(key, "enable") == 0)
            g_setting.wifi.enable = parse_bool_value(value);
        else if (strcasecmp(key, "mode") == 0 && parse_long_value(value, &v))
            g_setting.wifi.mode = (uint8_t)v;
        else if (strcasecmp(key, "clientid") == 0)
            snprintf(g_setting.wifi.clientid, sizeof(g_setting.wifi.clientid), "%s", value);
        else if (strcasecmp(key, "ap_ssid") == 0)
            snprintf(g_setting.wifi.ssid[0], sizeof(g_setting.wifi.ssid[0]), "%s", value);
        else if (strcasecmp(key, "ap_passwd") == 0)
            snprintf(g_setting.wifi.passwd[0], sizeof(g_setting.wifi.passwd[0]), "%s", value);
        else if (strcasecmp(key, "sta_ssid") == 0)
            snprintf(g_setting.wifi.ssid[1], sizeof(g_setting.wifi.ssid[1]), "%s", value);
        else if (strcasecmp(key, "sta_passwd") == 0)
            snprintf(g_setting.wifi.passwd[1], sizeof(g_setting.wifi.passwd[1]), "%s", value);
        else if (strcasecmp(key, "dhcp") == 0)
            g_setting.wifi.dhcp = parse_bool_value(value);
        else if (strcasecmp(key, "ip_addr") == 0)
            snprintf(g_setting.wifi.ip_addr, sizeof(g_setting.wifi.ip_addr), "%s", value);
        else if (strcasecmp(key, "netmask") == 0)
            snprintf(g_setting.wifi.netmask, sizeof(g_setting.wifi.netmask), "%s", value);
        else if (strcasecmp(key, "gateway") == 0)
            snprintf(g_setting.wifi.gateway, sizeof(g_setting.wifi.gateway), "%s", value);
        else if (strcasecmp(key, "dns") == 0)
            snprintf(g_setting.wifi.dns, sizeof(g_setting.wifi.dns), "%s", value);
        else if (strcasecmp(key, "rf_channel") == 0 && parse_long_value(value, &v))
            g_setting.wifi.rf_channel = (uint8_t)v;
        else if (strcasecmp(key, "root_pw") == 0)
            snprintf(g_setting.wifi.root_pw, sizeof(g_setting.wifi.root_pw), "%s", value);
        else if (strcasecmp(key, "ssh") == 0)
            g_setting.wifi.ssh = parse_bool_value(value);
    } else if (strcasecmp(section, "storage") == 0) {
        if (strcasecmp(key, "logging") == 0)
            g_setting.storage.logging = parse_bool_value(value);
    } else if (strcasecmp(section, "analog") == 0) {
        if (strcasecmp(key, "preset") == 0 && parse_long_value(value, &v))
            g_setting.analog.preset = (setting_analog_preset_t)v;
        else if (strcasecmp(key, "t1_format_guard") == 0)
            g_setting.analog.t1_format_guard = parse_bool_value(value);
        else if (strcasecmp(key, "t1_chroma_rolloff") == 0)
            g_setting.analog.t1_chroma_rolloff = parse_bool_value(value);
        else if (strcasecmp(key, "t1_peaking_coring") == 0)
            g_setting.analog.t1_peaking_coring = parse_bool_value(value);
        else if (strcasecmp(key, "t1_contrast_headroom") == 0)
            g_setting.analog.t1_contrast_headroom = parse_bool_value(value);
        else if (strcasecmp(key, "t1_discrete_fsm") == 0)
            g_setting.analog.t1_discrete_fsm = parse_bool_value(value);
        else if (strcasecmp(key, "t2_agc_norm") == 0)
            g_setting.analog.t2_agc_norm = parse_bool_value(value);
        else if (strcasecmp(key, "t2_line_slip") == 0)
            g_setting.analog.t2_line_slip = parse_bool_value(value);
        else if (strcasecmp(key, "t2_click_map") == 0)
            g_setting.analog.t2_click_map = parse_bool_value(value);
        else if (strcasecmp(key, "t2_mc_temporal") == 0)
            g_setting.analog.t2_mc_temporal = parse_bool_value(value);
        else if (strcasecmp(key, "t2_chroma_map") == 0)
            g_setting.analog.t2_chroma_map = parse_bool_value(value);
        else if (strcasecmp(key, "gpadc_floor") == 0 && parse_long_value(value, &v))
            g_setting.analog.gpadc_floor = (int)v;
        else if (strcasecmp(key, "gpadc_per_db_x10") == 0 && parse_long_value(value, &v) && v > 0)
            g_setting.analog.gpadc_per_db_x10 = (int)v;
    } else if (strcasecmp(section, "language") == 0) {
        if (strcasecmp(key, "lang") == 0 && parse_long_value(value, &v)) {
            ctx->has_lang = true;
            ctx->lang = v;
        }
    }

    return 1;
}

bool settings_get_bool(char *section, char *key, bool default_val) {
    char buf[128];

    ini_gets(section, key, default_val ? "true" : "false", buf, sizeof(buf), SETTING_INI);
    return strcmp(buf, "true") == 0;
}

int settings_put_bool(char *section, char *key, bool value) {
    return ini_puts(section, key, value ? "true" : "false", SETTING_INI);
}

void settings_reset(void) {
    unlink(SETTING_INI);
    FILE *fp = fopen(SETTING_INI, "w");
    if (fp) {
        fclose(fp);
    }
    ini_putl("settings", "file_version", SETTING_INI_VERSION, SETTING_INI);
}

void settings_init(void) {
    // check if backup of old settings file exists after goggle update
    if (fs_file_exists("/mnt/UDISK/setting.ini")) {
        char buf[256];
        snprintf(buf, sizeof(buf), "cp -f /mnt/UDISK/setting.ini %s", SETTING_INI);
        system_exec(buf);
        usleep(10);
        unlink("/mnt/UDISK/setting.ini");
    }

    int file_version = ini_getl("settings", "file_version", SETTINGS_INI_VERSION_UNKNOWN, SETTING_INI);
    if (file_version != SETTING_INI_VERSION)
        settings_reset();
}

void settings_load(void) {
    // Initialize all fields to defaults, then populate from SETTING_INI in a
    // single sequential read pass (replaces ~160 separate open/scan/close passes
    // on JFFS2 flash).
    g_setting = g_setting_defaults;

    settings_browse_ctx_t ctx = {0};
    ini_browse(settings_browse_cb, &ctx, SETTING_INI);

    switch (g_setting.osd.startup_visibility) {
    default:
    case SETTING_OSD_SHOW_AT_STARTUP_SHOW:
        g_setting.osd.is_visible = true;
        // Avoid rewriting SETTING_INI on JFFS2 every boot when the stored value already matches.
        if (!ctx.has_osd_is_visible || ctx.osd_is_visible != true) {
            settings_put_bool("osd", "is_visible", g_setting.osd.is_visible);
        }
        break;
    case SETTING_OSD_SHOW_AT_STARTUP_HIDE:
        g_setting.osd.is_visible = false;
        if (!ctx.has_osd_is_visible || ctx.osd_is_visible != false) {
            settings_put_bool("osd", "is_visible", g_setting.osd.is_visible);
        }
        break;
    case SETTING_OSD_SHOW_AT_STARTUP_LAST:
        g_setting.osd.is_visible = ctx.has_osd_is_visible ? ctx.osd_is_visible : g_setting_defaults.osd.is_visible;
        break;
    }

    // no dial under video mode
    g_setting.ease.no_dial = fs_file_exists(NO_DIAL_FILE);

    // language
    if (!language_config() && ctx.has_lang) {
        g_setting.language.lang = (uint16_t)ctx.lang;
    }

    // Check
    if (fs_file_exists(SELF_TEST_FILE)) {
        unlink(SELF_TEST_FILE);
        if (log_file_open(SELF_TEST_FILE)) {
            g_setting.storage.logging = true;
            g_setting.storage.selftest = true;
        }
    } else if (g_setting.storage.logging) {
        unlink(APP_LOG_FILE);
        g_setting.storage.logging = log_file_open(APP_LOG_FILE);
    }

// is_pro
#ifdef EMULATOR_BUILD
    g_setting.is_pro = true;
#else
    char buf[64];
    char value_str[2] = {0};
    fs_printf("/sys/class/gpio/export", "%d", GPIO_IS_PRO);
    sprintf(buf, "/sys/class/gpio/gpio%d/direction", GPIO_IS_PRO);
    fs_printf(buf, "in");
    // Keep upstream's 100ms settle time before reading the Pro/Lite strap. A
    // shorter delay was never verified on hardware, and misdetecting a Pro as
    // Lite silently removes the WiFi/ELRS pages. Shorten only after measuring.
    usleep(1000 * 100);
    sprintf(buf, "/sys/class/gpio/gpio%d/value", GPIO_IS_PRO);
    FILE *fp = fopen(buf, "r");
    if (!fp) {
        return;
    }
    if (fgets(value_str, sizeof(value_str), fp) == NULL) {
        LOGE("Failed to read GPIO_IS_PRO");
        fclose(fp);
        return;
    }
    fclose(fp);
    if (atoi(value_str)) {
        LOGI("IS NOT PRO");
    } else {
        g_setting.is_pro = true;
        LOGI("IS PRO");
    }
#endif
}
