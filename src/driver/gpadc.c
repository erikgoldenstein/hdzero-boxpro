#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <log/log.h>

#include "../core/common.hh"
#include "gpadc.h"
#include "util/system.h"

void gpadc_init() {
    // open gpadc clock
    reg_write32(0x030019ec, 0x00010001);

    // open adc channel 0
    reg_write32(0x05070008, 0x00000001);
}

void gpadc_on(uint8_t is_on) {
    if (is_on) {
        reg_write32(0x05070004, 0xffbd0000);
    } else {
        reg_write32(0x05070004, 0xffbc0000);
    }
}

int gpdac0_get() {
#ifdef EMULATOR_BUILD
    return 2048;
#else
    uint32_t reg = 0;
    if (reg_read32(0x05070080, &reg) == 0) {
        return (int)(reg & 0x0FFFu);
    }
    return -1;
#endif
}