#include "config.h"
#include "guards.h"
#include "log.h"

#include <windows.h>
#include <winsvc.h>
#include <stdio.h>
#include <string.h>

#define SERVICE_NAME L"NVGuard"
#define CLOCKS_INTERVAL_MS 5000ULL
#define PLATFORM_BOOST_INTERVAL_MS 60000ULL
#define AUTOFL_INTERVAL_MS 60000ULL
#define NPCF_INTERVAL_MS 60000ULL
#define RETRY_INTERVAL_MAX_MS 60000ULL
#define TRIM_INTERVAL_MS 60000ULL
#define MAX_FAILURE_BACKOFF 8u

static DaemonConfig g_cfg;
static int g_cfg_loaded;
static char g_cfg_last_error[256];
static int g_clocks_state = -1;
static ClockRange g_range;
static int g_range_valid;
static int g_range_logged;
static unsigned g_cfg_generation;

static void ConfigError(const char *msg)
{
    if (strcmp(g_cfg_last_error, msg) != 0) {
        Logf("config: INVALID (%s); keeping previous values", msg);
        strncpy(g_cfg_last_error, msg, sizeof(g_cfg_last_error) - 1);
        g_cfg_last_error[sizeof(g_cfg_last_error) - 1] = '\0';
    }
}

static void LoadLogPreferenceOnly(void)
{
    DaemonConfig nc;
    char err[256];

    ConfigEnsureFile();
    if (ConfigLoad(&nc, NULL, err, sizeof(err)))
        LogSetFileEnabled(nc.log_enabled);
}

static int ReloadConfig(void)
{
    DaemonConfig nc;
    char err[256];
    unsigned int i;
    int had_error;

    ConfigEnsureFile();
    if (!g_range_valid) {
        if (!ClocksQueryRange(&g_range, err, sizeof(err))) {
            LoadLogPreferenceOnly();
            ConfigError(err);
            return 0;
        }
        g_range_valid = 1;
        if (!g_range_logged) {
            Logf("clocks: hardware range gpu %u-%u MHz, mem %u-%u MHz; supported mem clocks:",
                 g_range.gpu_min_mhz, g_range.gpu_max_mhz, g_range.mem_min_mhz, g_range.mem_max_mhz);
            for (i = 0; i < g_range.mem_count; i++)
                Logf("clocks:   mem %u MHz", g_range.mem_clocks[i]);
            g_range_logged = 1;
        }
    }
    if (!ConfigLoad(&nc, &g_range, err, sizeof(err))) {
        ConfigError(err);
        return 1;
    }
    LogSetFileEnabled(nc.log_enabled);
    had_error = g_cfg_last_error[0] != '\0';
    g_cfg_last_error[0] = '\0';
    if (had_error)
        Logf("config: OK (valid values restored)");
    if (!g_cfg_loaded || memcmp(&nc, &g_cfg, sizeof(nc)) != 0) {
        int first = !g_cfg_loaded;
        g_cfg = nc;
        g_cfg_loaded = 1;
        g_cfg_generation++;
        if (!first)
            g_clocks_state = -1;
        Logf("config: gpu %u-%u MHz, mem %u-%u MHz; disable_platform_boost=%d disable_nvtopps=%d disable_npcf=%d log_enabled=%d",
             g_cfg.gpu_min_mhz, g_cfg.gpu_max_mhz, g_cfg.mem_min_mhz, g_cfg.mem_max_mhz,
             g_cfg.disable_platform_boost, g_cfg.disable_nvtopps, g_cfg.disable_npcf,
             g_cfg.log_enabled);
    }
    return 1;
}

static int GuardClocks(void)
{
    int nvml_ok = ClocksInit();

    if (!g_range_valid && !nvml_ok) {
        LoadLogPreferenceOnly();
        if (g_clocks_state != 0) {
            Logf("clocks: FAILED (nvml unavailable)");
            g_clocks_state = 0;
        }
        return 0;
    }
    if (!ReloadConfig()) {
        if (g_clocks_state != 0) {
            Logf("clocks: FAILED (hardware range unavailable)");
            g_clocks_state = 0;
        }
        return 0;
    }
    if (!g_cfg_loaded) {
        if (g_clocks_state != 0) {
            Logf("clocks: FAILED (no valid config)");
            g_clocks_state = 0;
        }
        return 0;
    }
    if (!nvml_ok) {
        if (g_clocks_state != 0) {
            Logf("clocks: FAILED (nvml unavailable)");
            g_clocks_state = 0;
        }
        return 0;
    }
    return ClocksApply(&g_cfg, &g_clocks_state);
}

static int GuardPlatformBoost(void)
{
    if (!g_cfg_loaded)
        return 0;
    return PlatformBoostGuard(&g_cfg);
}

static int GuardAutofl(void)
{
    if (!g_cfg_loaded)
        return 0;
    return NvtoppsGuard(&g_cfg);
}

static int GuardNpcf(void)
{
    if (!g_cfg_loaded)
        return 0;
    return NpcfGuard(&g_cfg);
}

