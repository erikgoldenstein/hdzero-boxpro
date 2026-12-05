#include "page_analog.h"

#include <stdio.h>
#include <stdlib.h>

#include <minIni.h>

#include "analog_pipe/analog_pipe.h"
#include "core/common.hh"
#include "core/settings.h"
#include "driver/analog_ctrl.h"
#include "driver/hardware.h"
#include "lang/language.h"
#include "page_common.h"
#include "ui/ui_style.h"

enum {
    ROW_PRESET = 0,
    ROW_LATENCY,
    ROW_T1_FORMAT_GUARD,
    ROW_T1_CHROMA_ROLLOFF,
    ROW_T1_PEAKING_CORING,
    ROW_T1_CONTRAST_HEADROOM,
    ROW_T1_DISCRETE_FSM,
    ROW_T2_AGC_NORM,
    ROW_T2_LINE_SLIP,
    ROW_T2_CLICK_MAP,
    ROW_T2_MC_TEMPORAL,
    ROW_T2_CHROMA_MAP,
    ROW_BACK,

    ROW_ANALOG_COUNT
};

static btn_group_t btn_preset;
static btn_group_t btn_t1_format_guard;
static btn_group_t btn_t1_chroma_rolloff;
static btn_group_t btn_t1_peaking_coring;
static btn_group_t btn_t1_contrast_headroom;
static btn_group_t btn_t1_discrete_fsm;
static btn_group_t btn_t2_agc_norm;
static btn_group_t btn_t2_line_slip;
static btn_group_t btn_t2_click_map;
static btn_group_t btn_t2_mc_temporal;
static btn_group_t btn_t2_chroma_map;

static lv_obj_t *label_latency = NULL;
static lv_obj_t *label_note = NULL;

static int preset_to_ui(setting_analog_preset_t preset);

static lv_coord_t col_dsc[] = {70, 190, 115, 115, 115, 115, LV_GRID_TEMPLATE_LAST};
static lv_coord_t row_dsc[] = {34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 46, LV_GRID_TEMPLATE_LAST};

void page_analog_get_selection(ap_module_selection_t *out) {
    if (!out)
        return;
    out->is_pal = (g_setting.source.analog_format == SETTING_SOURCES_ANALOG_FORMAT_PAL);
    out->t1_format_guard = g_setting.analog.t1_format_guard;
    out->t1_chroma_rolloff = g_setting.analog.t1_chroma_rolloff;
    out->t1_peaking_coring = g_setting.analog.t1_peaking_coring;
    out->t1_contrast_headroom = g_setting.analog.t1_contrast_headroom;
    out->t1_discrete_fsm = g_setting.analog.t1_discrete_fsm;
    out->t2_agc_norm = g_setting.analog.t2_agc_norm;
    out->t2_line_slip = g_setting.analog.t2_line_slip;
    out->t2_click_map = g_setting.analog.t2_click_map;
    out->t2_mc_temporal = g_setting.analog.t2_mc_temporal;
    out->t2_chroma_map = g_setting.analog.t2_chroma_map;
}

static void save_all_analog_settings(void) {
    ini_putl("analog", "preset", (long)g_setting.analog.preset, SETTING_INI);
    settings_put_bool("analog", "t1_format_guard", g_setting.analog.t1_format_guard);
    settings_put_bool("analog", "t1_chroma_rolloff", g_setting.analog.t1_chroma_rolloff);
    settings_put_bool("analog", "t1_peaking_coring", g_setting.analog.t1_peaking_coring);
    settings_put_bool("analog", "t1_contrast_headroom", g_setting.analog.t1_contrast_headroom);
    settings_put_bool("analog", "t1_discrete_fsm", g_setting.analog.t1_discrete_fsm);
    settings_put_bool("analog", "t2_agc_norm", g_setting.analog.t2_agc_norm);
    settings_put_bool("analog", "t2_line_slip", g_setting.analog.t2_line_slip);
    settings_put_bool("analog", "t2_click_map", g_setting.analog.t2_click_map);
    settings_put_bool("analog", "t2_mc_temporal", g_setting.analog.t2_mc_temporal);
    settings_put_bool("analog", "t2_chroma_map", g_setting.analog.t2_chroma_map);
}

