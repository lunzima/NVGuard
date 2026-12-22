#include "guards.h"
#include "log.h"
#include "winutil.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>

#define PLATFORM_BOOST_ID 0x10834FFEu
#define PLATFORM_BOOST_VALUE 0u

typedef int NvAPI_Status;
typedef void *NvDRSSessionHandle;
typedef void *NvDRSProfileHandle;

#pragma pack(push, 4)
typedef struct {
    DWORD valueLength;
    BYTE valueData[4096];
} NVDRS_BINARY_SETTING;

typedef struct {
    DWORD version;
    WCHAR settingName[2048];
    DWORD settingId;
    DWORD settingType;
    DWORD settingLocation;
    DWORD isCurrentPredefined;
    DWORD isPredefinedValid;
    union {
        DWORD u32PredefinedValue;
        NVDRS_BINARY_SETTING binaryPredefinedValue;
    } predefined;
    union {
        DWORD u32CurrentValue;
        NVDRS_BINARY_SETTING binaryCurrentValue;
    } current;
} NVDRS_SETTING_V1;
#pragma pack(pop)

_Static_assert(sizeof(NVDRS_SETTING_V1) == 12320, "NVDRS_SETTING_V1 layout");
#define NVDRS_SETTING_VER1 ((DWORD)(sizeof(NVDRS_SETTING_V1) | (1u << 16)))
#define NVDRS_DWORD_TYPE 0u
#define NVDRS_CURRENT_PROFILE_LOCATION 0u
#define NVAPI_OK 0
#define NVAPI_SETTING_NOT_FOUND (-160)

typedef void *(*PFN_nvapi_QueryInterface)(unsigned int);
typedef NvAPI_Status (*PFN_NvAPI_Initialize)(void);
typedef NvAPI_Status (*PFN_NvAPI_Unload)(void);
typedef NvAPI_Status (*PFN_NvAPI_DRS_CreateSession)(NvDRSSessionHandle *);
typedef NvAPI_Status (*PFN_NvAPI_DRS_DestroySession)(NvDRSSessionHandle);
typedef NvAPI_Status (*PFN_NvAPI_DRS_LoadSettings)(NvDRSSessionHandle);
typedef NvAPI_Status (*PFN_NvAPI_DRS_SaveSettings)(NvDRSSessionHandle);
typedef NvAPI_Status (*PFN_NvAPI_DRS_GetBaseProfile)(NvDRSSessionHandle, NvDRSProfileHandle *);
typedef NvAPI_Status (*PFN_NvAPI_DRS_GetSetting)(NvDRSSessionHandle, NvDRSProfileHandle, DWORD, NVDRS_SETTING_V1 *);
typedef NvAPI_Status (*PFN_NvAPI_DRS_SetSetting)(NvDRSSessionHandle, NvDRSProfileHandle, NVDRS_SETTING_V1 *);

static HMODULE g_nvapi_mod;
static PFN_nvapi_QueryInterface p_QueryInterface;
static PFN_NvAPI_Initialize p_Initialize;
static PFN_NvAPI_Unload p_Unload;
static PFN_NvAPI_DRS_CreateSession p_CreateSession;
static PFN_NvAPI_DRS_DestroySession p_DestroySession;
static PFN_NvAPI_DRS_LoadSettings p_LoadSettings;
static PFN_NvAPI_DRS_SaveSettings p_SaveSettings;
static PFN_NvAPI_DRS_GetBaseProfile p_GetBaseProfile;
static PFN_NvAPI_DRS_GetSetting p_GetSetting;
static PFN_NvAPI_DRS_SetSetting p_SetSetting;
static int g_nvapi_inited;
static int g_boost_state = -1;

#define LOAD_PROC(dst, mod, name) do { \
    FARPROC fp_ = GetProcAddress((mod), (name)); \
    memcpy(&(dst), &fp_, sizeof(dst)); \
} while (0)

static int NvapiResolve(void *fn, const char *name)
{
    if (!fn) {
        Logf("nvapi: %s not exported by driver", name);
        return 0;
    }
    return 1;
}

