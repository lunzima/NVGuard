#include "log.h"

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>

#define LOG_PATH L"C:\\ProgramData\\NVGuard\\NVGuard.log"
#define LOG_MAX_BYTES (2 * 1024 * 1024)

static FILE *g_log;
static int g_console;
static int g_file_enabled;

static void LogOpenFile(void)
{
    HANDLE h;
    LARGE_INTEGER size;
    int oversized = 0;

    if (g_log)
        return;
    h = CreateFileW(LOG_PATH, GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        if (GetFileSizeEx(h, &size) && size.QuadPart > LOG_MAX_BYTES)
            oversized = 1;
        CloseHandle(h);
    }
    if (oversized && !MoveFileExW(LOG_PATH, LOG_PATH L".old", MOVEFILE_REPLACE_EXISTING))
        return;
    g_log = _wfopen(LOG_PATH, L"a");
}

static void LogRotateIfNeeded(void)
{
    long pos;

    if (!g_log)
        return;
    pos = ftell(g_log);
    if (pos < 0 || pos <= LOG_MAX_BYTES)
        return;
    fclose(g_log);
    g_log = NULL;
    if (!MoveFileExW(LOG_PATH, LOG_PATH L".old", MOVEFILE_REPLACE_EXISTING))
        return;
    g_log = _wfopen(LOG_PATH, L"a");
}

void LogOpen(void)
{
    CreateDirectoryW(L"C:\\ProgramData\\NVGuard", NULL);
    if (g_file_enabled)
        LogOpenFile();
}

void LogClose(void)
{
    if (g_log) {
        fclose(g_log);
        g_log = NULL;
    }
}

void LogSetConsole(int enabled)
{
    g_console = enabled;
}

void LogSetFileEnabled(int enabled)
{
    if (enabled == g_file_enabled)
        return;
    g_file_enabled = enabled;
    if (!enabled) {
        if (g_log) {
            fclose(g_log);
            g_log = NULL;
        }
        return;
    }
    LogOpenFile();
}

void Logf(const char *fmt, ...)
{
    SYSTEMTIME t;
    va_list ap;

    if (g_file_enabled && !g_log)
        LogOpenFile();
    LogRotateIfNeeded();
    GetLocalTime(&t);
    if (g_log) {
        fprintf(g_log, "%04u-%02u-%02u %02u:%02u:%02u.%03u ",
                t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        va_start(ap, fmt);
        vfprintf(g_log, fmt, ap);
        va_end(ap);
        fputc('\n', g_log);
        fflush(g_log);
    }
    if (g_console) {
        printf("%04u-%02u-%02u %02u:%02u:%02u.%03u ",
               t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        va_start(ap, fmt);
        vprintf(fmt, ap);
        va_end(ap);
        putchar('\n');
        fflush(stdout);
    }
}
