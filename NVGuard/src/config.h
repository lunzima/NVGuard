#ifndef NVGUARD_CONFIG_H
#define NVGUARD_CONFIG_H

#include <stddef.h>

typedef struct {
    unsigned int gpu_min_mhz;
    unsigned int gpu_max_mhz;
    unsigned int mem_min_mhz;
    unsigned int mem_max_mhz;
    int disable_platform_boost;
    int disable_nvtopps;
    int disable_npcf;
    int log_enabled;
} DaemonConfig;

typedef struct {
    unsigned int gpu_min_mhz;
    unsigned int gpu_max_mhz;
    unsigned int mem_min_mhz;
    unsigned int mem_max_mhz;
    unsigned int mem_clocks[64];
    unsigned int mem_count;
} ClockRange;

void ConfigDefaults(DaemonConfig *cfg);
void ConfigEnsureFile(void);
int ConfigLoad(DaemonConfig *out, const ClockRange *range, char *err, size_t errsz);

#endif
