#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void analog_ctrl_init(void);
void analog_ctrl_reset(uint8_t is_pal);
void analog_ctrl_sync_settings(void);
void analog_ctrl_publish_ipc(bool analog_active);

/* Fast RSSI poll (~160-200 Hz via MMIO GPADC0, no I2C traffic) */
void analog_ctrl_tick_rssi(void);

/* Control & lock telemetry poll (~50 Hz over I2C-2).
 * Returns 1 if format_guard validated a genuine PAL<->NTSC switch. */
int analog_ctrl_tick_ctrl(void);

#ifdef __cplusplus
}
#endif