static void NvapiRelease(void)
{
    if (g_nvapi_mod) {
        if (g_nvapi_inited && p_Unload)
            p_Unload();
        FreeLibrary(g_nvapi_mod);
    }
    g_nvapi_mod = NULL;
    g_nvapi_inited = 0;
    p_QueryInterface = NULL;
    p_Initialize = NULL;
    p_Unload = NULL;
    p_CreateSession = NULL;
    p_DestroySession = NULL;
    p_LoadSettings = NULL;
    p_SaveSettings = NULL;
    p_GetBaseProfile = NULL;
    p_GetSetting = NULL;
    p_SetSetting = NULL;
}

static int NvapiEnsure(void)
{
    NvAPI_Status st;
    void *p;

    if (g_nvapi_inited)
        return 1;
    if (!g_nvapi_mod) {
        g_nvapi_mod = LoadSystemDll(L"nvapi64.dll");
        if (!g_nvapi_mod) {
            Logf("nvapi: LoadLibrary failed: %lu", GetLastError());
            return 0;
        }
        LOAD_PROC(p_QueryInterface, g_nvapi_mod, "nvapi_QueryInterface");
        if (!p_QueryInterface) {
            Logf("nvapi: nvapi_QueryInterface missing");
            FreeLibrary(g_nvapi_mod);
            g_nvapi_mod = NULL;
            return 0;
        }
    }
    if (!p_QueryInterface) {
        Logf("nvapi: nvapi_QueryInterface missing");
        return 0;
    }
    p = p_QueryInterface(0x0150E828);
    if (!NvapiResolve(p, "NvAPI_Initialize"))
        return 0;
    p_Initialize = (PFN_NvAPI_Initialize)p;
    p = p_QueryInterface(0xD22BDD7E);
    if (!NvapiResolve(p, "NvAPI_Unload"))
        return 0;
    p_Unload = (PFN_NvAPI_Unload)p;
    p = p_QueryInterface(0x0694D52E);
    if (!NvapiResolve(p, "NvAPI_DRS_CreateSession"))
        return 0;
    p_CreateSession = (PFN_NvAPI_DRS_CreateSession)p;
    p = p_QueryInterface(0xDAD9CFF8);
    if (!NvapiResolve(p, "NvAPI_DRS_DestroySession"))
        return 0;
    p_DestroySession = (PFN_NvAPI_DRS_DestroySession)p;
    p = p_QueryInterface(0x375DBD6B);
    if (!NvapiResolve(p, "NvAPI_DRS_LoadSettings"))
        return 0;
    p_LoadSettings = (PFN_NvAPI_DRS_LoadSettings)p;
    p = p_QueryInterface(0xFCBC7E14);
    if (!NvapiResolve(p, "NvAPI_DRS_SaveSettings"))
        return 0;
    p_SaveSettings = (PFN_NvAPI_DRS_SaveSettings)p;
    p = p_QueryInterface(0xDA8466A0);
    if (!NvapiResolve(p, "NvAPI_DRS_GetBaseProfile"))
        return 0;
    p_GetBaseProfile = (PFN_NvAPI_DRS_GetBaseProfile)p;
    p = p_QueryInterface(0x73BF8338);
    if (!NvapiResolve(p, "NvAPI_DRS_GetSetting"))
        return 0;
    p_GetSetting = (PFN_NvAPI_DRS_GetSetting)p;
    p = p_QueryInterface(0x577DD202);
    if (!NvapiResolve(p, "NvAPI_DRS_SetSetting"))
        return 0;
    p_SetSetting = (PFN_NvAPI_DRS_SetSetting)p;

    st = p_Initialize();
    if (st != NVAPI_OK) {
        Logf("nvapi: NvAPI_Initialize failed: %d", st);
        return 0;
    }
    g_nvapi_inited = 1;
    return 1;
}

/* DRS Platform Boost: read/write only base-profile setting 0x10834FFE; target 0 (Disabled).
 * An initial GetSetting return of -160 means absent and is accepted as default Disabled.
 * -160 from SetSetting or the readback GetSetting is failure. */
