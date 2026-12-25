#include "config.h"
#include "log.h"

#include <windows.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONFIG_PATH L"C:\\ProgramData\\NVGuard\\NVGuard.ini"
#define CONFIG_MAX_BYTES (64u * 1024u)

#define DEFAULT_GPU_MIN_MHZ 300u
#define DEFAULT_GPU_MAX_MHZ 1245u
#define DEFAULT_MEM_MIN_MHZ 0u
#define DEFAULT_MEM_MAX_MHZ 5501u

static const char DEFAULT_CONFIG_TEXT[] =
    "[clocks]\r\n"
    "gpu_min_mhz=300\r\n"
    "gpu_max_mhz=1245\r\n"
    "mem_min_mhz=0\r\n"
    "mem_max_mhz=5501\r\n"
    "\r\n"
    "[boost]\r\n"
    "disable_platform_boost=1\r\n"
    "disable_nvtopps=1\r\n"
    "disable_npcf=1\r\n"
    "\r\n"
    "[log]\r\n"
    "enabled=0\r\n";

static int MemClockSupported(const ClockRange *range, unsigned int mhz)
{
    unsigned int i;

    for (i = 0; i < range->mem_count; i++) {
        if (range->mem_clocks[i] == mhz)
            return 1;
    }
    return 0;
}

static int ParseUint(const char *s, size_t n, unsigned int *out)
{
    unsigned long v = 0;
    size_t i;

    if (n == 0)
        return 0;
    for (i = 0; i < n; i++) {
        unsigned int d;

        if (s[i] < '0' || s[i] > '9')
            return 0;
        d = (unsigned int)(s[i] - '0');
        if (v > (ULONG_MAX - d) / 10)
            return 0;
        v = v * 10 + d;
    }
    if (v > UINT_MAX)
        return 0;
    *out = (unsigned int)v;
    return 1;
}

static void Trim(const char **start, const char **end)
{
    while (*start < *end && (**start == ' ' || **start == '\t' || **start == '\r'))
        (*start)++;
    while (*end > *start && ((*end)[-1] == ' ' || (*end)[-1] == '\t' || (*end)[-1] == '\r'))
        (*end)--;
}

static int KeyIs(const char *s, size_t n, const char *key)
{
    return strlen(key) == n && memcmp(s, key, n) == 0;
}

static int ReadConfigText(char **text_out, char *err, size_t errsz)
{
    HANDLE h;
    LARGE_INTEGER size;
    char *raw;
    char *text;
    DWORD total = 0;
    size_t raw_len, i, out_len = 0;

    h = CreateFileW(CONFIG_PATH, GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        _snprintf(err, errsz, "cannot open config (%lu)", GetLastError());
        return 0;
    }
    if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0 || size.QuadPart > CONFIG_MAX_BYTES) {
        _snprintf(err, errsz, "config file empty or larger than %u bytes", CONFIG_MAX_BYTES);
        CloseHandle(h);
        return 0;
    }
    raw_len = (size_t)size.QuadPart;
    raw = malloc(raw_len + 1);
    text = malloc(raw_len + 1);
    if (!raw || !text) {
        _snprintf(err, errsz, "out of memory reading config");
        free(raw);
        free(text);
        CloseHandle(h);
        return 0;
    }
    while (total < raw_len) {
        DWORD got = 0;

        if (!ReadFile(h, raw + total, (DWORD)(raw_len - total), &got, NULL) || got == 0)
            break;
        total += got;
    }
    CloseHandle(h);
    if (total != raw_len) {
        _snprintf(err, errsz, "short read from config");
        free(raw);
        free(text);
        return 0;
    }
    raw[raw_len] = '\0';

    if (raw_len >= 2 && (unsigned char)raw[0] == 0xFF && (unsigned char)raw[1] == 0xFE) {
        if ((raw_len - 2) % 2 != 0) {
            _snprintf(err, errsz, "malformed UTF-16 config");
            free(raw);
            free(text);
            return 0;
        }
        for (i = 2; i < raw_len; i += 2) {
            unsigned int w = (unsigned char)raw[i] | ((unsigned int)(unsigned char)raw[i + 1] << 8);

            if (w == 0 || w > 0x7F) {
                _snprintf(err, errsz, "config contains non-ASCII characters");
                free(raw);
                free(text);
                return 0;
            }
            text[out_len++] = (char)w;
        }
    } else {
        i = (raw_len >= 3 && (unsigned char)raw[0] == 0xEF &&
             (unsigned char)raw[1] == 0xBB && (unsigned char)raw[2] == 0xBF) ? 3 : 0;
        for (; i < raw_len; i++) {
            unsigned char c = (unsigned char)raw[i];

            if (c == 0) {
                _snprintf(err, errsz, "config contains NUL bytes");
                free(raw);
                free(text);
                return 0;
            }
            text[out_len++] = (char)c;
        }
    }
    text[out_len] = '\0';
    free(raw);
    *text_out = text;
    return 1;
}

