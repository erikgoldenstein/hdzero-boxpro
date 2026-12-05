#include "system.h"

#include <fcntl.h>
#include <libgen.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "log/log.h"
#include "util/filesystem.h"

// Direct /dev/mem MMIO access replaces `aww`/`awr` shell spawns (~15-30ms
// each). Assumes HDZGOGGLE runs as root with /dev/mem usable for SoC
// registers (CONFIG_DEVMEM=y, no STRICT_DEVMEM) and 4-byte aligned addresses;
// writes fall back to `aww` if /dev/mem or mmap() is unavailable.
//
// Page mappings are cached for the life of the process: GPADC0 is polled at
// ~170 Hz by the analog controller, and an mmap/munmap pair per read cost two
// syscalls plus TLB churn each time. Only a handful of register pages are used.
#ifndef EMULATOR_BUILD
#define REG_MAP_SLOTS 8

static pthread_mutex_t reg_map_mutex = PTHREAD_MUTEX_INITIALIZER;
static int reg_mem_fd = -1;
static long reg_page_size = 0;
static struct {
    uint32_t base;
    volatile uint8_t *map;
} reg_maps[REG_MAP_SLOTS];
static int reg_map_count = 0;

// Must be called with reg_map_mutex held. Returns NULL on failure.
static volatile uint32_t *reg_ptr_locked(uint32_t addr) {
    if (reg_page_size == 0) {
        reg_page_size = sysconf(_SC_PAGESIZE);
        if (reg_page_size <= 0)
            reg_page_size = 4096;
    }
    uint32_t page_mask = (uint32_t)(reg_page_size - 1);
    uint32_t base = addr & ~page_mask;
    uint32_t off = addr & page_mask;

    for (int i = 0; i < reg_map_count; i++) {
        if (reg_maps[i].base == base)
            return (volatile uint32_t *)(reg_maps[i].map + off);
    }

    if (reg_mem_fd < 0) {
        reg_mem_fd = open("/dev/mem", O_RDWR | O_SYNC);
        if (reg_mem_fd < 0)
            return NULL;
    }
    void *map = mmap(NULL, (size_t)reg_page_size, PROT_READ | PROT_WRITE, MAP_SHARED, reg_mem_fd, (off_t)base);
    if (map == MAP_FAILED)
        return NULL;

    if (reg_map_count < REG_MAP_SLOTS) {
        reg_maps[reg_map_count].base = base;
        reg_maps[reg_map_count].map = (volatile uint8_t *)map;
        reg_map_count++;
    } else {
        // Cache full (unexpected): recycle the oldest slot.
        munmap((void *)reg_maps[0].map, (size_t)reg_page_size);
        memmove(&reg_maps[0], &reg_maps[1], sizeof(reg_maps[0]) * (REG_MAP_SLOTS - 1));
        reg_maps[REG_MAP_SLOTS - 1].base = base;
        reg_maps[REG_MAP_SLOTS - 1].map = (volatile uint8_t *)map;
    }
    return (volatile uint32_t *)((volatile uint8_t *)map + off);
}
#endif

int reg_write32(uint32_t addr, uint32_t val) {
#ifdef EMULATOR_BUILD
    (void)addr;
    (void)val;
    return 0;
#else
    pthread_mutex_lock(&reg_map_mutex);
    volatile uint32_t *p = reg_ptr_locked(addr);
    if (p) {
        *p = val;
        pthread_mutex_unlock(&reg_map_mutex);
        return 0;
    }
    pthread_mutex_unlock(&reg_map_mutex);

    char buf[48];
    snprintf(buf, sizeof(buf), "aww 0x%08x 0x%08x", addr, val);
    return system_exec(buf);
#endif
}

int reg_read32(uint32_t addr, uint32_t *val) {
    if (!val)
        return -1;
#ifdef EMULATOR_BUILD
    (void)addr;
    *val = 0;
    return 0;
#else
    pthread_mutex_lock(&reg_map_mutex);
    volatile uint32_t *p = reg_ptr_locked(addr);
    if (p) {
        *val = *p;
        pthread_mutex_unlock(&reg_map_mutex);
        return 0;
    }
    pthread_mutex_unlock(&reg_map_mutex);
    return -1;
#endif
}

int system_exec(const char *command) {
    LOGI("System Execute: %s", command);
    return system(command);
}

int system_script(const char *command) {
    LOGI("System Script: %s", command);

    // basename may edit argument
    const char *script = fs_basename(command);

    // Modify command to log std out and error to a temporary file
    char buffer[256];
    snprintf(buffer,
             sizeof(buffer), "%s > /tmp/%s.log 2>&1",
             command,
             script);
    int retval = system(buffer);

    // Read contents of temporary file and use logging framework
    snprintf(buffer, sizeof(buffer), "/tmp/%s.log", script);
    FILE *fp = fopen(buffer, "r");
    if (fp) {
        char *line = NULL;
        size_t len = 0;
        ssize_t read = 0;
        while ((read = getline(&line, &len, fp)) != -1) {
            line[strcspn(line, "\r\n")] = 0;
            LOGD("%s", line);
        }
        if (line) {
            free(line);
        }
        fclose(fp);
    }

    return retval;
}