static int GuardTick(void)
{
    int c = GuardClocks();
    int p = GuardPlatformBoost();
    int a = GuardAutofl();
    int n = GuardNpcf();

    return c && p && a && n && g_cfg_last_error[0] == '\0';
}

static SERVICE_STATUS_HANDLE g_ssh;
static SERVICE_STATUS g_ss;
static SRWLOCK g_status_lock = SRWLOCK_INIT;
static HANDLE g_stop_event;
static HANDLE g_resume_event;
static volatile LONG g_pending_checkpoint;

static ULONGLONG RetryDelay(ULONGLONG base_ms, unsigned int failures)
{
    ULONGLONG delay = base_ms;

    while (failures > 0 && delay < RETRY_INTERVAL_MAX_MS) {
        delay *= 2;
        if (delay > RETRY_INTERVAL_MAX_MS)
            delay = RETRY_INTERVAL_MAX_MS;
        failures--;
    }
    return delay;
}

static void UpdateFailures(unsigned int *failures, int ok)
{
    if (ok) {
        *failures = 0;
    } else if (*failures < MAX_FAILURE_BACKOFF) {
        (*failures)++;
    }
}

static void ReportStatus(DWORD state, DWORD accepted, DWORD checkpoint, DWORD wait_hint)
{
    AcquireSRWLockExclusive(&g_status_lock);
    g_ss.dwCurrentState = state;
    g_ss.dwControlsAccepted = accepted;
    g_ss.dwCheckPoint = checkpoint;
    g_ss.dwWaitHint = wait_hint;
    if (g_ssh)
        SetServiceStatus(g_ssh, &g_ss);
    ReleaseSRWLockExclusive(&g_status_lock);
}

static void ReportInterrogate(void)
{
    AcquireSRWLockExclusive(&g_status_lock);
    if (g_ssh)
        SetServiceStatus(g_ssh, &g_ss);
    ReleaseSRWLockExclusive(&g_status_lock);
}

static void ReportStoppedWithError(DWORD err)
{
    AcquireSRWLockExclusive(&g_status_lock);
    g_ss.dwWin32ExitCode = err;
    g_ss.dwCurrentState = SERVICE_STOPPED;
    g_ss.dwControlsAccepted = 0;
    g_ss.dwCheckPoint = 0;
    g_ss.dwWaitHint = 0;
    if (g_ssh)
        SetServiceStatus(g_ssh, &g_ss);
    ReleaseSRWLockExclusive(&g_status_lock);
}

static int StopBetweenGuards(void)
{
    DWORD checkpoint;

    if (!g_stop_event || WaitForSingleObject(g_stop_event, 0) != WAIT_OBJECT_0)
        return 0;
    checkpoint = (DWORD)InterlockedIncrement(&g_pending_checkpoint);
    ReportStatus(SERVICE_STOP_PENDING, 0, checkpoint, 30000);
    return 1;
}

static void GuardLoop(void)
{
    ULONGLONG next_clocks = 0;
    ULONGLONG next_platform = 0;
    ULONGLONG next_autofl = 0;
    ULONGLONG next_npcf = 0;
    ULONGLONG next_trim = 0;
    unsigned seen_generation = 0;
    unsigned int clocks_failures = 0;
    unsigned int platform_failures = 0;
    unsigned int autofl_failures = 0;
    unsigned int npcf_failures = 0;

    for (;;) {
        HANDLE events[2];
        ULONGLONG now = GetTickCount64();
        ULONGLONG next;
        DWORD timeout;
        DWORD w;
        int clocks_due = now >= next_clocks;
        int platform_due = now >= next_platform;
        int autofl_due = now >= next_autofl;
        int npcf_due = now >= next_npcf;
        int trim_due = now >= next_trim;

        if (StopBetweenGuards())
            break;
        if (clocks_due) {
            int ok = GuardClocks();

            if (g_cfg_generation != seen_generation) {
                seen_generation = g_cfg_generation;
                clocks_failures = 0;
                platform_failures = 0;
                autofl_failures = 0;
                npcf_failures = 0;
                platform_due = 1;
                autofl_due = 1;
                npcf_due = 1;
            }
            UpdateFailures(&clocks_failures, ok);
            next_clocks = GetTickCount64() + RetryDelay(CLOCKS_INTERVAL_MS, clocks_failures);
        }
        if (StopBetweenGuards())
            break;
        if (platform_due) {
            int ok = GuardPlatformBoost();

            UpdateFailures(&platform_failures, ok);
            next_platform = GetTickCount64() + RetryDelay(PLATFORM_BOOST_INTERVAL_MS, platform_failures);
        }
        if (StopBetweenGuards())
            break;
        if (autofl_due) {
            int ok = GuardAutofl();

            UpdateFailures(&autofl_failures, ok);
            next_autofl = GetTickCount64() + RetryDelay(AUTOFL_INTERVAL_MS, autofl_failures);
        }
        if (StopBetweenGuards())
            break;
        if (npcf_due) {
            int ok = GuardNpcf();

            UpdateFailures(&npcf_failures, ok);
            next_npcf = GetTickCount64() + RetryDelay(NPCF_INTERVAL_MS, npcf_failures);
        }
        if (StopBetweenGuards())
            break;
        if (trim_due) {
            SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
            next_trim = GetTickCount64() + TRIM_INTERVAL_MS;
        }
        now = GetTickCount64();
        next = next_clocks < next_platform ? next_clocks : next_platform;
        if (next_autofl < next)
            next = next_autofl;
        if (next_npcf < next)
            next = next_npcf;
        if (next_trim < next)
            next = next_trim;
        timeout = next > now ? (DWORD)(next - now) : 0;
        events[0] = g_stop_event;
        events[1] = g_resume_event;
        w = WaitForMultipleObjects(2, events, FALSE, timeout);
        if (w == WAIT_OBJECT_0)
            break;
        if (w == WAIT_OBJECT_0 + 1) {
            Logf("resume event: reapplying");
            clocks_failures = 0;
            platform_failures = 0;
            autofl_failures = 0;
            npcf_failures = 0;
            next_clocks = 0;
            next_platform = 0;
            next_autofl = 0;
            next_npcf = 0;
        } else if (w == WAIT_FAILED) {
            Logf("wait failed: %lu", GetLastError());
            Sleep(1000);
        }
    }
}