void ConfigDefaults(DaemonConfig *cfg)
{
    cfg->gpu_min_mhz = DEFAULT_GPU_MIN_MHZ;
    cfg->gpu_max_mhz = DEFAULT_GPU_MAX_MHZ;
    cfg->mem_min_mhz = DEFAULT_MEM_MIN_MHZ;
    cfg->mem_max_mhz = DEFAULT_MEM_MAX_MHZ;
    cfg->disable_platform_boost = 1;
    cfg->disable_nvtopps = 1;
    cfg->disable_npcf = 1;
    cfg->log_enabled = 0;
}

void ConfigEnsureFile(void)
{
    HANDLE h;
    DWORD written = 0;
    DWORD len = (DWORD)strlen(DEFAULT_CONFIG_TEXT);

    CreateDirectoryW(L"C:\\ProgramData\\NVGuard", NULL);
    h = CreateFileW(CONFIG_PATH, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_EXISTS)
            Logf("config: FAILED create C:\\ProgramData\\NVGuard\\NVGuard.ini (%lu)", GetLastError());
        return;
    }
    if (!WriteFile(h, DEFAULT_CONFIG_TEXT, len, &written, NULL) || written != len) {
        Logf("config: FAILED write default C:\\ProgramData\\NVGuard\\NVGuard.ini (%lu)", GetLastError());
        CloseHandle(h);
        DeleteFileW(CONFIG_PATH);
        return;
    }
    if (!FlushFileBuffers(h)) {
        Logf("config: FAILED flush default C:\\ProgramData\\NVGuard\\NVGuard.ini (%lu)", GetLastError());
        CloseHandle(h);
        DeleteFileW(CONFIG_PATH);
        return;
    }
    CloseHandle(h);
    Logf("config: created default C:\\ProgramData\\NVGuard\\NVGuard.ini");
}

