#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <log/log.h>
#include <lvgl/lvgl.h>
#include <minIni.h>

#include "lang/language.h"

#ifdef EMULATOR_BUILD
#include "SDLaccess.h"
SDL_mutex *global_sdl_mutex;
#endif

#include "bmi270/accel_gyro.h"
#include "core/app_state.h"
#include "core/common.hh"
#include "core/dvr.h"
#include "core/elrs.h"
#include "core/ht.h"
#include "core/input_device.h"
#include "core/osd.h"
#include "core/self_test.h"
#include "core/settings.h"
#include "core/sleep_mode.h"
#include "core/thread.h"
#include "driver/beep.h"
#include "driver/dm5680.h"
#include "driver/esp32.h"
#include "driver/fans.h"
#include "driver/gpadc.h"
#include "driver/gpio.h"
#include "driver/hardware.h"
#include "driver/i2c.h"
#include "driver/it66021.h"
#include "driver/it66121.h"
#include "driver/lcd.h"
#include "driver/mcp3021.h"
#include "driver/rtc.h"
#include "driver/rtc6715.h"
#include "driver/tp2825.h"
#include "ui/page_power.h"
#include "ui/page_scannow.h"
#include "ui/page_source.h"
#include "ui/page_storage.h"
#include "ui/ui_image_setting.h"
#include "ui/ui_main_menu.h"
#include "ui/ui_osd_element_pos.h"
#include "ui/ui_porting.h"
#include "ui/ui_statusbar.h"

int gif_cnt = 0;

static void *thread_autoscan(void *ptr) {
    (void)ptr;
    for (;;) {
        pthread_mutex_lock(&lvgl_mutex);
        main_menu_show(true);
        app_state_push(APP_STATE_SUBMENU);
        submenu_enter();
        pthread_mutex_unlock(&lvgl_mutex);

        if (g_autoscan_exit)
            break;

        sleep(5);

        if (g_autoscan_exit)
            break;
    }
    return NULL;
}

static uint32_t boot_elapsed_ms(const struct timespec *t0) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t)((now.tv_sec - t0->tv_sec) * 1000 + (now.tv_nsec - t0->tv_nsec) / 1000000);
}

static int resolve_boot_source(void) {
    if (g_setting.autoscan.source == SETTING_AUTOSCAN_SOURCE_LAST)
        return g_setting.autoscan.last_source;
    return g_setting.autoscan.source;
}

// UNCERTAIN / UNTESTED: Deferring BMI270 IMU + head-tracker + IT66021/IT66121
// HDMI chip initialization to a background thread runs concurrently with
// thread_peripheral and the main loop. I2C bus access is serialized by
// i2c_mutex, ht_detect_motion() stays idle until ht_init() creates its POSIX
// timer, and HDMI_in_detect() checks IT66021_is_ready(). However, on hardware,
// verify there are no subtle timing interactions if the user enters HDMI In or
// Head Tracker settings within the first ~1s after power-on.
static void *thread_deferred_hw_init(void *arg) {
    (void)arg;
    enable_bmi270();
    ht_init();
    if (g_setting.ht.enable) {
        ht_enable();
    } else {
        ht_disable();
    }
    head_alarm_init();

    IT66021_ensure_init();
    // HDMI-in boot already initialised IT66121 in start_running(), before
    // entering HDMI in (upstream order); don't re-touch it mid-HDMI-in here.
    if (g_source_info.source != SOURCE_HDMI_IN) {
        IT66121_ensure_init();
        hardware_sync_hdmi_out_phase();
    }
    return NULL;
}

void start_running(void) {
    int source = resolve_boot_source();

    if (source == SETTING_AUTOSCAN_SOURCE_HDZERO) { // HDZero
        g_source_info.source = SOURCE_HDZERO;
        // Honour Auto Scan = On (only reached when booting to HDZero; the fast
        // analog boot path never gets here). Go autoscan only if no dial
        // up/down during initialization.
        if ((g_setting.autoscan.status == SETTING_AUTOSCAN_STATUS_ON) && (g_init_done == 0)) {
            pthread_t pid;
            g_autoscan_exit = false;
            if (pthread_create(&pid, NULL, thread_autoscan, NULL) == 0) {
                pthread_detach(pid);
            } else {
                g_autoscan_exit = true;
                app_state_push(APP_STATE_MAINMENU);
            }
        } else if (g_setting.autoscan.status == SETTING_AUTOSCAN_STATUS_LAST) {
            app_state_push(APP_STATE_VIDEO);
            app_switch_to_hdzero(true);
        } else {
            app_state_push(APP_STATE_MAINMENU);
        }
    } else {
        app_state_push(APP_STATE_VIDEO);
        if (source == SETTING_AUTOSCAN_SOURCE_AV_MODULE) { // AV module
            g_hw_stat.av_pal = g_setting.source.analog_format;
            app_switch_to_analog(0);
            g_source_info.source = SOURCE_AV_MODULE;
        } else if (source == SETTING_AUTOSCAN_SOURCE_AV_IN) { // AV in
            g_hw_stat.av_pal = g_setting.source.analog_format;
            app_switch_to_analog(1);
            g_source_info.source = SOURCE_AV_IN;
        } else { // HDMI in
            IT66021_ensure_init();
            // Upstream initialised HDMI out (IT66121) before entering HDMI in;
            // the deferred init thread skips it for this source, so do it here.
            IT66121_ensure_init();
            sleep(2);
            app_switch_to_hdmi_in();
            g_source_info.source = SOURCE_HDMI_IN;
        }
    }

    if (g_setting.elrs.enable)
        enable_esp32();
}

