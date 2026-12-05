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

// UNCERTAIN / UNTESTED: Direct /dev/mem MMIO write replaces `aww <addr> <val>`
// shell spawns (~15-30ms each). Assumes HDZGOGGLE runs as root with /dev/mem
// enabled in the V536 kernel (CONFIG_DEVMEM=y, no STRICT_DEVMEM blocking SoC
// registers) and 4-byte aligned addresses. Automatically falls back to `aww` if
// open("/dev/mem") or mmap() fails.
int reg_write32(uint32_t addr, uint32_t val) {
#ifdef EMULATOR_BUILD
    (void)addr;
    (void)val;
    return 0;
#else
    static pthread_mutex_t mem_mutex = PTHREAD_MUTEX_INITIALIZER;
    static int mem_fd = -1;
    static long page_size = 0;

    pthread_mutex_lock(&mem_mutex);
    if (page_size == 0) {
        page_size = sysconf(_SC_PAGESIZE);
        if (page_size <= 0) {
            page_size = 4096;
        }
    }
    if (mem_fd < 0) {
        mem_fd = open("/dev/mem", O_RDWR | O_SYNC);
    }
    if (mem_fd >= 0) {
        uint32_t page_mask = (uint32_t)(page_size - 1);
        off_t page_base = (off_t)(addr & ~page_mask);
        uint32_t page_off = addr & page_mask;
        void *map = mmap(NULL, (size_t)page_size, PROT_READ | PROT_WRITE, MAP_SHARED, mem_fd, page_base);
        if (map != MAP_FAILED) {
            *(volatile uint32_t *)((uint8_t *)map + page_off) = val;
            munmap(map, (size_t)page_size);
            pthread_mutex_unlock(&mem_mutex);
            return 0;
        }
    }
    pthread_mutex_unlock(&mem_mutex);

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
    static pthread_mutex_t mem_rd_mutex = PTHREAD_MUTEX_INITIALIZER;
    static int mem_fd = -1;
    static long page_size = 0;

    pthread_mutex_lock(&mem_rd_mutex);
    if (page_size == 0) {
        page_size = sysconf(_SC_PAGESIZE);
        if (page_size <= 0) {
            page_size = 4096;
        }
    }
    if (mem_fd < 0) {
        mem_fd = open("/dev/mem", O_RDONLY | O_SYNC);
    }
    if (mem_fd >= 0) {
        uint32_t page_mask = (uint32_t)(page_size - 1);
        off_t page_base = (off_t)(addr & ~page_mask);
        uint32_t page_off = addr & page_mask;
        void *map = mmap(NULL, (size_t)page_size, PROT_READ, MAP_SHARED, mem_fd, page_base);
        if (map != MAP_FAILED) {
            *val = *(volatile uint32_t *)((uint8_t *)map + page_off);
            munmap(map, (size_t)page_size);
            pthread_mutex_unlock(&mem_rd_mutex);
            return 0;
        }
    }
    pthread_mutex_unlock(&mem_rd_mutex);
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
