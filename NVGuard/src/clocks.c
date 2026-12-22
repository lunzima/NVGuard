#include "guards.h"
#include "log.h"
#include "winutil.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>

#define GPU_INDEX 0u
#define GPU_CLOCK_TYPE 0
#define MEM_CLOCK_TYPE 2
#define PSTATE_0 0
/* Locked clocks quantize to hardware steps (e.g. 1100 -> 1095 MHz). */
#define CLOCK_READBACK_TOLERANCE_MHZ 16u

typedef int nvmlReturn_t;
typedef void *nvmlDevice_t;
typedef nvmlReturn_t (*PFN_nvmlInit_v2)(void);
typedef nvmlReturn_t (*PFN_nvmlShutdown)(void);
typedef nvmlReturn_t (*PFN_nvmlDeviceGetHandleByIndex_v2)(unsigned int, nvmlDevice_t *);
typedef nvmlReturn_t (*PFN_nvmlDeviceSetGpuLockedClocks)(nvmlDevice_t, unsigned int, unsigned int);
typedef nvmlReturn_t (*PFN_nvmlDeviceSetMemoryLockedClocks)(nvmlDevice_t, unsigned int, unsigned int);
typedef nvmlReturn_t (*PFN_nvmlDeviceGetClockInfo)(nvmlDevice_t, int, unsigned int *);
typedef nvmlReturn_t (*PFN_nvmlDeviceGetMinMaxClockOfPState)(nvmlDevice_t, int, int, unsigned int *, unsigned int *);
typedef nvmlReturn_t (*PFN_nvmlDeviceGetSupportedMemoryClocks)(nvmlDevice_t, unsigned int *, unsigned int *);
typedef const char *(*PFN_nvmlErrorString)(nvmlReturn_t);

static HMODULE g_nvml_mod;
static PFN_nvmlInit_v2 p_nvmlInit_v2;
static PFN_nvmlShutdown p_nvmlShutdown;
static PFN_nvmlDeviceGetHandleByIndex_v2 p_nvmlDeviceGetHandleByIndex_v2;
static PFN_nvmlDeviceSetGpuLockedClocks p_nvmlDeviceSetGpuLockedClocks;
static PFN_nvmlDeviceSetMemoryLockedClocks p_nvmlDeviceSetMemoryLockedClocks;
static PFN_nvmlDeviceGetClockInfo p_nvmlDeviceGetClockInfo;
static PFN_nvmlDeviceGetMinMaxClockOfPState p_nvmlDeviceGetMinMaxClockOfPState;
static PFN_nvmlDeviceGetSupportedMemoryClocks p_nvmlDeviceGetSupportedMemoryClocks;
static PFN_nvmlErrorString p_nvmlErrorString;
static int g_nvml_inited;
static nvmlDevice_t g_nvml_dev;

#define LOAD_PROC(dst, mod, name) do { \
    FARPROC fp_ = GetProcAddress((mod), (name)); \
    memcpy(&(dst), &fp_, sizeof(dst)); \
} while (0)

static const char *NvmlErr(nvmlReturn_t r)
{
    const char *s = p_nvmlErrorString ? p_nvmlErrorString(r) : NULL;
    return s ? s : "?";
}

static int NvmlLoad(void)
{
    if (g_nvml_mod)
        return 1;
    g_nvml_mod = LoadSystemDll(L"nvml.dll");
    if (!g_nvml_mod) {
        Logf("nvml: LoadLibrary failed: %lu", GetLastError());
        return 0;
    }
    LOAD_PROC(p_nvmlInit_v2, g_nvml_mod, "nvmlInit_v2");
    LOAD_PROC(p_nvmlShutdown, g_nvml_mod, "nvmlShutdown");
    LOAD_PROC(p_nvmlDeviceGetHandleByIndex_v2, g_nvml_mod, "nvmlDeviceGetHandleByIndex_v2");
    LOAD_PROC(p_nvmlDeviceSetGpuLockedClocks, g_nvml_mod, "nvmlDeviceSetGpuLockedClocks");
    LOAD_PROC(p_nvmlDeviceSetMemoryLockedClocks, g_nvml_mod, "nvmlDeviceSetMemoryLockedClocks");
    LOAD_PROC(p_nvmlDeviceGetClockInfo, g_nvml_mod, "nvmlDeviceGetClockInfo");
    LOAD_PROC(p_nvmlDeviceGetMinMaxClockOfPState, g_nvml_mod, "nvmlDeviceGetMinMaxClockOfPState");
    LOAD_PROC(p_nvmlDeviceGetSupportedMemoryClocks, g_nvml_mod, "nvmlDeviceGetSupportedMemoryClocks");
    LOAD_PROC(p_nvmlErrorString, g_nvml_mod, "nvmlErrorString");
    if (!p_nvmlInit_v2 || !p_nvmlShutdown || !p_nvmlDeviceGetHandleByIndex_v2 ||
        !p_nvmlDeviceSetGpuLockedClocks || !p_nvmlDeviceSetMemoryLockedClocks ||
        !p_nvmlDeviceGetClockInfo || !p_nvmlDeviceGetMinMaxClockOfPState ||
        !p_nvmlDeviceGetSupportedMemoryClocks || !p_nvmlErrorString) {
        Logf("nvml: required exports missing");
        FreeLibrary(g_nvml_mod);
        g_nvml_mod = NULL;
        return 0;
    }
    return 1;
}

