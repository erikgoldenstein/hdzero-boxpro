#pragma once

#include "analog_pipe/analog_pipe.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SIM_SCENE_WIRE_CHART = 0, /* Flat patches + color bars + 1-line H/V wires + OSD */
    SIM_SCENE_SMOOTH_PAN = 1, /* Textured scene panning at 4 px/frame */
    SIM_SCENE_FAST_ROLL  = 2, /* High-contrast bars moving at 20 px/frame */
} sim_scene_type_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    uint8_t *y;
    uint8_t *uv;
    uint8_t *osd_mask; /* Non-zero where digital OSD pixels are drawn */
    uint8_t *osd_y;
    uint8_t *osd_uv;
} sim_buf_t;

int sim_buf_alloc(sim_buf_t *buf, uint32_t width, uint32_t height);
void sim_buf_free(sim_buf_t *buf);
ap_nv21_frame_t sim_buf_view(sim_buf_t *buf, uint64_t pts_us, uint8_t field_parity, uint8_t is_pal);

/* Generate ground-truth clean NV21 frame + OSD overlay for frame_idx */
void sim_scene_render(sim_buf_t *dst, sim_scene_type_t type, uint32_t frame_idx, bool with_osd);

/* Composite clean digital OSD onto an already-degraded NV21 frame (matching BoxPro FPGA) */
void sim_scene_apply_osd(ap_nv21_frame_t *frame, const sim_buf_t *ref);

/* Known ROI coordinates for SIM_SCENE_WIRE_CHART metrics */
#define SIM_ROI_FLAT_X0  80
#define SIM_ROI_FLAT_Y0  80
#define SIM_ROI_FLAT_W   240
#define SIM_ROI_FLAT_H   180

#define SIM_ROI_HWIRE_Y  360  /* 3-row (1 CVBS line) horizontal white wire on dark bg */
#define SIM_ROI_HWIRE_X0 120
#define SIM_ROI_HWIRE_X1 600

#define SIM_ROI_VWIRE_X  760  /* 2-px vertical white wire on dark bg */
#define SIM_ROI_VWIRE_Y0 120
#define SIM_ROI_VWIRE_Y1 520

#define SIM_ROI_OSD_X0   920
#define SIM_ROI_OSD_Y0   60
#define SIM_ROI_OSD_W    260
#define SIM_ROI_OSD_H    120

#ifdef __cplusplus
}
#endif