static void sync_ui_from_settings(void) {
    btn_group_set_sel(&btn_preset, preset_to_ui(g_setting.analog.preset));

    btn_group_set_sel(&btn_t1_format_guard, g_setting.analog.t1_format_guard ? 0 : 1);
    btn_group_set_sel(&btn_t1_chroma_rolloff, g_setting.analog.t1_chroma_rolloff ? 0 : 1);
    btn_group_set_sel(&btn_t1_peaking_coring, g_setting.analog.t1_peaking_coring ? 0 : 1);
    btn_group_set_sel(&btn_t1_contrast_headroom, g_setting.analog.t1_contrast_headroom ? 0 : 1);
    btn_group_set_sel(&btn_t1_discrete_fsm, g_setting.analog.t1_discrete_fsm ? 0 : 1);

    btn_group_set_sel(&btn_t2_agc_norm, g_setting.analog.t2_agc_norm ? 0 : 1);
    btn_group_set_sel(&btn_t2_line_slip, g_setting.analog.t2_line_slip ? 0 : 1);
    btn_group_set_sel(&btn_t2_click_map, g_setting.analog.t2_click_map ? 0 : 1);
    btn_group_set_sel(&btn_t2_mc_temporal, g_setting.analog.t2_mc_temporal ? 0 : 1);
    btn_group_set_sel(&btn_t2_chroma_map, g_setting.analog.t2_chroma_map ? 0 : 1);

    if (label_latency) {
        ap_module_selection_t sel;
        ap_selection_summary_t sum;
        page_analog_get_selection(&sel);
        ap_summarize_selection(&sel, &sum);

        /* Live view is always FPGA direct; Tier 2 only post-processes DVR. */
        char buf[160];
        const char *fmt_str = sel.is_pal ? "PAL 50Hz" : "NTSC 60Hz";
        if (!sum.dvr_uses_cpu_path) {
            snprintf(buf, sizeof(buf), "#00FF00 Live +0 ms# (FPGA direct, %s), DVR hw", fmt_str);
        } else {
            snprintf(buf, sizeof(buf), "#00FF00 Live +0 ms# (%s), #FFD700 DVR %u mod CPU#",
                     fmt_str, (unsigned)sum.dvr_modules);
        }
        lv_label_set_text(label_latency, buf);

        if (label_note) {
            if (sum.subopt_mc_noclick) {
                lv_label_set_text(label_note,
                                  "#FF8800 Tip: Enable Click MAP with MC Temporal so clicks do not smear into temporal state.#");
            } else {
                lv_label_set_text(label_note,
                                  "Stock = off. Race = format guard + chroma/contrast roll-off. Pretty = Race + T2 on DVR "
                                  "recordings (live view unchanged; heavy modules are shed if the CPU falls behind). "
                                  "(exp) = unverified registers. Editing any module switches to Custom.");
            }
        }
    }
}

/* Preset button order on screen: Stock, Race, Pretty, Custom. The enum keeps
 * its stored values (STOCK was appended) so existing setting.ini files load. */
static const setting_analog_preset_t preset_by_ui[] = {
    SETTING_ANALOG_PRESET_STOCK,
    SETTING_ANALOG_PRESET_RACE,
    SETTING_ANALOG_PRESET_PRETTY,
    SETTING_ANALOG_PRESET_CUSTOM,
};

static int preset_to_ui(setting_analog_preset_t preset) {
    for (int i = 0; i < (int)(sizeof(preset_by_ui) / sizeof(preset_by_ui[0])); i++) {
        if (preset_by_ui[i] == preset)
            return i;
    }
    return 0;
}

static void set_t1(bool guard, bool chroma, bool contrast, bool peaking, bool fsm) {
    g_setting.analog.t1_format_guard = guard;
    g_setting.analog.t1_chroma_rolloff = chroma;
    g_setting.analog.t1_contrast_headroom = contrast;
    g_setting.analog.t1_peaking_coring = peaking;
    g_setting.analog.t1_discrete_fsm = fsm;
}

static void set_t2(bool on) {
    g_setting.analog.t2_agc_norm = on;
    g_setting.analog.t2_line_slip = on;
    g_setting.analog.t2_click_map = on;
    g_setting.analog.t2_mc_temporal = on;
    g_setting.analog.t2_chroma_map = on;
}

static void apply_preset(setting_analog_preset_t preset) {
    g_setting.analog.preset = preset;
    if (preset == SETTING_ANALOG_PRESET_STOCK) {
        /* Stock firmware behaviour: no Tier 1 register writes, no Tier 2 DVR work */
        set_t1(false, false, false, false, false);
        set_t2(false);
    } else if (preset == SETTING_ANALOG_PRESET_RACE) {
        /* Tier 1 limited to known registers (FPGA 0x87 saturation, TP2825 0x11
         * contrast) plus the format guard. Peaking/coring (TP2825 0x14/0x15)
         * and the sync/AGC FSM (TP2825 0x05/0x28) are unverified register
         * guesses and stay Custom-only experiments. */
        set_t1(true, true, true, false, false);
        set_t2(false);
    } else if (preset == SETTING_ANALOG_PRESET_PRETTY) {
        /* Race + Tier 2 post-processing on DVR recordings (live view unchanged) */
        set_t1(true, true, true, false, false);
        set_t2(true);
    }
    save_all_analog_settings();
    analog_ctrl_sync_settings();
    sync_ui_from_settings();
}

