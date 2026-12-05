#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int system_exec(const char *command);
int system_script(const char *script);
int reg_write32(uint32_t addr, uint32_t val);
int reg_read32(uint32_t addr, uint32_t *val);

#ifdef __cplusplus
}
#endif
