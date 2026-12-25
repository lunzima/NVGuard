#include "guards.h"
#include "log.h"

#include <windows.h>
#include <cfgmgr32.h>
#include <setupapi.h>
#include <tlhelp32.h>
#include <wchar.h>

#define NVTOPPS_KEY L"SYSTEM\\CurrentControlSet\\Services\\NVDisplay.ContainerLocalSystem\\LocalSystem\\_nvtopps"
#define NPCF_INSTANCE L"ACPI\\NVDA0820\\NPCF"

static int g_nvtopps_state = -1;
static int g_npcf_state = -1;

static int NvtoppsModuleLoaded(void)
{
    HANDLE snap;
    PROCESSENTRY32W pe;
    int loaded = 0;
    int error = 0;

    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return -1;
    pe.dwSize = sizeof(pe);
    if (!Process32FirstW(snap, &pe)) {
        CloseHandle(snap);
        return -1;
    }
    for (;;) {
        HANDLE mods;
        MODULEENTRY32W me;

        if (_wcsicmp(pe.szExeFile, L"NVDisplay.Container.exe") == 0) {
            mods = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
                                            pe.th32ProcessID);
            if (mods == INVALID_HANDLE_VALUE) {
                error = 1;
            } else {
                me.dwSize = sizeof(me);
                if (Module32FirstW(mods, &me)) {
                    for (;;) {
                        if (_wcsicmp(me.szModule, L"_nvtopps.dll") == 0) {
                            loaded = 1;
                            break;
                        }
                        if (!Module32NextW(mods, &me)) {
                            DWORD end = GetLastError();

                            if (end != ERROR_NO_MORE_FILES && end != ERROR_NO_MORE_ITEMS)
                                error = 1;
                            break;
                        }
                    }
                } else {
                    error = 1;
                }
                CloseHandle(mods);
            }
        }
        if (loaded)
            break;
        if (!Process32NextW(snap, &pe)) {
            DWORD end = GetLastError();

            if (end != ERROR_NO_MORE_FILES && end != ERROR_NO_MORE_ITEMS)
                error = 1;
            break;
        }
    }
    CloseHandle(snap);
    if (loaded)
        return 1;
    return error ? -1 : 0;
}

/* AutoFL: DisableLoad=1 under the container's LocalSystem\_nvtopps key; read at container start. */
int NvtoppsGuard(const DaemonConfig *cfg)
{
    HKEY h;
    DWORD v = 0, sz = sizeof(v), type = 0;
    LONG r;
    int loaded;

    if (!cfg->disable_nvtopps) {
        if (g_nvtopps_state != 2) {
            Logf("nvtopps plugin: guard disabled by config");
            g_nvtopps_state = 2;
        }
        return 1;
    }
    r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, NVTOPPS_KEY, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &h);
    if (r == ERROR_FILE_NOT_FOUND) {
        if (g_nvtopps_state != 1) {
            Logf("nvtopps plugin: OK (service key not present; AutoFL not installed)");
            g_nvtopps_state = 1;
        }
        return 1;
    }
    if (r != ERROR_SUCCESS) {
        if (g_nvtopps_state != 0) {
            Logf("nvtopps plugin: FAILED open key (%ld)", r);
            g_nvtopps_state = 0;
        }
        return 0;
    }
    r = RegQueryValueExW(h, L"DisableLoad", NULL, &type, (LPBYTE)&v, &sz);
    if (r == ERROR_SUCCESS && type == REG_DWORD && v == 1) {
        RegCloseKey(h);
    } else {
        v = 1;
        r = RegSetValueExW(h, L"DisableLoad", 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
        RegCloseKey(h);
        if (r != ERROR_SUCCESS) {
            if (g_nvtopps_state != 0) {
                Logf("nvtopps plugin: FAILED set DisableLoad (%ld)", r);
                g_nvtopps_state = 0;
            }
            return 0;
        }
        Logf("nvtopps plugin: DisableLoad set to 1 (effective on next container start)");
        g_nvtopps_state = -1;
    }

    loaded = NvtoppsModuleLoaded();
    if (loaded < 0) {
        if (g_nvtopps_state != 0) {
            Logf("nvtopps plugin: FAILED verify load state");
            g_nvtopps_state = 0;
        }
        return 0;
    }
    if (loaded) {
        if (g_nvtopps_state != 0) {
            Logf("nvtopps plugin: PENDING (still loaded; restart NVDisplay.ContainerLocalSystem)");
            g_nvtopps_state = 0;
        }
        return 0;
    }
    if (g_nvtopps_state != 1) {
        Logf("nvtopps plugin: OK (DisableLoad=1; plugin not loaded)");
        g_nvtopps_state = 1;
    }
    return 1;
}