static lv_obj_t *page_analog_create(lv_obj_t *parent, panel_arr_t *arr) {
    char buf[128];
    lv_obj_t *page = lv_menu_page_create(parent, NULL);
    lv_obj_clear_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(page, 780, 600);
    lv_obj_add_style(page, &style_subpage, LV_PART_MAIN);
    lv_obj_set_style_pad_top(page, 38, 0);

    lv_obj_t *section = lv_menu_section_create(page);
    lv_obj_add_style(section, &style_submenu, LV_PART_MAIN);
    lv_obj_set_size(section, 780, 600);

    snprintf(buf, sizeof(buf), "%s:", _lang("Analog"));
    create_text(NULL, section, false, buf, LV_MENU_ITEM_BUILDER_VARIANT_2);

    lv_obj_t *cont = lv_obj_create(section);
    lv_obj_set_size(cont, 780, 560);
    lv_obj_set_pos(cont, 0, 0);
    lv_obj_set_layout(cont, LV_LAYOUT_GRID);
    lv_obj_clear_flag(cont, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_style(cont, &style_context, LV_PART_MAIN);

    lv_obj_set_style_grid_column_dsc_array(cont, col_dsc, 0);
    lv_obj_set_style_grid_row_dsc_array(cont, row_dsc, 0);

    create_select_item(arr, cont);
    /* Row 1 (Predicted Latency readout) is non-selectable */
    lv_obj_clear_flag(arr->panel[ROW_LATENCY], FLAG_SELECTABLE);

    const lv_font_t *f14 = &lv_font_montserrat_14;
    create_btn_group_item_compact(&btn_preset, cont, 4, _lang("Preset"),
                                  _lang("Stock"), _lang("Race"), _lang("Pretty"), _lang("Custom"),
                                  ROW_PRESET, 34, 80, f14);

    create_label_item_compact(cont, _lang("Latency"), 1, ROW_LATENCY, 1, 34,
                              LV_TEXT_ALIGN_LEFT, LV_GRID_ALIGN_START, f14);
    label_latency = create_label_item_compact(cont, "", 2, ROW_LATENCY, 4, 34,
                                              LV_TEXT_ALIGN_LEFT, LV_GRID_ALIGN_START, f14);
    lv_obj_set_width(label_latency, 420);

    /* Tier 1 (0 ms live hardware control) */
    create_btn_group_item_compact(&btn_t1_format_guard, cont, 2, "T1 Format Guard",
                                  _lang("On"), _lang("Off"), "", "", ROW_T1_FORMAT_GUARD, 34, 80, f14);
    create_btn_group_item_compact(&btn_t1_chroma_rolloff, cont, 2, "T1 Chroma Roll-Off",
                                  _lang("On"), _lang("Off"), "", "", ROW_T1_CHROMA_ROLLOFF, 34, 80, f14);
    create_btn_group_item_compact(&btn_t1_peaking_coring, cont, 2, "T1 Peak/Coring (exp)",
                                  _lang("On"), _lang("Off"), "", "", ROW_T1_PEAKING_CORING, 34, 80, f14);
    create_btn_group_item_compact(&btn_t1_contrast_headroom, cont, 2, "T1 Contrast Headrm",
                                  _lang("On"), _lang("Off"), "", "", ROW_T1_CONTRAST_HEADROOM, 34, 80, f14);
    create_btn_group_item_compact(&btn_t1_discrete_fsm, cont, 2, "T1 Sync/AGC FSM (exp)",
                                  _lang("On"), _lang("Off"), "", "", ROW_T1_DISCRETE_FSM, 34, 80, f14);

    /* Tier 2 (V536 NV21 software modules, DVR recordings only) */
    create_btn_group_item_compact(&btn_t2_agc_norm, cont, 2, "DVR AGC Norm",
                                  _lang("On"), _lang("Off"), "", "", ROW_T2_AGC_NORM, 34, 80, f14);
    create_btn_group_item_compact(&btn_t2_line_slip, cont, 2, "DVR Line Slip Fix",
                                  _lang("On"), _lang("Off"), "", "", ROW_T2_LINE_SLIP, 34, 80, f14);
    create_btn_group_item_compact(&btn_t2_click_map, cont, 2, "DVR Click MAP",
                                  _lang("On"), _lang("Off"), "", "", ROW_T2_CLICK_MAP, 34, 80, f14);
    create_btn_group_item_compact(&btn_t2_mc_temporal, cont, 2, "DVR MC Temporal",
                                  _lang("On"), _lang("Off"), "", "", ROW_T2_MC_TEMPORAL, 34, 80, f14);
    create_btn_group_item_compact(&btn_t2_chroma_map, cont, 2, "DVR Chroma MAP",
                                  _lang("On"), _lang("Off"), "", "", ROW_T2_CHROMA_MAP, 34, 80, f14);

    snprintf(buf, sizeof(buf), "< %s", _lang("Back"));
    create_label_item_compact(cont, buf, 1, ROW_BACK, 1, 34,
                              LV_TEXT_ALIGN_LEFT, LV_GRID_ALIGN_START, f14);

    label_note = lv_label_create(cont);
    lv_label_set_recolor(label_note, true);
    lv_obj_set_style_text_font(label_note, f14, 0);
    lv_obj_set_style_text_align(label_note, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_text_color(label_note, lv_color_hex(TEXT_COLOR_DEFAULT), 0);
    lv_obj_set_style_pad_top(label_note, 4, 0);
    lv_label_set_long_mode(label_note, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(label_note, 620);
    lv_obj_set_grid_cell(label_note, LV_GRID_ALIGN_START, 1, 5, LV_GRID_ALIGN_START, ROW_ANALOG_COUNT, 1);

    sync_ui_from_settings();

    return page;
}

static void page_analog_enter(void) {
    sync_ui_from_settings();
}

static void toggle_custom_bool(btn_group_t *grp, bool *field, const char *ini_key) {
    btn_group_toggle_sel(grp);
    *field = (btn_group_get_sel(grp) == 0);
    settings_put_bool("analog", (char *)ini_key, *field);
    if (g_setting.analog.preset != SETTING_ANALOG_PRESET_CUSTOM) {
        g_setting.analog.preset = SETTING_ANALOG_PRESET_CUSTOM;
        ini_putl("analog", "preset", (long)g_setting.analog.preset, SETTING_INI);
    }
    analog_ctrl_sync_settings();
    sync_ui_from_settings();
}

static void page_analog_on_click(uint8_t key, int sel) {
    (void)key;
    switch (sel) {
    case ROW_PRESET:
        btn_group_toggle_sel(&btn_preset);
        apply_preset(preset_by_ui[btn_group_get_sel(&btn_preset)]);
        break;
    case ROW_T1_FORMAT_GUARD:
        toggle_custom_bool(&btn_t1_format_guard, &g_setting.analog.t1_format_guard, "t1_format_guard");
        break;
    case ROW_T1_CHROMA_ROLLOFF:
        toggle_custom_bool(&btn_t1_chroma_rolloff, &g_setting.analog.t1_chroma_rolloff, "t1_chroma_rolloff");
        break;
    case ROW_T1_PEAKING_CORING:
        toggle_custom_bool(&btn_t1_peaking_coring, &g_setting.analog.t1_peaking_coring, "t1_peaking_coring");
        break;
    case ROW_T1_CONTRAST_HEADROOM:
        toggle_custom_bool(&btn_t1_contrast_headroom, &g_setting.analog.t1_contrast_headroom, "t1_contrast_headroom");
        break;
    case ROW_T1_DISCRETE_FSM:
        toggle_custom_bool(&btn_t1_discrete_fsm, &g_setting.analog.t1_discrete_fsm, "t1_discrete_fsm");
        break;
    case ROW_T2_AGC_NORM:
        toggle_custom_bool(&btn_t2_agc_norm, &g_setting.analog.t2_agc_norm, "t2_agc_norm");
        break;
    case ROW_T2_LINE_SLIP:
        toggle_custom_bool(&btn_t2_line_slip, &g_setting.analog.t2_line_slip, "t2_line_slip");
        break;
    case ROW_T2_CLICK_MAP:
        toggle_custom_bool(&btn_t2_click_map, &g_setting.analog.t2_click_map, "t2_click_map");
        break;
    case ROW_T2_MC_TEMPORAL:
        toggle_custom_bool(&btn_t2_mc_temporal, &g_setting.analog.t2_mc_temporal, "t2_mc_temporal");
        break;
    case ROW_T2_CHROMA_MAP:
        toggle_custom_bool(&btn_t2_chroma_map, &g_setting.analog.t2_chroma_map, "t2_chroma_map");
        break;
    default:
        break;
    }
}

page_pack_t pp_analog = {
    .p_arr = {
        .cur = 0,
        .max = ROW_ANALOG_COUNT,
    },
    .name = "Analog",
    .create = page_analog_create,
    .enter = page_analog_enter,
    .exit = NULL,
    .on_created = NULL,
    .on_update = NULL,
    .on_roller = NULL,
    .on_click = page_analog_on_click,
    .on_right_button = NULL,
};