int ConfigLoad(DaemonConfig *out, const ClockRange *range, char *err, size_t errsz)
{
    DaemonConfig nc;
    char *text = NULL;
    char *p;
    int section = 0;
    unsigned int values[8] = {0};
    int seen[8] = {0};
    static const char *const keys[8] = {
        "gpu_min_mhz", "gpu_max_mhz", "mem_min_mhz", "mem_max_mhz",
        "disable_platform_boost", "disable_nvtopps", "disable_npcf", "enabled"
    };
    int i;

    if (!ReadConfigText(&text, err, errsz))
        return 0;

    p = text;
    while (*p) {
        char *line = p;
        char *line_end;
        const char *s, *e, *ks, *ke, *vs, *ve;
        char *eq;

        while (*p && *p != '\n')
            p++;
        line_end = p;
        if (*p == '\n') {
            *p = '\0';
            p++;
        }
        s = line;
        e = line_end;
        Trim(&s, &e);
        if (s == e || *s == ';' || *s == '#')
            continue;
        if (*s == '[') {
            if (e[-1] != ']') {
                _snprintf(err, errsz, "malformed section header");
                free(text);
                return 0;
            }
            if (e - s == 8 && memcmp(s, "[clocks]", 8) == 0)
                section = 1;
            else if (e - s == 7 && memcmp(s, "[boost]", 7) == 0)
                section = 2;
            else if (e - s == 5 && memcmp(s, "[log]", 5) == 0)
                section = 4;
            else
                section = 3;
            continue;
        }
        eq = memchr(s, '=', (size_t)(e - s));
        if (!eq) {
            _snprintf(err, errsz, "malformed config line");
            free(text);
            return 0;
        }
        ks = s;
        ke = eq;
        vs = eq + 1;
        ve = e;
        Trim(&ks, &ke);
        Trim(&vs, &ve);
        if (ks == ke || vs == ve) {
            _snprintf(err, errsz, "empty key or value");
            free(text);
            return 0;
        }
        for (i = 0; i < 8; i++) {
            if ((section == 1 && i < 4) || (section == 2 && i >= 4 && i < 7) ||
                (section == 4 && i == 7)) {
                if (KeyIs(ks, (size_t)(ke - ks), keys[i]))
                    break;
            }
        }
        if (i == 8)
            continue;
        if (seen[i]) {
            _snprintf(err, errsz, "duplicate key %s", keys[i]);
            free(text);
            return 0;
        }
        if (!ParseUint(vs, (size_t)(ve - vs), &values[i])) {
            _snprintf(err, errsz, "%s is not an unsigned decimal integer", keys[i]);
            free(text);
            return 0;
        }
        seen[i] = 1;
    }
    free(text);

    for (i = 0; i < 8; i++) {
        if (!seen[i]) {
            _snprintf(err, errsz, "missing key %s", keys[i]);
            return 0;
        }
    }

    nc.gpu_min_mhz = values[0];
    nc.gpu_max_mhz = values[1];
    nc.mem_min_mhz = values[2];
    nc.mem_max_mhz = values[3];
    if ((values[4] != 0 && values[4] != 1) ||
        (values[5] != 0 && values[5] != 1) ||
        (values[6] != 0 && values[6] != 1) ||
        (values[7] != 0 && values[7] != 1)) {
        _snprintf(err, errsz, "switch values must be 0 or 1");
        return 0;
    }
    if (range) {
        if (nc.gpu_min_mhz < range->gpu_min_mhz || nc.gpu_max_mhz > range->gpu_max_mhz ||
            nc.gpu_min_mhz > nc.gpu_max_mhz) {
            _snprintf(err, errsz, "gpu %u-%u MHz outside hardware range %u-%u or min>max",
                      nc.gpu_min_mhz, nc.gpu_max_mhz, range->gpu_min_mhz, range->gpu_max_mhz);
            return 0;
        }
        if (nc.mem_max_mhz < range->mem_min_mhz || nc.mem_max_mhz > range->mem_max_mhz ||
            !MemClockSupported(range, nc.mem_max_mhz)) {
            _snprintf(err, errsz, "mem_max %u MHz is not a supported memory clock (%u-%u)",
                      nc.mem_max_mhz, range->mem_min_mhz, range->mem_max_mhz);
            return 0;
        }
        if (nc.mem_min_mhz != 0 &&
            (!MemClockSupported(range, nc.mem_min_mhz) || nc.mem_min_mhz > nc.mem_max_mhz)) {
            _snprintf(err, errsz, "mem_min %u MHz is invalid for mem_max %u",
                      nc.mem_min_mhz, nc.mem_max_mhz);
            return 0;
        }
    }
    nc.disable_platform_boost = (int)values[4];
    nc.disable_nvtopps = (int)values[5];
    nc.disable_npcf = (int)values[6];
    nc.log_enabled = (int)values[7];
    *out = nc;
    return 1;
}