static void device_init_minimal(int tp2825_ch, int tp2825_pal) {
    self_test();
    TP2825_init(tp2825_ch, tp2825_pal);
    DM5680_req_ver();
    fans_top_setspeed(g_setting.fans.top_speed);
}

void lvgl_init() {
    lv_init();
    style_init();
    lvgl_init_porting();
    lv_disp_t *dispp = lv_disp_get_default();
    lv_theme_t *theme = lv_theme_default_init(dispp, lv_color_make(0xff, 0xff, 0xff), lv_palette_main(LV_PALETTE_RED),
                                              false, LV_FONT_DEFAULT);
    lv_disp_set_theme(dispp, theme);
    lv_obj_set_style_bg_color(lv_scr_act(), lv_color_make(64, 64, 64), 0);
}

int main(int argc, char *argv[]) {
    struct timespec boot_t0;
    clock_gettime(CLOCK_MONOTONIC, &boot_t0);

    pthread_mutex_init(&lvgl_mutex, NULL);

#ifdef EMULATOR_BUILD
    global_sdl_mutex = SDL_CreateMutex();
    if (global_sdl_mutex == NULL) {
        LOGE("Failed to create an SDL mutex!");
    }
#endif

    // 1. Recall configuration & initialize low-level buses first.
    settings_init();
    settings_load();
    pclk_phase_init();

    iic_init();
    gpio_init();
    uart_init();
    gpadc_init();
    hw_stat_init();

    int boot_source = resolve_boot_source();
    bool fast_analog_boot = (boot_source == SETTING_AUTOSCAN_SOURCE_AV_MODULE ||
                             boot_source == SETTING_AUTOSCAN_SOURCE_AV_IN);

    if (fast_analog_boot) {
        bool is_avin = (boot_source == SETTING_AUTOSCAN_SOURCE_AV_IN);

        // Start RTC6715 power stabilization immediately so it overlaps TP2825_init + LCD_display(0).
        // UNCERTAIN / UNTESTED: RTC6715_Open(1) + RTC6715_WaitReady() preserves the full 100ms
        // stabilization delay before SPI channel tuning, but assumes RTC6715 power-up does not
        // interfere with concurrent TP2825 I2C init or LCD_display(0) power-down.
        if (!is_avin) {
            RTC6715_Open(1);
        }

        self_test();
        TP2825_init(is_avin ? 1 : 0, g_setting.source.analog_format);

        // Keep OSD overlay hidden until LVGL finishes rendering the first 720p OSD frame.
        // UNCERTAIN / UNTESTED: Assumes FPGA reg 0x84=0x01 hides stale /dev/fb0 contents cleanly
        // during cold boot until Display_Osd(g_setting.record.osd) runs below.
        Display_Osd(false);
        Set_Brightness(g_setting.image.brightness);
        Set_Saturation(g_setting.image.saturation);
        if (!is_avin) {
            // Match app_switch_to_analog(0) LCD residual-image mitigation.
            LCD_Brightness(7);
            Set_Contrast(14);
        } else {
            LCD_Brightness(g_setting.image.oled);
            Set_Contrast(g_setting.image.contrast);
        }

        g_hw_stat.av_pal = g_setting.source.analog_format;
        g_source_info.source = is_avin ? SOURCE_AV_IN : SOURCE_AV_MODULE;
        app_state_push(APP_STATE_VIDEO);

        // Bring up live analog video directly (single LCD power cycle, before UI/OSD/IMU/HDMI init).
        Source_AV(is_avin ? 1 : 0);
        LOGI("[boot] analog video live at %ums", boot_elapsed_ms(&boot_t0));

        // Non-video hardware requests deferred until analog video is already on screen.
        DM5680_req_ver();
        fans_top_setspeed(g_setting.fans.top_speed);
    }

    // 2. Initialize remaining core services & UI (while analog video is already live).
    rtc_init();
    mcp3021_init();
    input_device_init();
    esp32_init();
    elrs_init();
    beep_init();
    language_init();

    lvgl_init();
    main_menu_init();
    statusbar_init();
    osd_init();
    ims_init();
    ui_osd_element_pos_init();

    if (fast_analog_boot) {
        main_menu_show(false);
        dvr_update_vi_conf(VR_720P50);
        osd_fhd(0);
        lvgl_switch_to_720p();
        osd_show(true);
        osd_clear();
        lv_timer_handler();
        Display_Osd(g_setting.record.osd);
        app_state_push(APP_STATE_VIDEO);

        if (g_setting.elrs.enable)
            enable_esp32();
    } else {
        device_init_minimal(1, 0);
        lv_timer_handler();
        Display_UI_init();
        start_running();
    }

    // 3. Start runtime threads and defer non-critical hardware init (BMI270 IMU + HDMI RX/TX).
    create_threads();

    pthread_t deferred_tid;
    if (pthread_create(&deferred_tid, NULL, thread_deferred_hw_init, NULL) == 0) {
        pthread_detach(deferred_tid);
    }

    gif_cnt = 0;

    // 4. Execute main loop
    g_init_done = 1;
    LOGI("[boot] init complete at %ums", boot_elapsed_ms(&boot_t0));
    for (;;) {
        pthread_mutex_lock(&lvgl_mutex);
        main_menu_update();
        sleep_reminder();
        statubar_update();
        osd_hdzero_update();
        ims_update();
        ui_osd_element_pos_update();
        ht_detect_motion();
        lv_timer_handler();
        source_status_timer();
        pthread_mutex_unlock(&lvgl_mutex);
        usleep(5000);
        gif_cnt++;
    }
    return 0;
}
