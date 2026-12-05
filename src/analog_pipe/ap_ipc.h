#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AP_IPC_PATH    "/tmp/analog_meta.bin"
#define AP_IPC_TMPPATH "/tmp/analog_meta.tmp"
#define AP_IPC_MAGIC   0x41504950u /* "APIP" */
#define AP_IPC_VERSION 1u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint8_t analog_active; /* 1 when SOURCE_MODE_AV is live */
    uint8_t is_pal;
    uint8_t hlock_ok;
    uint8_t vloss;
    float cnr_db;
    float fade_vol_db;
    /* Tier 2 DVR module enable flags */
    uint8_t t2_agc_norm;
    uint8_t t2_line_slip;
    uint8_t t2_click_map;
    uint8_t t2_mc_temporal;
    uint8_t t2_chroma_map;
    uint8_t _pad[3];
} ap_ipc_state_t;

static inline int ap_ipc_write(const ap_ipc_state_t *st) {
    if (!st)
        return -1;
    FILE *fp = fopen(AP_IPC_TMPPATH, "wb");
    if (!fp)
        return -1;
    size_t n = fwrite(st, 1, sizeof(*st), fp);
    fclose(fp);
    if (n != sizeof(*st))
        return -1;
    return rename(AP_IPC_TMPPATH, AP_IPC_PATH);
}

static inline bool ap_ipc_read(ap_ipc_state_t *out) {
    if (!out)
        return false;
    FILE *fp = fopen(AP_IPC_PATH, "rb");
    if (!fp)
        return false;
    ap_ipc_state_t tmp;
    size_t n = fread(&tmp, 1, sizeof(tmp), fp);
    fclose(fp);
    if (n != sizeof(tmp) || tmp.magic != AP_IPC_MAGIC || tmp.version != AP_IPC_VERSION)
        return false;
    *out = tmp;
    return true;
}

#ifdef __cplusplus
}
#endif
