#ifndef NVGUARD_WINUTIL_H
#define NVGUARD_WINUTIL_H

#include <windows.h>
#include <stdio.h>

static HMODULE LoadSystemDll(const wchar_t *name)
{
    wchar_t dir[MAX_PATH];
    wchar_t path[MAX_PATH + 32];
    UINT n;

    n = GetSystemDirectoryW(dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return NULL;
    _snwprintf(path, sizeof(path) / sizeof(path[0]), L"%s\\%s", dir, name);
    return LoadLibraryW(path);
}

#endif
