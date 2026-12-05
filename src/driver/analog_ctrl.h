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

/* Called whenever FPGA 0x87 (saturation) is written outside Tier 1, e.g. by
 * Image Settings. Adopts it as the chroma roll-off nominal and as the current
 * register value, so roll-off scales the user's choice instead of later
 * slewing back to a stale nominal. */
void analog_ctrl_on_saturation_written(uint8_t reg_val);

/* Fast RSSI poll (~160-200 Hz via MMIO GPADC0, no I2C traffic) */
void analog_ctrl_tick_rssi(void);

/* Control & lock telemetry poll (~50 Hz over I2C-2).
 * Returns 1 if format_guard validated a genuine PAL<->NTSC switch; the
 * validated format (1 = PAL, 0 = NTSC) is written to *target_is_pal. */
int analog_ctrl_tick_ctrl(uint8_t *target_is_pal);

#ifdef __cplusplus
}
#endif