int PlatformBoostGuard(const DaemonConfig *cfg)
{
    NvAPI_Status st;
    NvDRSSessionHandle sess = NULL;
    NvDRSProfileHandle prof = NULL;
    NVDRS_SETTING_V1 s;
    char err[256];

    if (!cfg->disable_platform_boost) {
        if (g_boost_state != 2) {
            Logf("platform boost: guard disabled by config");
            g_boost_state = 2;
        }
        return 1;
    }
    if (!NvapiEnsure()) {
        NvapiRelease();
        if (g_boost_state != 0) {
            Logf("platform boost: FAILED (nvapi unavailable)");
            g_boost_state = 0;
        }
        return 0;
    }

    err[0] = '\0';
    st = p_CreateSession(&sess);
    if (st != NVAPI_OK) {
        _snprintf(err, sizeof(err), "CreateSession=%d", st);
        goto fail;
    }
    st = p_LoadSettings(sess);
    if (st != NVAPI_OK) {
        _snprintf(err, sizeof(err), "LoadSettings=%d", st);
        goto fail;
    }
    st = p_GetBaseProfile(sess, &prof);
    if (st != NVAPI_OK) {
        _snprintf(err, sizeof(err), "GetBaseProfile=%d", st);
        goto fail;
    }

    memset(&s, 0, sizeof(s));
    s.version = NVDRS_SETTING_VER1;
    st = p_GetSetting(sess, prof, PLATFORM_BOOST_ID, &s);
    if (st == NVAPI_OK) {
        if (s.settingType != NVDRS_DWORD_TYPE) {
            _snprintf(err, sizeof(err), "unexpected setting type %lu", (unsigned long)s.settingType);
            goto fail;
        }
        if (s.current.u32CurrentValue == PLATFORM_BOOST_VALUE) {
            if (g_boost_state != 1) {
                Logf("platform boost: OK (0x%08X = %u Disabled)", PLATFORM_BOOST_ID, PLATFORM_BOOST_VALUE);
                g_boost_state = 1;
            }
            p_DestroySession(sess);
            NvapiRelease();
            return 1;
        }
    } else if (st == NVAPI_SETTING_NOT_FOUND) {
        if (g_boost_state != 1) {
            Logf("platform boost: OK (0x%08X absent; default Disabled)", PLATFORM_BOOST_ID);
            g_boost_state = 1;
        }
        p_DestroySession(sess);
        NvapiRelease();
        return 1;
    } else {
        _snprintf(err, sizeof(err), "GetSetting=%d", st);
        goto fail;
    }

    {
        DWORD previous = s.current.u32CurrentValue;

        memset(&s, 0, sizeof(s));
        s.version = NVDRS_SETTING_VER1;
        s.settingId = PLATFORM_BOOST_ID;
        s.settingType = NVDRS_DWORD_TYPE;
        s.settingLocation = NVDRS_CURRENT_PROFILE_LOCATION;
        s.current.u32CurrentValue = PLATFORM_BOOST_VALUE;
        st = p_SetSetting(sess, prof, &s);
        if (st != NVAPI_OK) {
            if (st == NVAPI_SETTING_NOT_FOUND)
                _snprintf(err, sizeof(err), "SetSetting=%d (NVAPI_SETTING_NOT_FOUND: driver rejects 0x%08X)", st, PLATFORM_BOOST_ID);
            else
                _snprintf(err, sizeof(err), "SetSetting=%d", st);
            goto fail;
        }
        st = p_SaveSettings(sess);
        if (st != NVAPI_OK) {
            _snprintf(err, sizeof(err), "SaveSettings=%d", st);
            goto fail;
        }
        memset(&s, 0, sizeof(s));
        s.version = NVDRS_SETTING_VER1;
        st = p_GetSetting(sess, prof, PLATFORM_BOOST_ID, &s);
        if (st != NVAPI_OK) {
            _snprintf(err, sizeof(err), "readback GetSetting=%d", st);
            goto fail;
        }
        if (s.settingType != NVDRS_DWORD_TYPE || s.current.u32CurrentValue != PLATFORM_BOOST_VALUE) {
            _snprintf(err, sizeof(err), "readback mismatch type=%lu value=0x%lX",
                      (unsigned long)s.settingType, (unsigned long)s.current.u32CurrentValue);
            goto fail;
        }
        Logf("platform boost: disabled 0x%08X %u -> %u, readback verified", PLATFORM_BOOST_ID, previous, PLATFORM_BOOST_VALUE);
        g_boost_state = 1;
    }
    p_DestroySession(sess);
    NvapiRelease();
    return 1;

fail:
    if (sess)
        p_DestroySession(sess);
    NvapiRelease();
    if (g_boost_state != 0) {
        Logf("platform boost: FAILED (%s)", err);
        g_boost_state = 0;
    }
    return 0;
}