static int RemoveNpcfDevice(void)
{
    HDEVINFO h;
    SP_DEVINFO_DATA dd;
    DWORD i;
    int found = 0;

    h = SetupDiGetClassDevsW(NULL, L"ACPI", NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (h == INVALID_HANDLE_VALUE) {
        Logf("npcf: FAILED SetupDiGetClassDevs (%lu)", GetLastError());
        return 0;
    }
    dd.cbSize = sizeof(dd);
    for (i = 0; ; i++) {
        WCHAR id[512];
        SP_REMOVEDEVICE_PARAMS rp;

        if (!SetupDiEnumDeviceInfo(h, i, &dd)) {
            DWORD err = GetLastError();

            if (err != ERROR_NO_MORE_ITEMS)
                Logf("npcf: FAILED enumerate (%lu)", err);
            break;
        }
        if (!SetupDiGetDeviceInstanceIdW(h, &dd, id, 512, NULL)) {
            Logf("npcf: FAILED get instance id (%lu)", GetLastError());
            continue;
        }
        if (_wcsicmp(id, NPCF_INSTANCE) != 0)
            continue;
        found = 1;
        rp.ClassInstallHeader.cbSize = sizeof(rp.ClassInstallHeader);
        rp.ClassInstallHeader.InstallFunction = DIF_REMOVE;
        rp.Scope = DI_REMOVEDEVICE_GLOBAL;
        rp.HwProfile = 0;
        if (!SetupDiSetClassInstallParamsW(h, &dd, &rp.ClassInstallHeader, sizeof(rp))) {
            Logf("npcf: FAILED set remove params (%lu)", GetLastError());
            break;
        }
        if (!SetupDiCallClassInstaller(DIF_REMOVE, h, &dd)) {
            Logf("npcf: FAILED remove (%lu)", GetLastError());
            break;
        }
        SetupDiDestroyDeviceInfoList(h);
        return 1;
    }
    SetupDiDestroyDeviceInfoList(h);
    if (!found)
        Logf("npcf: FAILED remove (device not found)");
    return 0;
}

/* NPCF: nvpcf.sys raises the GPU power limit. Ensure ACPI\NVDA0820\NPCF is disabled
 * (CM_PROB_DISABLED), then DIF_REMOVE to hide it; a PnP rescan re-enumerates it for the next tick. */
int NpcfGuard(const DaemonConfig *cfg)
{
    DEVINST dev;
    ULONG status = 0, problem = 0;
    CONFIGRET cr;

    if (!cfg->disable_npcf) {
        if (g_npcf_state != 2) {
            Logf("npcf: guard disabled by config");
            g_npcf_state = 2;
        }
        return 1;
    }
    cr = CM_Locate_DevNodeW(&dev, (DEVINSTID_W)NPCF_INSTANCE, CM_LOCATE_DEVNODE_NORMAL);
    if (cr == CR_NO_SUCH_DEVNODE) {
        if (g_npcf_state != 1) {
            Logf("npcf: OK (device absent/hidden; Dynamic Boost off)");
            g_npcf_state = 1;
        }
        return 1;
    }
    if (cr != CR_SUCCESS) {
        if (g_npcf_state != 0) {
            Logf("npcf: FAILED locate (%lu)", (unsigned long)cr);
            g_npcf_state = 0;
        }
        return 0;
    }
    cr = CM_Get_DevNode_Status(&status, &problem, dev, 0);
    if (cr != CR_SUCCESS) {
        if (g_npcf_state != 0) {
            Logf("npcf: FAILED status (%lu)", (unsigned long)cr);
            g_npcf_state = 0;
        }
        return 0;
    }
    if (problem != CM_PROB_DISABLED) {
        cr = CM_Disable_DevNode(dev, 0);
        if (cr != CR_SUCCESS) {
            if (g_npcf_state != 0) {
                Logf("npcf: FAILED disable (%lu)", (unsigned long)cr);
                g_npcf_state = 0;
            }
            return 0;
        }
        cr = CM_Get_DevNode_Status(&status, &problem, dev, 0);
        if (cr != CR_SUCCESS || problem != CM_PROB_DISABLED) {
            if (g_npcf_state != 0) {
                Logf("npcf: FAILED verify disable (cr=%lu problem=%lu)",
                     (unsigned long)cr, (unsigned long)problem);
                g_npcf_state = 0;
            }
            return 0;
        }
    }
    if (!RemoveNpcfDevice()) {
        if (g_npcf_state != 0) {
            Logf("npcf: FAILED hide after disable");
            g_npcf_state = 0;
        }
        return 0;
    }
    cr = CM_Locate_DevNodeW(&dev, (DEVINSTID_W)NPCF_INSTANCE, CM_LOCATE_DEVNODE_NORMAL);
    if (cr != CR_NO_SUCH_DEVNODE) {
        if (g_npcf_state != 0) {
            Logf("npcf: FAILED verify removal (cr=%lu)", (unsigned long)cr);
            g_npcf_state = 0;
        }
        return 0;
    }
    Logf("npcf: disabled and removed (hidden from Device Manager)");
    g_npcf_state = 1;
    return 1;
}