static void NvmlDrop(void)
{
    if (g_nvml_inited && p_nvmlShutdown)
        p_nvmlShutdown();
    g_nvml_inited = 0;
    g_nvml_dev = NULL;
}

int ClocksInit(void)
{
    nvmlReturn_t r;

    if (g_nvml_inited)
        return 1;
    if (!NvmlLoad())
        return 0;
    r = p_nvmlInit_v2();
    if (r != 0) {
        Logf("nvml: nvmlInit_v2 failed: %d (%s)", r, NvmlErr(r));
        return 0;
    }
    r = p_nvmlDeviceGetHandleByIndex_v2(GPU_INDEX, &g_nvml_dev);
    if (r != 0) {
        Logf("nvml: nvmlDeviceGetHandleByIndex_v2(%u) failed: %d (%s)", GPU_INDEX, r, NvmlErr(r));
        p_nvmlShutdown();
        return 0;
    }
    g_nvml_inited = 1;
    return 1;
}

void ClocksShutdown(void)
{
    NvmlDrop();
}

int ClocksQueryRange(ClockRange *range, char *err, size_t errsz)
{
    nvmlReturn_t r;
    unsigned int cnt;
    unsigned int i;

    if (!g_nvml_inited || !g_nvml_dev) {
        _snprintf(err, errsz, "nvml not initialized");
        return 0;
    }
    r = p_nvmlDeviceGetMinMaxClockOfPState(g_nvml_dev, GPU_CLOCK_TYPE, PSTATE_0,
                                           &range->gpu_min_mhz, &range->gpu_max_mhz);
    if (r != 0 || range->gpu_min_mhz == 0 || range->gpu_min_mhz > range->gpu_max_mhz) {
        _snprintf(err, errsz, "nvml gpu range query failed r=%d (%s)", r, NvmlErr(r));
        return 0;
    }
    cnt = sizeof(range->mem_clocks) / sizeof(range->mem_clocks[0]);
    r = p_nvmlDeviceGetSupportedMemoryClocks(g_nvml_dev, &cnt, range->mem_clocks);
    if (r != 0 || cnt == 0 || cnt > sizeof(range->mem_clocks) / sizeof(range->mem_clocks[0])) {
        _snprintf(err, errsz, "nvml memory clock list query failed r=%d (%s)", r, NvmlErr(r));
        return 0;
    }
    range->mem_count = cnt;
    range->mem_min_mhz = range->mem_max_mhz = range->mem_clocks[0];
    for (i = 1; i < cnt; i++) {
        if (range->mem_clocks[i] < range->mem_min_mhz)
            range->mem_min_mhz = range->mem_clocks[i];
        if (range->mem_clocks[i] > range->mem_max_mhz)
            range->mem_max_mhz = range->mem_clocks[i];
    }
    return 1;
}

int ClocksApply(const DaemonConfig *cfg, int *state)
{
    nvmlReturn_t rg, rm, rc;
    unsigned int cur_g = 0;
    unsigned int cur_m = 0;

    if (!g_nvml_inited || !g_nvml_dev) {
        if (*state != 0) {
            Logf("clocks: FAILED (nvml unavailable)");
            *state = 0;
        }
        return 0;
    }
    rg = p_nvmlDeviceSetGpuLockedClocks(g_nvml_dev, cfg->gpu_min_mhz, cfg->gpu_max_mhz);
    rm = p_nvmlDeviceSetMemoryLockedClocks(g_nvml_dev, cfg->mem_min_mhz, cfg->mem_max_mhz);
    if (rg != 0 || rm != 0) {
        if (*state != 0) {
            Logf("clocks: FAILED gpu=%d (%s) mem=%d (%s)", rg, NvmlErr(rg), rm, NvmlErr(rm));
            *state = 0;
        }
        NvmlDrop();
        return 0;
    }
    rc = p_nvmlDeviceGetClockInfo(g_nvml_dev, GPU_CLOCK_TYPE, &cur_g);
    if (rc == 0)
        rc = p_nvmlDeviceGetClockInfo(g_nvml_dev, MEM_CLOCK_TYPE, &cur_m);
    if (rc != 0) {
        if (*state != 0) {
            Logf("clocks: FAILED readback r=%d (%s)", rc, NvmlErr(rc));
            *state = 0;
        }
        return 0;
    }
    if (cur_g + CLOCK_READBACK_TOLERANCE_MHZ < cfg->gpu_min_mhz ||
        cur_g > cfg->gpu_max_mhz + CLOCK_READBACK_TOLERANCE_MHZ ||
        cur_m + CLOCK_READBACK_TOLERANCE_MHZ < cfg->mem_min_mhz ||
        cur_m > cfg->mem_max_mhz + CLOCK_READBACK_TOLERANCE_MHZ) {
        if (*state != 0) {
            Logf("clocks: FAILED verify current gpu=%u (want %u-%u), mem=%u (want %u-%u), tolerance %u MHz",
                 cur_g, cfg->gpu_min_mhz, cfg->gpu_max_mhz,
                 cur_m, cfg->mem_min_mhz, cfg->mem_max_mhz, CLOCK_READBACK_TOLERANCE_MHZ);
            *state = 0;
        }
        return 0;
    }
    if (*state != 1) {
        Logf("clocks: applied gpu %u-%u MHz, mem %u-%u MHz (now gpu %u MHz, mem %u MHz)",
             cfg->gpu_min_mhz, cfg->gpu_max_mhz, cfg->mem_min_mhz, cfg->mem_max_mhz,
             cur_g, cur_m);
        *state = 1;
    }
    return 1;
}