static DWORD WINAPI ServiceCtrlHandler(DWORD ctrl, DWORD evtype, LPVOID data, LPVOID ctx)
{
    (void)data;
    (void)ctx;
    switch (ctrl) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        InterlockedExchange(&g_pending_checkpoint, 1);
        ReportStatus(SERVICE_STOP_PENDING, 0, 1, 30000);
        if (g_stop_event)
            SetEvent(g_stop_event);
        break;
    case SERVICE_CONTROL_POWEREVENT:
        if (evtype == PBT_APMRESUMEAUTOMATIC || evtype == PBT_APMRESUMESUSPEND) {
            if (g_resume_event)
                SetEvent(g_resume_event);
        }
        break;
    case SERVICE_CONTROL_INTERROGATE:
        ReportInterrogate();
        break;
    default:
        break;
    }
    return NO_ERROR;
}

static void WINAPI ServiceMain(DWORD argc, LPWSTR *argv)
{
    (void)argc;
    (void)argv;

    g_ss.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_ss.dwServiceSpecificExitCode = 0;
    g_ss.dwWin32ExitCode = 0;
    g_ss.dwCurrentState = SERVICE_START_PENDING;
    g_ss.dwControlsAccepted = 0;
    g_ss.dwCheckPoint = 0;
    g_ss.dwWaitHint = 10000;

    g_ssh = RegisterServiceCtrlHandlerExW(SERVICE_NAME, ServiceCtrlHandler, NULL);
    if (!g_ssh)
        return;
    ReportStatus(SERVICE_START_PENDING, 0, 1, 10000);

    LogOpen();
    Logf("service: starting");

    g_stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_resume_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_stop_event || !g_resume_event) {
        DWORD err = GetLastError();
        Logf("service: FAILED create events (%lu)", err);
        ReportStoppedWithError(err);
        LogClose();
        return;
    }

    ReportStatus(SERVICE_RUNNING,
                 SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_POWEREVENT,
                 0, 0);
    GuardLoop();

    ReportStatus(SERVICE_STOP_PENDING, 0, 1, 30000);
    Logf("service: stopped");
    ClocksShutdown();
    LogClose();
    ReportStatus(SERVICE_STOPPED, 0, 0, 0);
}

static BOOL WINAPI ConsoleCtrlHandler(DWORD type)
{
    (void)type;
    if (g_stop_event)
        SetEvent(g_stop_event);
    return TRUE;
}

int wmain(int argc, wchar_t **argv)
{
    ConfigDefaults(&g_cfg);
    SetPriorityClass(GetCurrentProcess(), IDLE_PRIORITY_CLASS);

    if (argc > 1 && !wcscmp(argv[1], L"--once")) {
        int ok;
        LogSetConsole(1);
        LogOpen();
        ok = GuardTick();
        Logf("once: %s", ok ? "OK" : "FAILED");
        ClocksShutdown();
        LogClose();
        return ok ? 0 : 1;
    }
    if (argc > 1 && !wcscmp(argv[1], L"--console")) {
        LogSetConsole(1);
        LogOpen();
        g_stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
        g_resume_event = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (!g_stop_event || !g_resume_event) {
            Logf("console: FAILED create events (%lu)", GetLastError());
            LogClose();
            return 1;
        }
        SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);
        Logf("console: starting");
        GuardLoop();
        Logf("console: stopped");
        ClocksShutdown();
        LogClose();
        return 0;
    }
    if (argc > 1) {
        fprintf(stderr, "usage: NVGuard [--once | --console]\n");
        return 2;
    }

    {
        SERVICE_TABLE_ENTRYW table[] = {
            { (LPWSTR)SERVICE_NAME, ServiceMain },
            { NULL, NULL }
        };
        if (!StartServiceCtrlDispatcherW(table)) {
            LogSetConsole(1);
            LogOpen();
            Logf("service dispatcher failed: %lu", GetLastError());
            LogClose();
            return 1;
        }
    }
    return 0;
}
